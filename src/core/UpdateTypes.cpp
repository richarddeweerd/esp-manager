#include "core/UpdateTypes.h"

namespace espmgr
{

const char* toString(UpdateErrorCode code)
{
    switch (code)
    {
    case UpdateErrorCode::None:
        return "none";
    case UpdateErrorCode::ServerUnreachable:
        return "server-unreachable";
    case UpdateErrorCode::HttpStatus:
        return "http-status";
    case UpdateErrorCode::ManifestInvalid:
        return "manifest-invalid";
    case UpdateErrorCode::VersionInvalid:
        return "version-invalid";
    case UpdateErrorCode::TooOld:
        return "too-old";
    case UpdateErrorCode::NoSpace:
        return "no-space";
    case UpdateErrorCode::LowMemory:
        return "low-memory";
    case UpdateErrorCode::NoOtaPartition:
        return "no-ota-partition";
    case UpdateErrorCode::Unsigned:
        return "unsigned";
    case UpdateErrorCode::DownloadFailed:
        return "download-failed";
    case UpdateErrorCode::SizeMismatch:
        return "size-mismatch";
    case UpdateErrorCode::HashMismatch:
        return "hash-mismatch";
    case UpdateErrorCode::SignatureInvalid:
        return "signature-invalid";
    case UpdateErrorCode::WriteFailed:
        return "write-failed";
    case UpdateErrorCode::RolledBack:
        return "rolled-back";
    case UpdateErrorCode::Blocked:
        return "blocked";
    }
    return "none";
}

const char* toString(UpdateState state)
{
    switch (state)
    {
    case UpdateState::Idle:
        return "idle";
    case UpdateState::Checking:
        return "checking";
    case UpdateState::Available:
        return "available";
    case UpdateState::Downloading:
        return "downloading";
    case UpdateState::Receiving:
        return "receiving";
    case UpdateState::Verifying:
        return "verifying";
    case UpdateState::Installing:
        return "installing";
    case UpdateState::Restarting:
        return "restarting";
    }
    return "idle";
}

const char* toString(UpdateOutcome outcome)
{
    switch (outcome)
    {
    case UpdateOutcome::None:
        return "none";
    case UpdateOutcome::Pending:
        return "pending";
    case UpdateOutcome::Succeeded:
        return "succeeded";
    case UpdateOutcome::Failed:
        return "failed";
    case UpdateOutcome::RolledBack:
        return "rolled-back";
    }
    return "none";
}

const char* toString(UpdateMethod method)
{
    switch (method)
    {
    case UpdateMethod::Manual:
        return "manual";
    case UpdateMethod::Automatic:
        return "automatic";
    case UpdateMethod::Upload:
        return "upload";
    }
    return "manual";
}

const char* toString(UpdateStart::Kind kind)
{
    switch (kind)
    {
    case UpdateStart::Kind::Started:
        return "started";
    case UpdateStart::Kind::Busy:
        return "busy";
    case UpdateStart::Kind::NotReady:
        return "not-ready";
    case UpdateStart::Kind::NothingAvailable:
        return "nothing-available";
    case UpdateStart::Kind::Refused:
        return "refused";
    }
    return "";
}

const char* toString(UpdateActivity activity)
{
    switch (activity)
    {
    case UpdateActivity::Check:
        return "check";
    case UpdateActivity::Download:
        return "download";
    }
    return "check";
}

bool tlsOutOfMemory(int code)
{
    const unsigned magnitude = static_cast<unsigned>(code < 0 ? -code : code);
    // mbedtls codes are a high-level module's code (bits 7-14) plus a low-level one (bits 0-6).
    const unsigned high = magnitude & 0x7F80u;
    const unsigned low = magnitude & 0x007Fu;
    switch (high)
    {
    case 0x1180:  // PEM
    case 0x2880:  // X509
    case 0x3400:  // DHM
    case 0x3F80:  // PK
    case 0x4D80:  // ECP
    case 0x5180:  // MD
    case 0x5780:  // PKCS7
    case 0x6180:  // CIPHER
    case 0x7F00:  // SSL
        return true;
    default:
        break;
    }
    return low == 0x10 /* MPI */ || low == 0x6A /* ASN1 */;
}

}  // namespace espmgr
