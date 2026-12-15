#include "core/UploadRequest.h"

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace espmgr
{

namespace
{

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

// A request's line and the headers that matter here.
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

UploadRequest::Decision UploadRequest::decide(const std::string& received)
{
    const size_t headEnd = received.find("\r\n\r\n");
    if (headEnd == std::string::npos || headEnd + 4 > kMaxHead)
    {
        return headEnd == std::string::npos && received.size() < kMaxHead ? Decision::Incomplete
                                                                          : Decision::Ignore;
    }
    RequestHead head;
    if (!parseHead(received.substr(0, headEnd + 2), head))
    {
        return Decision::Ignore;
    }
    const std::string expected = "/upload?token=";
    if (token_.empty() || head.target.size() != expected.size() + token_.size() ||
        head.target.compare(0, expected.size(), expected) != 0 ||
        !sameSecret(head.target.substr(expected.size()), token_))
    {
        return Decision::Ignore;
    }
    allowedOrigin_ = allowedOrigin(head.origin);
    if (head.method == "OPTIONS")
    {
        return Decision::Preflight;
    }
    char* end = nullptr;
    const unsigned long length = std::strtoul(head.contentLength.c_str(), &end, 10);
    if (head.method != "POST" || head.chunked || head.contentLength.empty() || *end != '\0' ||
        length != size_)
    {
        return Decision::Ignore;
    }
    bodyStart_ = headEnd + 4;
    expectContinue_ = head.expectContinue;
    return Decision::Accept;
}

std::string UploadRequest::preflightReply() const
{
    return "HTTP/1.1 204 No Content\r\n" + corsHeaders(allowedOrigin_) +
           "Access-Control-Allow-Methods: POST\r\n"
           "Access-Control-Allow-Headers: Content-Type\r\n"
           "Access-Control-Max-Age: 60\r\n"
           "Content-Length: 0\r\nConnection: close\r\n\r\n";
}

std::string UploadRequest::finalReply(UpdateErrorCode error) const
{
    const bool ok = error == UpdateErrorCode::None;
    const std::string answer =
        ok ? std::string("{\"ok\":true}") : std::string("{\"error\":\"") + toString(error) + "\"}";
    return std::string(ok ? "HTTP/1.1 200 OK\r\n" : "HTTP/1.1 500 Internal Server Error\r\n") +
           corsHeaders(allowedOrigin_) +
           "Content-Type: application/json\r\nContent-Length: " + std::to_string(answer.size()) +
           "\r\nConnection: close\r\n\r\n" + answer;
}

}  // namespace espmgr
