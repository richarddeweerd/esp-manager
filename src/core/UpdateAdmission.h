#pragma once

#include "core/Logger.h"
#include "core/Manifest.h"
#include "core/System.h"
#include "core/UpdateDriver.h"
#include "core/UpdateTypes.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace espmgr
{

// Where an Offer came from.
enum class OfferSource : uint8_t
{
    // The Manifest of the device's Update Channel.
    Server,
    // A file the Owner uploaded in the Management Interface.
    Upload,
};

// Newer firmware the device has found and may install (an Offer, in the glossary). A device holds
// at most one; an upload that fails puts the previous one back.
struct Offer
{
    // What onUpdateAvailable and the Management Interface show; an empty version means none.
    UpdateInfo info;
    Manifest manifest;
    // Where to download the image; empty for an upload.
    std::string imageUrl;
    OfferSource source = OfferSource::Server;

    bool empty() const
    {
        return info.version.empty();
    }
};

// Decides whether firmware may be installed, the same way for the Update Server and for uploads
// (ADR 0009, 0010, 0011): first whether a Manifest is an Offer at all (judge()), then, just before
// installing, whether this Offer may be installed now (admit()). It only answers and logs why
// (except Blocked, which the caller logs); raising onUpdateFailed and keeping the history is
// UpdateManager's.
class UpdateAdmission
{
public:
    // What the decisions depend on that changes while the device runs.
    struct Situation
    {
        UpdateDriver& driver;
        // setFirmwareVersion().
        std::string installed;
        // Installed but not started yet: never offered again.
        std::string pending;
        // The device's Update Channel, which the Manifest's signature covers.
        std::string channel;
    };

    struct Verdict
    {
        enum class Kind : uint8_t
        {
            Accepted,
            // The same or an older version (without an agreed downgrade): not an error, so no
            // onUpdateFailed.
            NotNewer,
            // `error`, raised through onUpdateFailed; `reason` for Blocked.
            Refused,
        };
        Kind kind = Kind::Refused;
        UpdateErrorCode error = UpdateErrorCode::None;
        std::string reason;
        // Accepted by judge(): the Manifest offers an agreed downgrade.
        bool downgrade = false;

        explicit operator bool() const
        {
            return kind == Kind::Accepted;
        }
    };

    // Free heap an upload needs (no TLS connection; a download's memory is checked when it
    // starts).
    static constexpr uint32_t kMinFreeHeapUpload = 40 * 1024;
    // The longest install condition reason kept.
    static constexpr size_t kMaxReasonLength = 64;

    UpdateAdmission(Logger& log, System& system) : log_(log), system_(system)
    {
    }

    UpdateAdmission(const UpdateAdmission&) = delete;
    UpdateAdmission& operator=(const UpdateAdmission&) = delete;

    // The trust rules (setPublicKey(), allowUnsigned(), allowDowngrade(),
    // setInstallCondition()). The key isn't copied.
    const char* publicKey = nullptr;
    bool allowUnsigned = false;
    bool allowDowngrade = false;
    std::function<bool(std::string& reason)> installCondition;

    // Whether `manifest` is an Offer: its signature for the device's channel when a Public Key is
    // set (nothing in it counts before that), then the version rules and minimumVersion.
    Verdict judge(const Manifest& manifest, OfferSource source, const Situation& now) const;
    // Whether `offer` may be installed now: a Public Key unless allowUnsigned(), a second OTA
    // slot, room in it, an upload's memory, and the install condition last, so it's never asked
    // about an update that would be refused anyway.
    Verdict admit(const Offer& offer, const Situation& now) const;

private:
    Verdict refuse(UpdateErrorCode code, const std::string& reason = "") const;

    Logger& log_;
    System& system_;
};

}  // namespace espmgr
