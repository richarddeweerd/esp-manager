#pragma once

#include "core/Ipv4Address.h"
#include "core/UpdateTypes.h"

#include <cstddef>
#include <string>

namespace espmgr
{

// The rules of the upload port (ADR 0010), without sockets: what to do with one connection to it,
// given the bytes that came in so far, and the replies to send. The ESP32 driver owns the socket
// and writes the image; this decides.
//
// The port answers only the browser that asked for the token, and only
// `POST /upload?token=<token>` with `Content-Length` equal to the image's size and no chunked
// body. Anything else is closed without an answer, so a stranger learns nothing, not even that
// the port is an upload port. A preflight (OPTIONS) for the right token is answered and leaves the
// token valid; the first acceptable POST uses it up, whether the upload then succeeds or fails.
// CORS is allowed for an `http://` origin without a port: the Management Interface's page.
class UploadRequest
{
public:
    // The most a request line and headers may take.
    static constexpr size_t kMaxHead = 2048;

    enum class Decision
    {
        // The head isn't complete yet: read more (at most kMaxHead - received.size() bytes).
        Incomplete,
        // Close without an answer.
        Ignore,
        // Send preflightReply(), then close; the token stays valid.
        Preflight,
        // The upload: send continueReply() if expectsContinue(), then the body from bodyStart().
        Accept,
    };

    // `token` is kept by reference (it's a secret, not copied); `size` is the image's size.
    UploadRequest(const std::string& token, size_t size, const Ipv4Address& client)
        : token_(token), size_(size), client_(client)
    {
    }

    // Only the browser that asked for the token may send the image.
    bool fromClient(const Ipv4Address& peer) const
    {
        return peer == client_;
    }

    // What to do, given everything received on the connection so far.
    Decision decide(const std::string& received);

    // After Accept: where the body starts in `received` (bytes after it came with the head).
    size_t bodyStart() const
    {
        return bodyStart_;
    }
    bool expectsContinue() const
    {
        return expectContinue_;
    }

    static const char* continueReply()
    {
        return "HTTP/1.1 100 Continue\r\n\r\n";
    }
    std::string preflightReply() const;
    // The answer once the body is in: 200 `{"ok":true}`, or 500 with the error's name.
    std::string finalReply(UpdateErrorCode error) const;

private:
    const std::string& token_;
    size_t size_;
    Ipv4Address client_;
    std::string allowedOrigin_;
    size_t bodyStart_ = 0;
    bool expectContinue_ = false;
};

}  // namespace espmgr
