#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace espmgr
{

// The JSON file on the Update Server that describes the latest firmware of one Update Channel
// (US17.1.2), for example
//   {"version": "1.4.2", "url": "firmware-1.4.2.bin", "size": 1048576, "sha256": "…",
//    "manifestSignature": "…", "minimumVersion": "1.2.0", "downgradeFrom": "", "notes": "…"}
// Unknown fields are ignored. What the device decides on is signed: see signedStatement().
struct Manifest
{
    // The largest Manifest read.
    static constexpr size_t kMaxSize = 4096;
    // Longer release notes are cut off.
    static constexpr size_t kMaxNotes = 1024;
    // The most versions downgradeFrom may name.
    static constexpr size_t kMaxDowngradeFrom = 8;

    std::string version;
    // As written; resolveUrl() makes it absolute.
    std::string url;
    size_t size = 0;
    // 64 hex digits, lower case.
    std::string sha256;
    // Base64 ECDSA signature over the image's SHA-256, for devices on 0.6.0. Ignored: the
    // signed sha256 already pins the image.
    std::string signature;
    // Base64 ECDSA signature over the SHA-256 of signedStatement(); may be empty.
    std::string manifestSignature;
    std::string minimumVersion;
    // Comma-separated exact versions this Manifest replaces when it offers an older version
    // (a downgrade); empty for an ordinary release.
    std::string downgradeFrom;
    std::string notes;

    // Nothing if `json` isn't one JSON object, or lacks version, url, size (above 0) or sha256
    // (64 hex digits). Versions aren't checked here.
    static std::optional<Manifest> parse(const std::string& json);

    // The versions in downgradeFrom; nothing if it names more than 8, or anything that isn't a
    // SemVer version (no spaces around the commas).
    std::optional<std::vector<std::string>> downgradeVersions() const;
};

// The text the Manifest's manifestSignature signs, for the device's own Update Channel:
//   espmgr-manifest-v1\n version:…\n size:…\n sha256:…\n channel:…\n minimumVersion:…\n
//   downgradeFrom:…\n notes:<bytes>\n <notes>\n
// one field per line in this order, an absent field with an empty value. The url isn't signed,
// since sha256 pins the image wherever it comes from. scripts/sign-firmware.py writes the same.
std::string signedStatement(const Manifest& manifest, const std::string& channel);

// The image URL of a Manifest fetched from `manifestUrl`: `url` itself when it starts with
// "https://", the origin's path for "/…", or else the Manifest's folder plus `url`. Empty for
// any other scheme, so images only ever come over HTTPS.
std::string resolveUrl(const std::string& manifestUrl, const std::string& url);

// `url` without its query string, for logging: a token in the query must not reach the log.
std::string withoutQuery(const std::string& url);

}  // namespace espmgr
