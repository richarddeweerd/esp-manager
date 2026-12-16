#include "core/UpdateAdmission.h"

#include "core/Base64.h"
#include "core/SemVer.h"
#include "core/Sha256.h"

#include <optional>
#include <vector>

namespace espmgr
{

namespace
{

constexpr const char* kTag = "update";

// How a refusal's log line starts for `source`.
const char* refusing(OfferSource source)
{
    return source == OfferSource::Upload ? "refusing the upload" : "refusing to install";
}

}  // namespace

UpdateAdmission::Verdict UpdateAdmission::refuse(UpdateErrorCode code,
                                                 const std::string& reason) const
{
    Verdict verdict;
    verdict.kind = Verdict::Kind::Refused;
    verdict.error = code;
    verdict.reason = reason;
    return verdict;
}

UpdateAdmission::Verdict UpdateAdmission::judge(const Manifest& manifest, OfferSource source,
                                                const Situation& now) const
{
    // Nothing in the Manifest counts before its signature is checked. Without a Public Key,
    // admit() refuses unless allowUnsigned().
    if (publicKey != nullptr)
    {
        if (manifest.manifestSignature.empty())
        {
            log_.error(kTag, "refusing the Manifest: it has no manifestSignature (sign it with "
                             "scripts/sign-firmware.py from EspManager 0.7.0 or later)");
            return refuse(UpdateErrorCode::Unsigned);
        }
        const std::optional<std::vector<uint8_t>> signature =
            decodeBase64(manifest.manifestSignature);
        const Sha256Digest digest = sha256(signedStatement(manifest, now.channel));
        if (!signature || !now.driver.verifySignature(publicKey, digest, *signature))
        {
            log_.error(kTag,
                       "refusing the Manifest: its signature doesn't match the Public Key for "
                       "channel %s",
                       now.channel.c_str());
            return refuse(UpdateErrorCode::SignatureInvalid);
        }
    }

    const std::optional<SemVer> installed = SemVer::parse(now.installed);
    if (!installed)
    {
        log_.error(kTag,
                   "the firmware version \"%s\" isn't a SemVer version; set it with "
                   "esp.setFirmwareVersion()",
                   now.installed.c_str());
        return refuse(UpdateErrorCode::VersionInvalid);
    }
    const std::optional<SemVer> offered = SemVer::parse(manifest.version);
    std::optional<SemVer> minimum;
    if (!manifest.minimumVersion.empty())
    {
        minimum = SemVer::parse(manifest.minimumVersion);
    }
    const std::optional<std::vector<std::string>> downgradeFrom = manifest.downgradeVersions();
    if (!offered || (!manifest.minimumVersion.empty() && !minimum) || !downgradeFrom)
    {
        log_.error(kTag,
                   "the Manifest's version \"%s\", minimumVersion or downgradeFrom isn't valid",
                   manifest.version.c_str());
        return refuse(UpdateErrorCode::VersionInvalid);
    }
    const int order = SemVer::compare(*offered, *installed);
    bool downgrade = false;
    if (order < 0)
    {
        // Only a downgrade both sides agreed to, from this very version.
        bool named = false;
        for (const std::string& version : *downgradeFrom)
        {
            named = named || version == now.installed;
        }
        if (named && !allowDowngrade)
        {
            log_.info(kTag, "the Manifest offers a downgrade to %s; allowDowngrade() isn't set",
                      manifest.version.c_str());
        }
        downgrade = named && allowDowngrade;
    }
    if ((order <= 0 && !downgrade) || manifest.version == now.pending)
    {
        if (source == OfferSource::Upload)
        {
            log_.warn(kTag, "refusing the upload of %s: it isn't newer than %s",
                      manifest.version.c_str(), now.installed.c_str());
        }
        else
        {
            log_.info(kTag, "up to date (%s, offered %s)", now.installed.c_str(),
                      manifest.version.c_str());
        }
        Verdict verdict;
        verdict.kind = Verdict::Kind::NotNewer;
        return verdict;
    }
    if (minimum && SemVer::compare(*installed, *minimum) < 0)
    {
        log_.warn(kTag, "%s can't update to %s, which needs at least %s", now.installed.c_str(),
                  manifest.version.c_str(), manifest.minimumVersion.c_str());
        return refuse(UpdateErrorCode::TooOld);
    }
    Verdict verdict;
    verdict.kind = Verdict::Kind::Accepted;
    verdict.downgrade = downgrade;
    return verdict;
}

UpdateAdmission::Verdict UpdateAdmission::admit(const Offer& offer, const Situation& now) const
{
    const char* const prefix = refusing(offer.source);
    if (publicKey == nullptr && !allowUnsigned)
    {
        log_.error(kTag, "%s: no Public Key set (setPublicKey())", prefix);
        return refuse(UpdateErrorCode::Unsigned);
    }
    const size_t slot = now.driver.slotSize();
    if (slot == 0)
    {
        log_.error(kTag, "%s: the partition table has no second OTA slot", prefix);
        return refuse(UpdateErrorCode::NoOtaPartition);
    }
    if (offer.manifest.size > slot)
    {
        log_.error(kTag, "%s: %lu bytes don't fit the %lu-byte OTA slot", prefix,
                   static_cast<unsigned long>(offer.manifest.size),
                   static_cast<unsigned long>(slot));
        return refuse(UpdateErrorCode::NoSpace);
    }
    if (offer.source == OfferSource::Upload && system_.freeHeap() < kMinFreeHeapUpload)
    {
        log_.error(kTag, "%s: only %lu bytes of heap free", prefix,
                   static_cast<unsigned long>(system_.freeHeap()));
        return refuse(UpdateErrorCode::LowMemory);
    }
    // Last, so the sketch is only asked about an update that could be installed.
    std::string reason;
    if (installCondition && !installCondition(reason))
    {
        if (reason.size() > kMaxReasonLength)
        {
            reason.resize(kMaxReasonLength);
        }
        // Not logged here: a waiting automatic install asks again on every process().
        return refuse(UpdateErrorCode::Blocked, reason);
    }
    Verdict verdict;
    verdict.kind = Verdict::Kind::Accepted;
    verdict.downgrade = offer.info.downgrade;
    return verdict;
}

}  // namespace espmgr
