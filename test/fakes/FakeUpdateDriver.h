#pragma once

#include "core/Manifest.h"
#include "core/UpdateDriver.h"

#include <string>

namespace espmgr
{

// An UpdateDriver that records what the core asks for. Jobs stay Running until the test calls
// finishFetch(), progress(), finishDownload() or fail(). A fake signature is the signed digest
// itself, so signFor() makes a Manifest's manifestSignature without a real key.
class FakeUpdateDriver : public UpdateDriver
{
public:
    bool fetch(const UpdateRequest& request, size_t maxBytes) override
    {
        if (job.state == JobState::Running)
        {
            return false;
        }
        requests.push_back(request);
        fetchMax = maxBytes;
        job = Status{JobState::Running, UpdateErrorCode::None, 0, 0};
        downloading = false;
        ++fetches;
        return true;
    }

    bool download(const UpdateRequest& request, size_t size) override
    {
        if (job.state == JobState::Running)
        {
            return false;
        }
        requests.push_back(request);
        downloadSize = size;
        job = Status{JobState::Running, UpdateErrorCode::None, 0, 0};
        downloading = true;
        ++downloads;
        return true;
    }

    bool receive(uint16_t port, const std::string& token, Ipv4Address client, size_t size) override
    {
        if (job.state == JobState::Running || !receiveSucceeds)
        {
            return false;
        }
        receivePort = port;
        receiveToken = token;
        receiveClient = client;
        downloadSize = size;
        job = Status{JobState::Running, UpdateErrorCode::None, 0, 0};
        downloading = true;
        ++receives;
        return true;
    }

    Status status() const override
    {
        return job;
    }

    std::string body() const override
    {
        return received;
    }

    Sha256 sha256() const override
    {
        return hash;
    }

    void abort() override
    {
        if (job.state == JobState::Running)
        {
            job.state = JobState::Idle;
        }
        ++aborts;
    }

    bool verifySignature(const std::string& publicKey, const Sha256& digest,
                         const std::vector<uint8_t>& signature) override
    {
        ++verifications;
        verifiedKey = publicKey;
        verifiedSignature = signature;
        return signatureValid && signature == std::vector<uint8_t>(digest.begin(), digest.end());
    }

    bool activate() override
    {
        ++activations;
        return activateSucceeds;
    }

    size_t slotSize() const override
    {
        return slot;
    }

    // Test helpers.

    // The base64 manifestSignature this fake accepts for `manifest` on `channel`.
    static std::string signFor(const Manifest& manifest, const std::string& channel)
    {
        static const char alphabet[] =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        const Sha256 digest = espmgr::sha256(signedStatement(manifest, channel));
        std::string out;
        for (size_t i = 0; i < digest.size(); i += 3)
        {
            const size_t left = digest.size() - i;
            const uint32_t chunk = (static_cast<uint32_t>(digest[i]) << 16) |
                                   (left > 1 ? static_cast<uint32_t>(digest[i + 1]) << 8 : 0) |
                                   (left > 2 ? static_cast<uint32_t>(digest[i + 2]) : 0);
            out += alphabet[(chunk >> 18) & 0x3f];
            out += alphabet[(chunk >> 12) & 0x3f];
            out += left > 1 ? alphabet[(chunk >> 6) & 0x3f] : '=';
            out += left > 2 ? alphabet[chunk & 0x3f] : '=';
        }
        return out;
    }

    void finishFetch(const std::string& text)
    {
        received = text;
        job.state = JobState::Done;
        job.httpStatus = 200;
        job.bytes = text.size();
    }

    // Bytes of a download or an upload have arrived.
    void progress(size_t bytes)
    {
        job.bytes = bytes;
    }

    void finishDownload(size_t bytes, const Sha256& digest)
    {
        job.state = JobState::Done;
        job.httpStatus = 200;
        job.bytes = bytes;
        hash = digest;
    }

    void fail(UpdateErrorCode error, int httpStatus = 0)
    {
        job.state = JobState::Failed;
        job.error = error;
        job.httpStatus = httpStatus;
    }

    // A connection that couldn't be opened, with the memory measured at that moment.
    void failToOpen(UpdateErrorCode error, uint32_t freeHeap, uint32_t largestBlock)
    {
        fail(error);
        job.freeHeap = freeHeap;
        job.largestBlock = largestBlock;
    }

    Status job;
    bool downloading = false;
    std::vector<UpdateRequest> requests;
    size_t fetchMax = 0;
    size_t downloadSize = 0;
    std::string received;
    Sha256 hash{};
    int fetches = 0;
    int downloads = 0;
    int receives = 0;
    uint16_t receivePort = 0;
    std::string receiveToken;
    Ipv4Address receiveClient;
    bool receiveSucceeds = true;
    int aborts = 0;
    int verifications = 0;
    std::string verifiedKey;
    std::vector<uint8_t> verifiedSignature;
    bool signatureValid = true;
    int activations = 0;
    bool activateSucceeds = true;
    size_t slot = 1310720;
};

}  // namespace espmgr
