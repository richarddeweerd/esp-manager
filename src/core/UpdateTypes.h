#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace espmgr
{

// Why a firmware update check or install failed (US17.11.2).
enum class UpdateErrorCode : uint8_t
{
    None,
    // The Update Server didn't answer, or TLS failed.
    ServerUnreachable,
    // The Update Server answered with an HTTP status other than 200.
    HttpStatus,
    // The Manifest isn't valid JSON, misses a required field or is too large.
    ManifestInvalid,
    // The Manifest's or the installed version isn't a SemVer version.
    VersionInvalid,
    // The installed version is older than the Manifest's minimumVersion.
    TooOld,
    // The image doesn't fit the other OTA slot.
    NoSpace,
    // Too little free heap for TLS.
    LowMemory,
    // The partition table has no second OTA slot.
    NoOtaPartition,
    // No Public Key was set and allowUnsigned() wasn't called, or the Manifest has no
    // manifestSignature.
    Unsigned,
    // The download or upload broke off, or an upload didn't start in time.
    DownloadFailed,
    // The image's size differs from the Manifest's.
    SizeMismatch,
    // The image's SHA-256 differs from the Manifest's.
    HashMismatch,
    // The Manifest's signature doesn't match the Public Key, or was made for another Update
    // Channel.
    SignatureInvalid,
    // Writing the image or making it the boot image failed.
    WriteFailed,
    // The new firmware wasn't confirmed, so the bootloader went back to the previous one.
    RolledBack,
    // The sketch's install condition (setInstallCondition()) refused an install() or the
    // Owner's Install update; the update stays available. UpdateError::reason says why, if the
    // sketch gave a reason.
    Blocked,
};

// A short code for JSON and logs, such as "hash-mismatch"; "none" for None.
const char* toString(UpdateErrorCode code);

// Whether an mbedtls error code (either sign) says an allocation failed, in the module that
// reported it or in the lower-level one it adds: 0x4290 is an RSA failure (0x4280) caused by a
// big-number allocation (0x0010). Lets the update driver tell a device short of memory from a
// server it can't reach (#63).
bool tlsOutOfMemory(int code);

// Where the updates part stands.
enum class UpdateState : uint8_t
{
    Idle,
    Checking,
    // A newer version, or a downgrade the device allows, was found and can be installed.
    Available,
    Downloading,
    // An image uploaded from the Management Interface is arriving.
    Receiving,
    Verifying,
    Installing,
    // Installed; the device restarts in a moment.
    Restarting,
};

// "idle", "checking", "available", "downloading", "receiving", "verifying", "installing" or
// "restarting".
const char* toString(UpdateState state);

// How to act on an update a check finds.
enum class InstallPolicy : uint8_t
{
    // Only raise onUpdateAvailable; installing waits for install().
    Notify,
    // Install it, once the install condition (if any) allows; until then it waits quietly.
    Install,
};

// The update a Manifest offers, for onUpdateAvailable and friends.
struct UpdateInfo
{
    std::string version;
    // Release notes as plain text; may be empty.
    std::string notes;
    // Bytes.
    size_t size = 0;
    // The version is older than the installed one: a downgrade the Manifest and
    // allowDowngrade() both agreed to.
    bool downgrade = false;
};

// Passed to onUpdateProgress listeners.
struct UpdateProgress
{
    // 0 to 100.
    uint8_t percent = 0;
};

// Passed to onUpdateFailed listeners.
struct UpdateError
{
    UpdateErrorCode code = UpdateErrorCode::None;
    // The HTTP status for HttpStatus, otherwise 0.
    int httpStatus = 0;
    // The version being checked for or installed; empty for a failed check.
    std::string version;
    // For Blocked: why the install condition refused, as the sketch said it; may be empty.
    std::string reason;
};

// How an install attempt ended. Pending: installed, waiting for the new firmware to confirm.
enum class UpdateOutcome : uint8_t
{
    None,
    Pending,
    Succeeded,
    Failed,
    RolledBack,
};

// "none", "pending", "succeeded", "failed" or "rolled-back".
const char* toString(UpdateOutcome outcome);

enum class UpdateMethod : uint8_t
{
    Manual,
    Automatic,
    // The Owner uploaded the image in the Management Interface.
    Upload,
};

// "manual", "automatic" or "upload".
const char* toString(UpdateMethod method);

// What a connection to the Update Server is for, in onUpdateStarting and onUpdateEnded.
enum class UpdateActivity : uint8_t
{
    // Fetching the channel's Manifest.
    Check,
    // Downloading the image to install.
    Download,
};

// "check" or "download".
const char* toString(UpdateActivity activity);

// What came of asking for a check or an install: check() and install() return it. It converts
// to true only when the check or install started, so `if (esp.updates().check())` works.
struct UpdateStart
{
    enum class Kind : uint8_t
    {
        // The check or install is running (or waits for onUpdateStarting's listeners).
        Started,
        // Another check, download, upload or install is running.
        Busy,
        // Updates can't work now: before begin(), no Update Server, or not connected. `reason`
        // says which.
        NotReady,
        // install(): there's no update to install; check() first.
        NothingAvailable,
        // Refused, with `error` (also raised through onUpdateFailed): Blocked with the install
        // condition's `reason`, Unsigned, NoSpace or NoOtaPartition. Too little memory
        // shows a process() later, through onUpdateFailed.
        Refused,
    };

    Kind kind = Kind::NotReady;
    UpdateErrorCode error = UpdateErrorCode::None;
    std::string reason;

    operator bool() const
    {
        return kind == Kind::Started;
    }
};

// "started", "busy", "not-ready", "nothing-available" or "refused".
const char* toString(UpdateStart::Kind kind);

// The most recent install attempt, kept across restarts (F17.11).
struct UpdateRecord
{
    UpdateOutcome outcome = UpdateOutcome::None;
    std::string fromVersion;
    std::string toVersion;
    UpdateMethod method = UpdateMethod::Manual;
    UpdateErrorCode error = UpdateErrorCode::None;
    // Seconds since 1970-01-01 UTC when Network Time was synchronised, else 0.
    int64_t epoch = 0;
    // toVersion is older than fromVersion.
    bool downgrade = false;
};

}  // namespace espmgr
