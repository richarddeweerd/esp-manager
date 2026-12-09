#include "platform/esp32/Esp32UpdateDriver.h"

#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_ota_ops.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lwip/sockets.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace espmgr
{

namespace
{

constexpr uint32_t kTaskStack = 8192;
constexpr int kTimeoutMs = 15000;
constexpr int kMaxRedirects = 3;
constexpr size_t kChunk = 4096;
// The upload's request line and headers may take this many bytes.
constexpr size_t kMaxHeaders = 2048;
// The receiver gives up on its own this long after receive(), in case nobody aborts it; the core
// aborts an unused token after 60 s.
constexpr int64_t kReceiveLimitMs = 70000;
// A connection that sends nothing for this long is dropped.
constexpr int kIdleMs = 10000;
// How often the receiver looks at abort() while it waits.
constexpr int kPollMs = 200;

int64_t nowMs()
{
    return esp_timer_get_time() / 1000;
}

// Streams an image into the other OTA slot and hashes it, for a download and an upload alike.
class OtaWriter
{
public:
    // Starts writing an image of `size` bytes into the next OTA slot.
    UpdateErrorCode begin(size_t size, const esp_partition_t*& partition)
    {
        partition = esp_ota_get_next_update_partition(nullptr);
        if (partition == nullptr)
        {
            return UpdateErrorCode::NoOtaPartition;
        }
        if (size > partition->size)
        {
            return UpdateErrorCode::NoSpace;
        }
        // Erases each sector just before it's written. Erasing the whole image up front holds
        // the flash, and with it both cores, for most of a second on some chips (the rig's
        // ESP32-S3), which stalls loop().
        if (esp_ota_begin(partition, OTA_WITH_SEQUENTIAL_WRITES, &ota_) != ESP_OK)
        {
            return UpdateErrorCode::WriteFailed;
        }
        mbedtls_sha256_init(&sha_);
        mbedtls_sha256_starts(&sha_, 0);
        open_ = true;
        return UpdateErrorCode::None;
    }

    UpdateErrorCode write(const char* data, size_t size)
    {
        mbedtls_sha256_update(&sha_, reinterpret_cast<const unsigned char*>(data), size);
        return esp_ota_write(ota_, data, size) == ESP_OK ? UpdateErrorCode::None
                                                         : UpdateErrorCode::WriteFailed;
    }

    // Ends the image: keeps it when `error` is None and it's a valid app image, else drops it.
    // Returns the final error and leaves the SHA-256 of what was written in `hash`.
    UpdateErrorCode end(UpdateErrorCode error, UpdateDriver::Sha256& hash)
    {
        if (!open_)
        {
            return error;
        }
        open_ = false;
        mbedtls_sha256_finish(&sha_, hash.data());
        mbedtls_sha256_free(&sha_);
        if (error != UpdateErrorCode::None)
        {
            esp_ota_abort(ota_);
            return error;
        }
        // Not a valid app image otherwise.
        return esp_ota_end(ota_) == ESP_OK ? UpdateErrorCode::None : UpdateErrorCode::WriteFailed;
    }

private:
    esp_ota_handle_t ota_ = 0;
    mbedtls_sha256_context sha_{};
    bool open_ = false;
};

bool equalsIgnoreCase(const std::string& a, const char* b)
{
    const size_t length = std::strlen(b);
    if (a.size() != length)
    {
        return false;
    }
    for (size_t i = 0; i < length; ++i)
    {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i])))
        {
            return false;
        }
    }
    return true;
}

// Compares in constant time, so the answer's timing doesn't give away the token.
bool sameSecret(const std::string& a, const std::string& b)
{
    uint8_t difference = a.size() == b.size() ? 0 : 1;
    for (size_t i = 0; i < a.size(); ++i)
    {
        difference |= static_cast<uint8_t>(a[i] ^ (i < b.size() ? b[i] : 0));
    }
    return difference == 0;
}

bool sendAll(int connection, const std::string& text)
{
    size_t sent = 0;
    while (sent < text.size())
    {
        const int result = send(connection, text.data() + sent, text.size() - sent, 0);
        if (result <= 0)
        {
            return false;
        }
        sent += static_cast<size_t>(result);
    }
    return true;
}

// A request's line and headers.
struct RequestHead
{
    std::string method;
    std::string target;
    std::string contentLength;
    std::string origin;
    bool chunked = false;
    bool expectContinue = false;
};

// Parses what came before the blank line; false if it isn't an HTTP/1.x request.
bool parseHead(const std::string& text, RequestHead& head)
{
    size_t lineEnd = text.find("\r\n");
    const std::string line = text.substr(0, lineEnd);
    const size_t first = line.find(' ');
    const size_t second = line.find(' ', first + 1);
    if (first == std::string::npos || second == std::string::npos ||
        line.compare(second + 1, 7, "HTTP/1.") != 0)
    {
        return false;
    }
    head.method = line.substr(0, first);
    head.target = line.substr(first + 1, second - first - 1);
    while (lineEnd != std::string::npos && lineEnd + 2 < text.size())
    {
        const size_t start = lineEnd + 2;
        lineEnd = text.find("\r\n", start);
        const std::string header = text.substr(start, lineEnd - start);
        const size_t colon = header.find(':');
        if (colon == std::string::npos)
        {
            continue;
        }
        const std::string name = header.substr(0, colon);
        size_t valueStart = colon + 1;
        while (valueStart < header.size() && header[valueStart] == ' ')
        {
            ++valueStart;
        }
        std::string value = header.substr(valueStart);
        while (!value.empty() && value.back() == ' ')
        {
            value.pop_back();
        }
        if (equalsIgnoreCase(name, "Content-Length"))
        {
            head.contentLength = value;
        }
        else if (equalsIgnoreCase(name, "Origin"))
        {
            head.origin = value;
        }
        else if (equalsIgnoreCase(name, "Transfer-Encoding"))
        {
            head.chunked = true;
        }
        else if (equalsIgnoreCase(name, "Expect"))
        {
            head.expectContinue = equalsIgnoreCase(value, "100-continue");
        }
    }
    return true;
}

// The Management Interface runs on port 80, so its origin is "http://<host>" without a port. Only
// such an origin may read the answer across ports.
std::string allowedOrigin(const std::string& origin)
{
    if (origin.size() > 200 || origin.rfind("http://", 0) != 0 || origin.size() == 7)
    {
        return std::string();
    }
    for (size_t i = 7; i < origin.size(); ++i)
    {
        const char c = origin[i];
        if (c == ':' || c == '/' || c <= ' ' || c == 0x7f)
        {
            return std::string();
        }
    }
    return origin;
}

std::string corsHeaders(const std::string& origin)
{
    return origin.empty() ? std::string()
                          : "Access-Control-Allow-Origin: " + origin + "\r\nVary: Origin\r\n";
}

}  // namespace

bool Esp32UpdateDriver::fetch(const UpdateRequest& request, size_t maxBytes)
{
    if (state_.load() == JobState::Running)
    {
        return false;
    }
    request_ = request;
    return start(Job::Fetch, maxBytes);
}

bool Esp32UpdateDriver::download(const UpdateRequest& request, size_t size)
{
    if (state_.load() == JobState::Running)
    {
        return false;
    }
    request_ = request;
    return start(Job::Download, size);
}

bool Esp32UpdateDriver::receive(uint16_t port, const std::string& token, Ipv4Address client,
                                size_t size)
{
    if (state_.load() == JobState::Running)
    {
        return false;
    }
    // Opened here, so a port that's taken refuses the upload at once.
    const int listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener < 0)
    {
        return false;
    }
    const int reuse = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        listen(listener, 2) != 0)
    {
        close(listener);
        return false;
    }
    listener_ = listener;
    token_ = token;
    client_ = client;
    request_ = UpdateRequest();
    return start(Job::Receive, size);
}

bool Esp32UpdateDriver::start(Job job, size_t limit)
{
    job_ = job;
    limit_ = limit;
    body_.clear();
    hash_ = Sha256{};
    if (job != Job::Fetch)
    {
        downloaded_ = false;
    }
    error_.store(UpdateErrorCode::None);
    httpStatus_.store(0);
    bytes_.store(0);
    freeHeap_.store(0);
    largestBlock_.store(0);
    abort_.store(false);
    state_.store(JobState::Running);
    // The read buffer comes first: allocated once TLS holds its buffers, it is the allocation most
    // likely to fail, after seconds of handshake (#62). Asked for here, a lack of memory fails at
    // once, before anything is opened.
    chunk_.reset(new (std::nothrow) char[kChunk]);
    if (!chunk_ || xTaskCreate(runTask, "espmgr-ota", kTaskStack, this, tskIDLE_PRIORITY + 1,
                               nullptr) != pdPASS)
    {
        if (listener_ >= 0)
        {
            close(listener_);
            listener_ = -1;
        }
        finish(JobState::Failed, UpdateErrorCode::LowMemory);
    }
    return true;
}

void Esp32UpdateDriver::runTask(void* self)
{
    static_cast<Esp32UpdateDriver*>(self)->run();
    vTaskDelete(nullptr);
}

void Esp32UpdateDriver::finish(JobState state, UpdateErrorCode error)
{
    // Before Done or Failed is published: once it is, the core may start the next job.
    chunk_.reset();
    error_.store(error);
    // Last, so the core sees the body, hash and error once it reads Done or Failed.
    state_.store(state);
}

void Esp32UpdateDriver::run()
{
    if (job_ == Job::Receive)
    {
        runReceive();
    }
    else
    {
        runHttp();
    }
}

void Esp32UpdateDriver::runHttp()
{
    const bool download = job_ == Job::Download;
    esp_http_client_config_t config = {};
    config.url = request_.url.c_str();
    config.timeout_ms = kTimeoutMs;
    config.buffer_size = 2048;
    config.disable_auto_redirect = true;
    if (request_.rootCa != nullptr)
    {
        config.cert_pem = request_.rootCa;
    }
    else
    {
        config.crt_bundle_attach = esp_crt_bundle_attach;
    }
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == nullptr)
    {
        finish(JobState::Failed, UpdateErrorCode::LowMemory);
        return;
    }
    for (const auto& header : request_.headers)
    {
        esp_http_client_set_header(client, header.first.c_str(), header.second.c_str());
    }

    int64_t length = -1;
    int status = 0;
    for (int redirects = 0;; ++redirects)
    {
        const esp_err_t opened = esp_http_client_open(client, 0);
        if (opened != ESP_OK)
        {
            // A handshake that ran out of memory is the device's problem, not the server's
            // (#63). Measured before the cleanup frees what the attempt held.
            freeHeap_.store(heap_caps_get_free_size(MALLOC_CAP_8BIT));
            largestBlock_.store(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
            int tlsCode = 0;
            int tlsFlags = 0;
            esp_http_client_get_and_clear_last_tls_error(client, &tlsCode, &tlsFlags);
            esp_http_client_cleanup(client);
            finish(JobState::Failed, opened == ESP_ERR_NO_MEM || tlsOutOfMemory(tlsCode)
                                         ? UpdateErrorCode::LowMemory
                                         : UpdateErrorCode::ServerUnreachable);
            return;
        }
        length = esp_http_client_fetch_headers(client);
        status = esp_http_client_get_status_code(client);
        const bool redirect =
            status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
        if (!redirect || redirects >= kMaxRedirects)
        {
            break;
        }
        esp_http_client_set_redirection(client);
        esp_http_client_close(client);
        char url[300];
        // Updates only ever come over HTTPS, redirects included.
        if (esp_http_client_get_url(client, url, sizeof(url)) != ESP_OK ||
            std::strncmp(url, "https://", 8) != 0)
        {
            esp_http_client_cleanup(client);
            finish(JobState::Failed, UpdateErrorCode::ServerUnreachable);
            return;
        }
    }
    httpStatus_.store(status);
    if (status != 200)
    {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        finish(JobState::Failed, UpdateErrorCode::HttpStatus);
        return;
    }
    if (length > 0 && static_cast<uint64_t>(length) > limit_)
    {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        finish(JobState::Failed,
               download ? UpdateErrorCode::SizeMismatch : UpdateErrorCode::ManifestInvalid);
        return;
    }

    OtaWriter writer;
    if (download)
    {
        const UpdateErrorCode opened = writer.begin(limit_, partition_);
        if (opened != UpdateErrorCode::None)
        {
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            finish(JobState::Failed, opened);
            return;
        }
    }

    char* const buffer = chunk_.get();
    UpdateErrorCode error = UpdateErrorCode::None;
    size_t total = 0;
    while (error == UpdateErrorCode::None)
    {
        if (abort_.load())
        {
            error = UpdateErrorCode::DownloadFailed;
            break;
        }
        const int read = esp_http_client_read(client, buffer, kChunk);
        if (read < 0)
        {
            error = UpdateErrorCode::DownloadFailed;
            break;
        }
        if (read == 0)
        {
            if (!esp_http_client_is_complete_data_received(client))
            {
                error = UpdateErrorCode::DownloadFailed;
            }
            break;
        }
        total += static_cast<size_t>(read);
        if (total > limit_)
        {
            error = download ? UpdateErrorCode::SizeMismatch : UpdateErrorCode::ManifestInvalid;
            break;
        }
        if (download)
        {
            error = writer.write(buffer, static_cast<size_t>(read));
            if (error != UpdateErrorCode::None)
            {
                break;
            }
        }
        else
        {
            body_.append(buffer, static_cast<size_t>(read));
        }
        bytes_.store(total);
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (download)
    {
        error = writer.end(error, hash_);
        downloaded_ = error == UpdateErrorCode::None;
    }
    finish(error == UpdateErrorCode::None ? JobState::Done : JobState::Failed, error);
}

void Esp32UpdateDriver::runReceive()
{
    const int64_t giveUpAt = nowMs() + kReceiveLimitMs;
    UpdateErrorCode error = UpdateErrorCode::DownloadFailed;
    bool served = false;
    while (!served && !abort_.load() && nowMs() < giveUpAt)
    {
        fd_set ready;
        FD_ZERO(&ready);
        FD_SET(listener_, &ready);
        timeval wait = {0, kPollMs * 1000};
        if (select(listener_ + 1, &ready, nullptr, nullptr, &wait) <= 0)
        {
            continue;
        }
        sockaddr_in peer = {};
        socklen_t peerSize = sizeof(peer);
        const int connection = accept(listener_, reinterpret_cast<sockaddr*>(&peer), &peerSize);
        if (connection < 0)
        {
            continue;
        }
        const uint32_t from = ntohl(peer.sin_addr.s_addr);
        const Ipv4Address peerAddress(static_cast<uint8_t>(from >> 24),
                                      static_cast<uint8_t>(from >> 16),
                                      static_cast<uint8_t>(from >> 8), static_cast<uint8_t>(from));
        // Only the browser that asked for the token may send the image.
        if (peerAddress == client_)
        {
            const timeval idle = {0, kPollMs * 1000};
            setsockopt(connection, SOL_SOCKET, SO_RCVTIMEO, &idle, sizeof(idle));
            const timeval sendWait = {kIdleMs / 1000, 0};
            setsockopt(connection, SOL_SOCKET, SO_SNDTIMEO, &sendWait, sizeof(sendWait));
            served = serve(connection, error) == Served::Upload;
        }
        close(connection);
    }
    close(listener_);
    listener_ = -1;
    token_.assign(token_.size(), '\0');
    token_.clear();
    finish(error == UpdateErrorCode::None ? JobState::Done : JobState::Failed, error);
}

Esp32UpdateDriver::Served Esp32UpdateDriver::serve(int connection, UpdateErrorCode& error)
{
    char* const buffer = chunk_.get();
    // Waits for data, looking at abort() now and then; false on silence, a closed connection or
    // abort().
    const auto receiveSome = [this, connection, buffer](size_t most, int& got)
    {
        int64_t quietSince = nowMs();
        while (!abort_.load())
        {
            got = recv(connection, buffer, most, 0);
            if (got > 0)
            {
                return true;
            }
            if (got == 0 || (errno != EAGAIN && errno != EWOULDBLOCK))
            {
                return false;
            }
            if (nowMs() - quietSince >= kIdleMs)
            {
                return false;
            }
        }
        return false;
    };

    // The request line and headers.
    std::string text;
    size_t headEnd = std::string::npos;
    while (headEnd == std::string::npos)
    {
        int got = 0;
        if (text.size() >= kMaxHeaders || !receiveSome(kMaxHeaders - text.size(), got))
        {
            return Served::Ignored;
        }
        text.append(buffer, static_cast<size_t>(got));
        headEnd = text.find("\r\n\r\n");
    }
    RequestHead head;
    if (!parseHead(text.substr(0, headEnd + 2), head))
    {
        return Served::Ignored;
    }
    const std::string expected = "/upload?token=";
    if (head.target.size() != expected.size() + token_.size() ||
        head.target.compare(0, expected.size(), expected) != 0 ||
        !sameSecret(head.target.substr(expected.size()), token_))
    {
        return Served::Ignored;
    }
    const std::string cors = corsHeaders(allowedOrigin(head.origin));
    if (head.method == "OPTIONS")
    {
        // The page's preflight for a cross-port POST; the token stays valid.
        sendAll(connection, "HTTP/1.1 204 No Content\r\n" + cors +
                                "Access-Control-Allow-Methods: POST\r\n"
                                "Access-Control-Allow-Headers: Content-Type\r\n"
                                "Access-Control-Max-Age: 60\r\n"
                                "Content-Length: 0\r\nConnection: close\r\n\r\n");
        return Served::Ignored;
    }
    char* end = nullptr;
    const unsigned long length = std::strtoul(head.contentLength.c_str(), &end, 10);
    if (head.method != "POST" || head.chunked || head.contentLength.empty() || *end != '\0' ||
        length != limit_)
    {
        return Served::Ignored;
    }

    // From here on the token is used up: this is the upload, and it succeeds or fails.
    if (head.expectContinue)
    {
        sendAll(connection, "HTTP/1.1 100 Continue\r\n\r\n");
    }
    OtaWriter writer;
    error = writer.begin(limit_, partition_);
    size_t total = 0;
    if (error == UpdateErrorCode::None)
    {
        const size_t early = text.size() - (headEnd + 4);
        if (early > limit_)
        {
            error = UpdateErrorCode::SizeMismatch;
        }
        else if (early > 0)
        {
            error = writer.write(text.data() + headEnd + 4, early);
            total = early;
            bytes_.store(total);
        }
    }
    text.clear();
    while (error == UpdateErrorCode::None && total < limit_)
    {
        int got = 0;
        const size_t left = limit_ - total;
        if (!receiveSome(left < kChunk ? left : kChunk, got))
        {
            error = UpdateErrorCode::DownloadFailed;
            break;
        }
        error = writer.write(buffer, static_cast<size_t>(got));
        total += static_cast<size_t>(got);
        bytes_.store(total);
    }
    error = writer.end(error, hash_);
    downloaded_ = error == UpdateErrorCode::None;

    const std::string answer = error == UpdateErrorCode::None
                                   ? std::string("{\"ok\":true}")
                                   : std::string("{\"error\":\"") + toString(error) + "\"}";
    sendAll(connection,
            std::string(error == UpdateErrorCode::None ? "HTTP/1.1 200 OK\r\n"
                                                       : "HTTP/1.1 500 Internal Server Error\r\n") +
                cors + "Content-Type: application/json\r\nContent-Length: " +
                std::to_string(answer.size()) + "\r\nConnection: close\r\n\r\n" + answer);
    return Served::Upload;
}

UpdateDriver::Status Esp32UpdateDriver::status() const
{
    Status status;
    status.state = state_.load();
    status.error = error_.load();
    status.httpStatus = httpStatus_.load();
    status.bytes = bytes_.load();
    status.freeHeap = freeHeap_.load();
    status.largestBlock = largestBlock_.load();
    return status;
}

std::string Esp32UpdateDriver::body() const
{
    return state_.load() == JobState::Done ? body_ : std::string();
}

UpdateDriver::Sha256 Esp32UpdateDriver::sha256() const
{
    return hash_;
}

void Esp32UpdateDriver::abort()
{
    abort_.store(true);
}

bool Esp32UpdateDriver::verifySignature(const std::string& publicKey, const Sha256& hash,
                                        const std::vector<uint8_t>& signature)
{
    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    // A PEM key's length includes its terminating NUL.
    bool valid =
        mbedtls_pk_parse_public_key(&key, reinterpret_cast<const unsigned char*>(publicKey.c_str()),
                                    publicKey.size() + 1) == 0 &&
        mbedtls_pk_can_do(&key, MBEDTLS_PK_ECKEY) &&
        mbedtls_pk_verify(&key, MBEDTLS_MD_SHA256, hash.data(), hash.size(), signature.data(),
                          signature.size()) == 0;
    mbedtls_pk_free(&key);
    return valid;
}

bool Esp32UpdateDriver::activate()
{
    return downloaded_ && partition_ != nullptr && esp_ota_set_boot_partition(partition_) == ESP_OK;
}

size_t Esp32UpdateDriver::slotSize() const
{
    const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
    return next == nullptr ? 0 : next->size;
}

UpdateDriver& esp32UpdateDriver()
{
    static Esp32UpdateDriver driver;
    return driver;
}

}  // namespace espmgr
