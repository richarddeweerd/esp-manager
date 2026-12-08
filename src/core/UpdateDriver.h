#pragma once

#include "core/Ipv4Address.h"
#include "core/Sha256.h"
#include "core/UpdateTypes.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace espmgr
{

// An HTTPS request to the Update Server.
struct UpdateRequest
{
    std::string url;
    // Extra headers, such as an Authorization token. Secrets: never log them.
    std::vector<std::pair<std::string, std::string>> headers;
    // PEM root certificate to trust instead of the built-in bundle; nullptr for the bundle.
    const char* rootCa = nullptr;
};

// The firmware update hardware (EP17): HTTPS, the OTA slots and the bootloader's rollback.
// fetch(), download() and receive() return at once and do the work in the background; the core
// polls status() from process(). Only one job runs at a time.
class UpdateDriver
{
public:
    using Sha256 = Sha256Digest;

    enum class JobState : uint8_t
    {
        Idle,
        Running,
        Done,
        Failed,
    };

    struct Status
    {
        JobState state = JobState::Idle;
        // When Failed: ServerUnreachable, HttpStatus, DownloadFailed, WriteFailed, LowMemory or
        // NoOtaPartition.
        UpdateErrorCode error = UpdateErrorCode::None;
        int httpStatus = 0;
        // Bytes received so far.
        size_t bytes = 0;
        // When a connection couldn't be opened: free heap and the largest free block, in bytes,
        // at that moment; 0 when not measured.
        uint32_t freeHeap = 0;
        uint32_t largestBlock = 0;
    };

    virtual ~UpdateDriver() = default;

    // Starts fetching `request` as text of at most `maxBytes`; more fails the job
    // (DownloadFailed). False if a job is running.
    virtual bool fetch(const UpdateRequest& request, size_t maxBytes) = 0;
    // Starts streaming `request` into the other OTA slot, computing its SHA-256. `size` is what
    // the Manifest promises; more bytes fail the job. False if a job is running.
    virtual bool download(const UpdateRequest& request, size_t size) = 0;
    // Starts receiving an image the Owner uploads (ADR 0010): opens `port` and waits for one
    // `POST /upload?token=<token>` from `client` with exactly `size` bytes, which it streams into
    // the other OTA slot and hashes, as download() does. Any other connection is closed without
    // an answer. The token is a secret: never log it. status().bytes counts the image bytes
    // received; the job is Done once all are written. abort() closes the port. False if a job is
    // running or the port can't be opened.
    virtual bool receive(uint16_t port, const std::string& token, Ipv4Address client,
                         size_t size) = 0;
    virtual Status status() const = 0;
    // After a fetch is Done: what was received.
    virtual std::string body() const = 0;
    // After a download or receive is Done: the SHA-256 of what was written.
    virtual Sha256 sha256() const = 0;
    // Stops the running job; a download or receive leaves the boot image as it was.
    virtual void abort() = 0;

    // Whether `signature` (DER-encoded ECDSA P-256) signs `hash` for the PEM `publicKey`.
    virtual bool verifySignature(const std::string& publicKey, const Sha256& hash,
                                 const std::vector<uint8_t>& signature) = 0;
    // Makes the downloaded or received image the one the bootloader starts next. False if it
    // can't.
    virtual bool activate() = 0;

    // Bytes the other OTA slot holds; 0 if there's no second slot.
    virtual size_t slotSize() const = 0;
};

}  // namespace espmgr
