// Firmware updates (EP17): checking, signed Manifests, downgrades, installing, policy, failures,
// events, confirming, rollback and the history record.

#include <EspManager.h>
#include <FakePlatform.h>
#include <unity.h>

#include <functional>
#include <string>
#include <vector>

using espmgr::ConnectionState;
using espmgr::FakePlatform;
using espmgr::FakeUpdateDriver;
using espmgr::InstallPolicy;
using espmgr::LogLevel;
using espmgr::PortalState;
using espmgr::UpdateDriver;
using espmgr::UpdateError;
using espmgr::UpdateErrorCode;
using espmgr::UpdateInfo;
using espmgr::UpdateManager;
using espmgr::UpdateMethod;
using espmgr::UpdateOutcome;
using espmgr::UpdateProgress;
using espmgr::UpdateStart;
using espmgr::UpdateState;

namespace
{

constexpr const char* kServer = "https://updates.example.com/lamp/";
constexpr const char* kKey = "-----BEGIN PUBLIC KEY-----\nTEST\n-----END PUBLIC KEY-----\n";
constexpr size_t kSize = 1000;

UpdateDriver::Sha256 imageHash()
{
    UpdateDriver::Sha256 hash{};
    for (size_t i = 0; i < hash.size(); ++i)
    {
        hash[i] = static_cast<uint8_t>(i);
    }
    return hash;
}

const char* kHashHex = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";

// `json` with the manifestSignature the fake driver accepts for `channel`.
std::string signedFor(const std::string& json, const std::string& channel = "stable")
{
    const std::optional<espmgr::Manifest> parsed = espmgr::Manifest::parse(json);
    TEST_ASSERT_TRUE(parsed.has_value());
    return json.substr(0, json.size() - 1) + R"(,"manifestSignature":")" +
           FakeUpdateDriver::signFor(*parsed, channel) + "\"}";
}

std::string unsignedManifest(const std::string& version, const std::string& extra = "")
{
    return R"({"version":")" + version + R"(","url":"fw.bin","size":)" + std::to_string(kSize) +
           R"(,"sha256":")" + kHashHex + R"(","signature":"MEUCIQ==","notes":"Better")" + extra +
           "}";
}

std::string manifest(const std::string& version, const std::string& extra = "")
{
    return signedFor(unsignedManifest(version, extra));
}

// Replaces the first `from` in `text` with `to`.
std::string replaced(std::string text, const std::string& from, const std::string& to)
{
    const size_t at = text.find(from);
    TEST_ASSERT_TRUE(at != std::string::npos);
    return text.replace(at, from.size(), to);
}

// An EspManager on fakes with a Saved Network, running firmware 1.0.0 with updates set up.
struct Device
{
    FakePlatform fakes;
    EspManager esp{fakes.platform};
    std::vector<std::string> events;
    std::vector<UpdateError> failures;
    std::vector<uint8_t> percents;

    explicit Device(bool setUp = true)
    {
        fakes.wifi.scanStartSucceeds = false;
        esp.setLogLevel(LogLevel::Debug);
        esp.setFirmwareVersion("1.0.0");
        TEST_ASSERT_TRUE(esp.networks().save("Home", "correct horse"));
        esp.onUpdateAvailable([this](const UpdateInfo& i)
                              { events.push_back("available " + i.version); })
            .onUpdateStarted([this](const UpdateInfo& i)
                             { events.push_back("started " + i.version); })
            .onUpdateProgress([this](const UpdateProgress& p) { percents.push_back(p.percent); })
            .onUpdateCompleted([this](const UpdateInfo& i)
                               { events.push_back("completed " + i.version); })
            .onUpdateFailed(
                [this](const UpdateError& e)
                {
                    failures.push_back(e);
                    events.push_back(std::string("failed ") + espmgr::toString(e.code));
                });
        if (setUp)
        {
            TEST_ASSERT_TRUE(esp.updates().setServer(kServer));
            esp.updates().setPublicKey(kKey);
        }
    }

    UpdateManager& updates()
    {
        return esp.updates();
    }

    void connect()
    {
        esp.begin();
        esp.process();
        fakes.wifi.completeConnect(11);
        esp.process();
        TEST_ASSERT_EQUAL(ConnectionState::Connected, esp.state());
    }

    void advance(uint32_t ms)
    {
        fakes.clock.advance(ms);
        esp.process();
    }

    // Lets onUpdateStarting's listeners run, then the connection to the Update Server open.
    void settle()
    {
        esp.process();
        esp.process();
    }

    // Checks and answers with `json`.
    void checkWith(const std::string& json)
    {
        TEST_ASSERT_TRUE(updates().check());
        esp.process();  // onUpdateStarting's listeners
        esp.process();  // the connection opens
        fakes.updates.finishFetch(json);
        esp.process();
    }

    // Checks, finds 2.0.0 and installs it until the download is done and verified.
    void installNewVersion()
    {
        checkWith(manifest("2.0.0"));
        TEST_ASSERT_EQUAL(UpdateState::Available, updates().state());
        TEST_ASSERT_TRUE(updates().install());
        esp.process();  // onUpdateStarting's listeners
        esp.process();  // the download starts
        fakes.updates.finishDownload(kSize, imageHash());
        esp.process();  // download done: verifying
        esp.process();  // verified and installed
    }
};

}  // namespace

void setUp()
{
}

void tearDown()
{
}

void test_updates_need_a_server_and_a_connection()
{
    Device d(false);
    TEST_ASSERT_FALSE(d.updates().configured());
    TEST_ASSERT_FALSE(d.updates().check());  // before begin()
    d.connect();
    TEST_ASSERT_FALSE(d.updates().check());  // no server
    TEST_ASSERT_TRUE(d.fakes.log.contains("no Update Server set"));
    TEST_ASSERT_TRUE(d.updates().setServer(kServer));
    TEST_ASSERT_TRUE(d.updates().configured());
    d.fakes.wifi.loseConnection();
    d.esp.process();
    TEST_ASSERT_FALSE(d.updates().check());
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
}

void test_server_and_channel_are_checked()
{
    Device d(false);
    UpdateManager& u = d.updates();
    TEST_ASSERT_FALSE(u.setServer("http://updates.example.com/"));
    TEST_ASSERT_FALSE(u.setServer("https://"));
    TEST_ASSERT_FALSE(u.setServer("https://example.com/a b/"));
    TEST_ASSERT_FALSE(u.setServer("https://example.com/" + std::string(250, 'a')));
    TEST_ASSERT_EQUAL_STRING("", u.manifestUrl().c_str());
    TEST_ASSERT_TRUE(u.setServer("https://example.com/lamp"));
    TEST_ASSERT_EQUAL_STRING("https://example.com/lamp/stable.json", u.manifestUrl().c_str());
    TEST_ASSERT_TRUE(u.setChannel("beta_2-x"));
    TEST_ASSERT_EQUAL_STRING("https://example.com/lamp/beta_2-x.json", u.manifestUrl().c_str());
    TEST_ASSERT_FALSE(u.setChannel(""));
    TEST_ASSERT_FALSE(u.setChannel("be/ta"));
    TEST_ASSERT_FALSE(u.setChannel(std::string(33, 'a')));
    TEST_ASSERT_EQUAL_STRING("beta_2-x", u.channel().c_str());
}

void test_a_check_fetches_the_manifest_with_headers_and_root_ca()
{
    Device d;
    static const char* ca = "-----BEGIN CERTIFICATE-----\nCA\n-----END CERTIFICATE-----\n";
    d.updates().setRootCa(ca);
    TEST_ASSERT_TRUE(d.updates().addHeader("Authorization", "Bearer s3cret-token"));
    d.connect();
    TEST_ASSERT_TRUE(d.updates().check());
    TEST_ASSERT_EQUAL(UpdateState::Checking, d.updates().state());
    TEST_ASSERT_FALSE(d.updates().check());  // busy
    // The connection opens once onUpdateStarting's listeners have run.
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
    d.esp.process();
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.fetches);
    const espmgr::UpdateRequest& request = d.fakes.updates.requests.back();
    TEST_ASSERT_EQUAL_STRING("https://updates.example.com/lamp/stable.json", request.url.c_str());
    TEST_ASSERT_EQUAL(1, request.headers.size());
    TEST_ASSERT_EQUAL_STRING("Authorization", request.headers[0].first.c_str());
    TEST_ASSERT_EQUAL_STRING("Bearer s3cret-token", request.headers[0].second.c_str());
    TEST_ASSERT_EQUAL_PTR(ca, request.rootCa);
    TEST_ASSERT_EQUAL(espmgr::Manifest::kMaxSize, d.fakes.updates.fetchMax);
    TEST_ASSERT_FALSE(d.fakes.log.contains("s3cret"));
}

void test_headers_are_limited_and_never_logged()
{
    Device d;
    for (int i = 0; i < 4; ++i)
    {
        TEST_ASSERT_TRUE(d.updates().addHeader("X-" + std::to_string(i), "v"));
    }
    TEST_ASSERT_FALSE(d.updates().addHeader("X-5", "hidden-value"));
    TEST_ASSERT_FALSE(d.fakes.log.contains("hidden-value"));
    Device e;
    TEST_ASSERT_FALSE(e.updates().addHeader("", "v"));
    TEST_ASSERT_FALSE(e.updates().addHeader("Bad Name", "v"));
    TEST_ASSERT_FALSE(e.updates().addHeader("X-A", "line\r\nX-B: injected"));
}

void test_a_newer_version_is_available_and_announced_once()
{
    Device d;
    d.connect();
    d.checkWith(manifest("2.0.0"));
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
    TEST_ASSERT_EQUAL_STRING("2.0.0", d.updates().available().version.c_str());
    TEST_ASSERT_EQUAL_STRING("Better", d.updates().available().notes.c_str());
    TEST_ASSERT_EQUAL(kSize, d.updates().available().size);
    d.checkWith(manifest("2.0.0"));
    TEST_ASSERT_EQUAL(1, d.events.size());
    TEST_ASSERT_EQUAL_STRING("available 2.0.0", d.events[0].c_str());
    d.checkWith(manifest("2.1.0"));
    TEST_ASSERT_EQUAL_STRING("available 2.1.0", d.events.back().c_str());
}

void test_the_same_or_an_older_version_is_no_update()
{
    Device d;
    d.connect();
    d.checkWith(manifest("1.0.0"));
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    d.checkWith(manifest("0.9.0"));
    d.checkWith(manifest("1.0.0-rc.1"));
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    TEST_ASSERT_TRUE(d.events.empty());
    TEST_ASSERT_TRUE(d.fakes.log.contains("up to date"));
}

void test_a_check_short_of_memory_reports_low_memory_and_logs_the_heap()
{
    Device d;
    d.connect();
    TEST_ASSERT_TRUE(d.updates().check());
    d.esp.process();
    d.esp.process();  // the connection opens
    d.fakes.updates.failToOpen(UpdateErrorCode::LowMemory, 2620, 1812);
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.failures.size());
    TEST_ASSERT_EQUAL(UpdateErrorCode::LowMemory, d.failures[0].code);
    TEST_ASSERT_TRUE(d.fakes.log.contains("update failed: low-memory"));
    TEST_ASSERT_TRUE(d.fakes.log.contains(
        "memory when the connection failed: 2620 bytes free, largest block 1812"));
}

void test_a_failure_without_measurements_logs_no_memory_line()
{
    Device d;
    d.connect();
    TEST_ASSERT_TRUE(d.updates().check());
    d.esp.process();
    d.esp.process();  // the connection opens
    d.fakes.updates.fail(UpdateErrorCode::ServerUnreachable);
    d.esp.process();
    TEST_ASSERT_FALSE(d.fakes.log.contains("memory when the connection failed"));
}

void test_a_failed_check_raises_the_error_and_keeps_what_was_available()
{
    Device d;
    d.connect();
    TEST_ASSERT_TRUE(d.updates().check());
    d.esp.process();
    d.esp.process();  // the connection opens
    d.fakes.updates.fail(UpdateErrorCode::ServerUnreachable);
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    TEST_ASSERT_EQUAL(1, d.failures.size());
    TEST_ASSERT_EQUAL(UpdateErrorCode::ServerUnreachable, d.failures[0].code);
    TEST_ASSERT_EQUAL(UpdateErrorCode::ServerUnreachable, d.updates().lastError().code);

    d.checkWith(manifest("2.0.0"));
    TEST_ASSERT_TRUE(d.updates().check());
    d.esp.process();
    d.esp.process();  // the connection opens
    d.fakes.updates.fail(UpdateErrorCode::HttpStatus, 404);
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateErrorCode::HttpStatus, d.failures.back().code);
    TEST_ASSERT_EQUAL(404, d.failures.back().httpStatus);
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
    TEST_ASSERT_EQUAL_STRING("2.0.0", d.updates().available().version.c_str());
}

void test_invalid_manifests_and_versions_are_errors()
{
    Device d;
    d.connect();
    d.checkWith("{not json");
    TEST_ASSERT_EQUAL(UpdateErrorCode::ManifestInvalid, d.failures.back().code);
    d.checkWith(manifest("2.0"));
    TEST_ASSERT_EQUAL(UpdateErrorCode::VersionInvalid, d.failures.back().code);
    d.checkWith(manifest("2.0.0", R"(,"minimumVersion":"one")"));
    TEST_ASSERT_EQUAL(UpdateErrorCode::VersionInvalid, d.failures.back().code);
    // An image anywhere but https:// is refused.
    d.checkWith(signedFor(R"({"version":"2.0.0","url":"http://evil/fw.bin","size":10,"sha256":")" +
                          std::string(kHashHex) + R"("})"));
    TEST_ASSERT_EQUAL(UpdateErrorCode::ManifestInvalid, d.failures.back().code);
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());

    d.esp.setFirmwareVersion("v1");
    d.checkWith(manifest("2.0.0"));
    TEST_ASSERT_EQUAL(UpdateErrorCode::VersionInvalid, d.failures.back().code);
    TEST_ASSERT_TRUE(d.fakes.log.contains("isn't a SemVer version"));
}

void test_a_device_below_the_minimum_version_is_too_old()
{
    Device d;
    d.connect();
    d.checkWith(manifest("3.0.0", R"(,"minimumVersion":"1.2.0")"));
    TEST_ASSERT_EQUAL(UpdateErrorCode::TooOld, d.failures.back().code);
    TEST_ASSERT_EQUAL_STRING("3.0.0", d.failures.back().version.c_str());
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    d.checkWith(manifest("3.0.0", R"(,"minimumVersion":"1.0.0")"));
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
}

void test_the_manifest_signature_is_checked_before_downloading()
{
    Device d;
    d.connect();
    d.fakes.updates.signatureValid = false;
    d.checkWith(manifest("2.0.0"));
    TEST_ASSERT_EQUAL(UpdateErrorCode::SignatureInvalid, d.failures.back().code);
    TEST_ASSERT_EQUAL_STRING("", d.failures.back().version.c_str());
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    TEST_ASSERT_EQUAL_STRING("", d.updates().available().version.c_str());
    TEST_ASSERT_FALSE(d.updates().install());
    TEST_ASSERT_EQUAL(0, d.fakes.updates.downloads);
    TEST_ASSERT_EQUAL(1, d.events.size());  // only the failure
    TEST_ASSERT_TRUE(d.fakes.log.contains("doesn't match the Public Key for channel stable"));
}

void test_a_manifest_without_a_manifest_signature_is_unsigned()
{
    Device d;
    d.connect();
    // Signed the 0.6.0 way only: the image signature doesn't cover the version.
    d.checkWith(unsignedManifest("2.0.0"));
    TEST_ASSERT_EQUAL(UpdateErrorCode::Unsigned, d.failures.back().code);
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    TEST_ASSERT_EQUAL(0, d.fakes.updates.verifications);
    TEST_ASSERT_TRUE(d.fakes.log.contains("no manifestSignature"));
}

void test_changing_a_signed_field_breaks_the_signature()
{
    const std::string good = manifest("2.0.0", R"(,"minimumVersion":"1.0.0")");
    const std::string hash2 = "f" + std::string(kHashHex).substr(1);
    const std::string relabelled[] = {
        replaced(good, R"("version":"2.0.0")", R"("version":"3.0.0")"),
        replaced(good, R"("size":1000)", R"("size":1001)"),
        replaced(good, kHashHex, hash2),
        replaced(good, R"("notes":"Better")", R"("notes":"Better!")"),
        replaced(good, R"("minimumVersion":"1.0.0")", R"("minimumVersion":"0.1.0")"),
        replaced(good, R"("minimumVersion":"1.0.0")",
                 R"("minimumVersion":"1.0.0","downgradeFrom":"1.0.0")"),
    };
    for (const std::string& json : relabelled)
    {
        Device d;
        d.connect();
        d.checkWith(json);
        TEST_ASSERT_EQUAL(UpdateErrorCode::SignatureInvalid, d.failures.back().code);
        TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    }
    // The url isn't signed: the signed sha256 pins the image wherever it comes from.
    Device d;
    d.connect();
    d.checkWith(
        replaced(good, R"("url":"fw.bin")", R"("url":"https://mirror.example.com/fw.bin")"));
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
    TEST_ASSERT_TRUE(d.updates().install());
    d.settle();
    TEST_ASSERT_EQUAL_STRING("https://mirror.example.com/fw.bin",
                             d.fakes.updates.requests.back().url.c_str());
}

void test_a_manifest_is_signed_for_one_channel()
{
    const std::string beta = signedFor(unsignedManifest("2.0.0-beta.1"), "beta");
    Device d;
    d.connect();
    d.checkWith(beta);
    TEST_ASSERT_EQUAL(UpdateErrorCode::SignatureInvalid, d.failures.back().code);

    Device e;
    TEST_ASSERT_TRUE(e.updates().setChannel("beta"));
    e.connect();
    e.checkWith(beta);
    TEST_ASSERT_EQUAL(UpdateState::Available, e.updates().state());
    TEST_ASSERT_TRUE(e.failures.empty());
}

// Devices on 1.1.0, offered 1.0.3 by a Manifest that replaces 1.1.0 and 1.1.1.
std::string downgradeManifest(const std::string& from = "1.1.0,1.1.1",
                              const std::string& version = "1.0.3", const std::string& extra = "")
{
    return manifest(version, R"(,"downgradeFrom":")" + from + "\"" + extra);
}

void test_a_downgrade_needs_allow_downgrade()
{
    Device d;
    d.esp.setFirmwareVersion("1.1.0");
    d.connect();
    d.checkWith(downgradeManifest());
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    TEST_ASSERT_TRUE(d.events.empty());
    TEST_ASSERT_TRUE(d.fakes.log.contains("allowDowngrade() isn't set"));

    d.updates().allowDowngrade();
    d.checkWith(downgradeManifest());
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
    TEST_ASSERT_EQUAL_STRING("1.0.3", d.updates().available().version.c_str());
    TEST_ASSERT_TRUE(d.updates().available().downgrade);
    TEST_ASSERT_EQUAL_STRING("available 1.0.3", d.events.back().c_str());
    TEST_ASSERT_TRUE(d.fakes.log.contains("downgrade available: 1.1.0 -> 1.0.3"));
    TEST_ASSERT_TRUE(d.esp.status().update.downgrade);
}

void test_a_downgrade_is_offered_only_from_the_versions_it_names()
{
    Device d;
    d.updates().allowDowngrade();
    d.esp.setFirmwareVersion("1.2.0");
    d.connect();
    // Replayed later: devices have moved on to 1.2.0, which the list doesn't name.
    d.checkWith(downgradeManifest());
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    // An older version without a list is never offered.
    d.checkWith(manifest("1.0.3"));
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    // Exact versions: 1.2.0+build.7 isn't 1.2.0.
    d.checkWith(downgradeManifest("1.2.0+build.7"));
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    // The same version is never offered, so a device that went back stays there.
    d.esp.setFirmwareVersion("1.0.3");
    d.checkWith(downgradeManifest("1.0.3"));
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    TEST_ASSERT_TRUE(d.events.empty());
}

void test_a_downgrade_still_respects_the_minimum_version()
{
    Device d;
    d.updates().allowDowngrade();
    d.esp.setFirmwareVersion("1.1.0");
    d.connect();
    d.checkWith(downgradeManifest("1.1.0", "1.0.3", R"(,"minimumVersion":"1.1.1")"));
    TEST_ASSERT_EQUAL(UpdateErrorCode::TooOld, d.failures.back().code);
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
}

void test_a_newer_version_with_a_downgrade_list_is_an_ordinary_update()
{
    Device d;
    d.connect();
    d.checkWith(downgradeManifest("3.0.0", "2.0.0"));
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
    TEST_ASSERT_FALSE(d.updates().available().downgrade);
}

void test_an_invalid_downgrade_list_is_a_version_error()
{
    const std::string nine = "2.0.1,2.0.2,2.0.3,2.0.4,2.0.5,2.0.6,2.0.7,2.0.8,2.0.9";
    const std::string lists[] = {"1.1.0, 1.1.1", "v1.1.0", "1.1.0,", ",1.1.0", nine};
    for (const std::string& list : lists)
    {
        Device d;
        d.updates().allowDowngrade();
        d.esp.setFirmwareVersion("1.1.0");
        d.connect();
        d.checkWith(downgradeManifest(list));
        TEST_ASSERT_EQUAL(UpdateErrorCode::VersionInvalid, d.failures.back().code);
    }
    Device d;
    d.updates().allowDowngrade();
    d.esp.setFirmwareVersion("2.0.8");
    d.connect();
    d.checkWith(downgradeManifest(nine.substr(0, nine.rfind(','))));
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
}

void test_an_installed_downgrade_is_recorded()
{
    Device d;
    d.updates().allowDowngrade();
    d.esp.setFirmwareVersion("1.1.0");
    d.connect();
    d.checkWith(downgradeManifest());
    TEST_ASSERT_TRUE(d.updates().install());
    d.esp.process();
    d.esp.process();  // the connection opens
    d.fakes.updates.finishDownload(kSize, imageHash());
    d.esp.process();
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateState::Restarting, d.updates().state());
    TEST_ASSERT_EQUAL_STRING("completed 1.0.3", d.events.back().c_str());
    TEST_ASSERT_TRUE(d.updates().lastResult().downgrade);
    TEST_ASSERT_EQUAL_STRING("1.1.0", d.updates().lastResult().fromVersion.c_str());
    TEST_ASSERT_EQUAL_STRING("1.0.3", d.updates().lastResult().toVersion.c_str());
    TEST_ASSERT_EQUAL(1,
                      d.fakes.storage.getU32(UpdateManager::kNamespace, "downgrade").value_or(0));
}

void test_an_install_downloads_verifies_activates_and_restarts()
{
    Device d;
    d.connect();
    d.checkWith(manifest("2.0.0"));
    TEST_ASSERT_TRUE(d.updates().install());
    TEST_ASSERT_EQUAL(UpdateState::Downloading, d.updates().state());
    TEST_ASSERT_EQUAL(0, d.fakes.updates.downloads);
    d.settle();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.downloads);
    TEST_ASSERT_EQUAL_STRING("https://updates.example.com/lamp/fw.bin",
                             d.fakes.updates.requests.back().url.c_str());
    TEST_ASSERT_EQUAL(kSize, d.fakes.updates.downloadSize);
    TEST_ASSERT_FALSE(d.updates().install());
    TEST_ASSERT_FALSE(d.updates().check());

    // Progress per whole percent, at most every 250 ms.
    d.fakes.updates.progress(100);
    d.advance(300);
    d.fakes.updates.progress(200);
    d.advance(100);
    d.fakes.updates.progress(300);
    d.advance(200);
    TEST_ASSERT_EQUAL(30, d.updates().progress());
    d.fakes.updates.finishDownload(kSize, imageHash());
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateState::Verifying, d.updates().state());
    d.esp.process();
    TEST_ASSERT_EQUAL(2, d.percents.size() - 1);
    TEST_ASSERT_EQUAL_UINT8(10, d.percents[0]);
    TEST_ASSERT_EQUAL_UINT8(30, d.percents[1]);
    TEST_ASSERT_EQUAL_UINT8(100, d.percents[2]);

    // Only the Manifest's signature, at the check; the image's hash is checked against it.
    TEST_ASSERT_EQUAL(1, d.fakes.updates.verifications);
    TEST_ASSERT_EQUAL_STRING(kKey, d.fakes.updates.verifiedKey.c_str());
    TEST_ASSERT_EQUAL(32, d.fakes.updates.verifiedSignature.size());
    TEST_ASSERT_EQUAL(1, d.fakes.updates.activations);
    TEST_ASSERT_EQUAL(UpdateState::Restarting, d.updates().state());
    const std::vector<std::string> expected = {"available 2.0.0", "started 2.0.0",
                                               "completed 2.0.0"};
    TEST_ASSERT_EQUAL(expected.size(), d.events.size());
    for (size_t i = 0; i < expected.size(); ++i)
    {
        TEST_ASSERT_EQUAL_STRING(expected[i].c_str(), d.events[i].c_str());
    }
    const espmgr::UpdateRecord& record = d.updates().lastResult();
    TEST_ASSERT_EQUAL(UpdateOutcome::Pending, record.outcome);
    TEST_ASSERT_EQUAL_STRING("1.0.0", record.fromVersion.c_str());
    TEST_ASSERT_EQUAL_STRING("2.0.0", record.toVersion.c_str());
    TEST_ASSERT_EQUAL(UpdateMethod::Manual, record.method);

    // 2 s, then the usual restart delay.
    d.advance(1900);
    d.advance(200);
    TEST_ASSERT_EQUAL(0, d.fakes.system.restarts);
    d.advance(600);
    TEST_ASSERT_EQUAL(1, d.fakes.system.restarts);
}

void test_install_without_a_public_key_is_refused_unless_allowed()
{
    Device d(false);
    TEST_ASSERT_TRUE(d.updates().setServer(kServer));
    d.connect();
    d.checkWith(manifest("2.0.0"));
    TEST_ASSERT_FALSE(d.updates().install());
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateErrorCode::Unsigned, d.failures.back().code);
    TEST_ASSERT_EQUAL(UpdateOutcome::Failed, d.updates().lastResult().outcome);
    TEST_ASSERT_EQUAL(UpdateErrorCode::Unsigned, d.updates().lastResult().error);
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
    TEST_ASSERT_EQUAL(0, d.fakes.updates.downloads);

    d.updates().allowUnsigned();
    TEST_ASSERT_TRUE(d.updates().install());
    d.esp.process();
    d.esp.process();  // the connection opens
    d.fakes.updates.finishDownload(kSize, imageHash());
    d.esp.process();
    d.esp.process();
    TEST_ASSERT_EQUAL(0, d.fakes.updates.verifications);
    TEST_ASSERT_EQUAL(1, d.fakes.updates.activations);
    TEST_ASSERT_TRUE(d.fakes.log.contains("installing an unsigned image"));
}

// check() and install() say why they didn't start (#72).
void test_check_says_why_it_didnt_start()
{
    Device unset(false);
    UpdateStart start = unset.updates().check();
    TEST_ASSERT_EQUAL(UpdateStart::Kind::NotReady, start.kind);
    TEST_ASSERT_EQUAL_STRING("not started", start.reason.c_str());
    unset.connect();
    start = unset.updates().check();
    TEST_ASSERT_EQUAL(UpdateStart::Kind::NotReady, start.kind);
    TEST_ASSERT_EQUAL_STRING("no Update Server", start.reason.c_str());

    Device d;
    d.esp.begin();
    start = d.updates().check();
    TEST_ASSERT_EQUAL(UpdateStart::Kind::NotReady, start.kind);
    TEST_ASSERT_EQUAL_STRING("not connected", start.reason.c_str());
    d.esp.process();
    d.fakes.wifi.completeConnect(11);
    d.esp.process();

    start = d.updates().check();
    TEST_ASSERT_EQUAL(UpdateStart::Kind::Started, start.kind);
    TEST_ASSERT_TRUE(start);
    // As a bool, too: sketches written for 1.1 keep compiling.
    const bool again = d.updates().check();
    TEST_ASSERT_FALSE(again);
    TEST_ASSERT_EQUAL(UpdateStart::Kind::Busy, d.updates().check().kind);
}

void test_install_says_why_it_didnt_start()
{
    Device d;
    TEST_ASSERT_EQUAL(UpdateStart::Kind::NotReady, d.updates().install().kind);
    d.connect();
    TEST_ASSERT_EQUAL(UpdateStart::Kind::NothingAvailable, d.updates().install().kind);
    TEST_ASSERT_TRUE(d.updates().check());
    TEST_ASSERT_EQUAL(UpdateStart::Kind::Busy, d.updates().install().kind);
    d.settle();
    d.fakes.updates.finishFetch(manifest("2.0.0"));
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());

    d.updates().setInstallCondition(
        [](std::string& reason)
        {
            reason = "heating is on";
            return false;
        });
    UpdateStart start = d.updates().install();
    TEST_ASSERT_EQUAL(UpdateStart::Kind::Refused, start.kind);
    TEST_ASSERT_EQUAL(UpdateErrorCode::Blocked, start.error);
    TEST_ASSERT_EQUAL_STRING("heating is on", start.reason.c_str());
    d.updates().setInstallCondition(nullptr);

    d.fakes.updates.slot = kSize - 1;
    start = d.updates().install();
    TEST_ASSERT_EQUAL(UpdateStart::Kind::Refused, start.kind);
    TEST_ASSERT_EQUAL(UpdateErrorCode::NoSpace, start.error);
    d.fakes.updates.slot = kSize;

    TEST_ASSERT_EQUAL(UpdateStart::Kind::Started, d.updates().install().kind);
    TEST_ASSERT_EQUAL(UpdateStart::Kind::Busy, d.updates().install().kind);
    TEST_ASSERT_EQUAL_STRING("nothing-available",
                             espmgr::toString(UpdateStart::Kind::NothingAvailable));
}

void test_install_checks_space_memory_and_partitions_first()
{
    Device d;
    d.connect();
    d.checkWith(manifest("2.0.0"));
    d.fakes.updates.slot = 0;
    TEST_ASSERT_FALSE(d.updates().install());
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateErrorCode::NoOtaPartition, d.failures.back().code);
    d.fakes.updates.slot = kSize - 1;
    TEST_ASSERT_FALSE(d.updates().install());
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateErrorCode::NoSpace, d.failures.back().code);
    d.fakes.updates.slot = kSize;
    // Memory is tested once onUpdateStarting's listeners have had their chance to free some.
    d.fakes.system.heap = 30000;
    TEST_ASSERT_TRUE(d.updates().install());
    d.settle();
    TEST_ASSERT_EQUAL(UpdateErrorCode::LowMemory, d.failures.back().code);
    TEST_ASSERT_EQUAL(0, d.fakes.updates.downloads);
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
    d.fakes.system.heap = 80000;
    TEST_ASSERT_TRUE(d.updates().install());
}

void test_a_wrong_size_or_hash_is_rejected()
{
    struct Case
    {
        size_t bytes;
        bool hashMatches;
        UpdateErrorCode code;
    };
    const Case cases[] = {{kSize - 1, true, UpdateErrorCode::SizeMismatch},
                          {kSize, false, UpdateErrorCode::HashMismatch}};
    for (const Case& c : cases)
    {
        Device d;
        d.connect();
        d.checkWith(manifest("2.0.0"));
        TEST_ASSERT_TRUE(d.updates().install());
        d.esp.process();
        d.esp.process();  // the connection opens
        UpdateDriver::Sha256 hash = imageHash();
        if (!c.hashMatches)
        {
            hash[0] = 0xff;
        }
        d.fakes.updates.finishDownload(c.bytes, hash);
        d.esp.process();
        d.esp.process();
        TEST_ASSERT_EQUAL(c.code, d.failures.back().code);
        TEST_ASSERT_EQUAL(0, d.fakes.updates.activations);
        TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
        TEST_ASSERT_EQUAL(UpdateOutcome::Failed, d.updates().lastResult().outcome);
        TEST_ASSERT_EQUAL(c.code, d.updates().lastResult().error);
    }
}

void test_a_bad_signature_encoding_or_activation_failure_is_an_error()
{
    Device d;
    d.connect();
    d.checkWith(unsignedManifest("2.0.0", R"(,"manifestSignature":"not*base64")"));
    TEST_ASSERT_EQUAL(UpdateErrorCode::SignatureInvalid, d.failures.back().code);
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());

    Device e;
    e.connect();
    e.fakes.updates.activateSucceeds = false;
    e.installNewVersion();
    TEST_ASSERT_EQUAL(UpdateErrorCode::WriteFailed, e.failures.back().code);
}

void test_a_failed_or_interrupted_download_keeps_the_firmware()
{
    Device d;
    d.connect();
    d.checkWith(manifest("2.0.0"));
    TEST_ASSERT_TRUE(d.updates().install());
    d.esp.process();
    d.esp.process();  // the connection opens
    d.fakes.updates.fail(UpdateErrorCode::DownloadFailed);
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateErrorCode::DownloadFailed, d.failures.back().code);
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());

    TEST_ASSERT_TRUE(d.updates().install());
    d.esp.process();
    d.esp.process();  // the connection opens
    d.fakes.wifi.loseConnection();
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.aborts);
    TEST_ASSERT_EQUAL(UpdateErrorCode::DownloadFailed, d.failures.back().code);
    TEST_ASSERT_EQUAL(0, d.fakes.updates.activations);
    TEST_ASSERT_TRUE(d.fakes.log.contains("connection was lost"));
}

void test_automatic_checks_follow_the_connection_and_interval()
{
    Device d;
    d.updates().setAutoCheck(true);
    d.fakes.clock.randomValues.push_back(5000);
    d.connect();
    d.advance(64000);
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
    d.advance(1000);
    d.settle();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.fetches);
    d.fakes.updates.finishFetch(manifest("1.0.0"));
    d.esp.process();
    d.advance(UpdateManager::kDefaultCheckIntervalMs - 2000);
    d.settle();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.fetches);
    d.advance(3000);
    d.settle();
    TEST_ASSERT_EQUAL(2, d.fakes.updates.fetches);
}

void test_a_check_needs_free_heap_and_a_large_enough_block()
{
    Device d;
    d.connect();
    // Plenty free in total, but split up: TLS can't get its record buffer (#64).
    d.fakes.system.largestBlock = UpdateManager::kMinLargestBlock - 1;
    TEST_ASSERT_TRUE(d.updates().check());
    d.settle();
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
    TEST_ASSERT_EQUAL(UpdateErrorCode::LowMemory, d.failures.back().code);
    TEST_ASSERT_TRUE(d.fakes.log.contains("can't check for updates: 180000 bytes of heap free, "
                                          "largest block 20479 (needs 73728 and 20480)"));
    d.fakes.system.largestBlock = UpdateManager::kMinLargestBlock;
    d.fakes.system.heap = UpdateManager::kMinFreeHeap - 1;
    TEST_ASSERT_TRUE(d.updates().check());
    d.settle();
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
    TEST_ASSERT_EQUAL(2, d.failures.size());
    d.fakes.system.heap = UpdateManager::kMinFreeHeap;
    TEST_ASSERT_TRUE(d.updates().check());
    d.settle();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.fetches);
}

void test_the_sketch_sets_the_memory_an_update_needs()
{
    Device d;
    d.connect();
    d.fakes.system.heap = 30000;
    d.fakes.system.largestBlock = 12000;
    d.updates().setMinFreeMemory(30000, 12000);
    TEST_ASSERT_TRUE(d.updates().check());
    d.settle();
    d.fakes.updates.finishFetch(manifest("2.0.0"));
    d.esp.process();
    d.updates().setMinFreeMemory(0, 0);
    d.fakes.system.heap = 1000;
    d.fakes.system.largestBlock = 1000;
    TEST_ASSERT_TRUE(d.updates().install());
    d.settle();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.downloads);
}

void test_an_install_short_of_a_large_block_is_refused()
{
    Device d;
    d.connect();
    d.checkWith(manifest("2.0.0"));
    d.fakes.system.largestBlock = 15000;
    TEST_ASSERT_TRUE(d.updates().install());
    d.settle();
    TEST_ASSERT_EQUAL(UpdateErrorCode::LowMemory, d.failures.back().code);
    TEST_ASSERT_EQUAL(0, d.fakes.updates.downloads);
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
}

void test_an_automatic_check_short_of_memory_waits_a_minute_without_failing()
{
    Device d;
    d.updates().setAutoCheck(true);
    d.fakes.clock.randomValues.push_back(5000);
    d.connect();
    d.fakes.system.largestBlock = 10000;
    d.advance(65000);
    d.settle();
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
    TEST_ASSERT_TRUE(d.failures.empty());
    TEST_ASSERT_TRUE(d.fakes.log.contains("automatic update check put off a minute"));
    d.fakes.system.largestBlock = 110000;
    d.advance(UpdateManager::kLowMemoryRetryMs - 1000);
    d.settle();
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
    d.advance(2000);
    d.settle();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.fetches);
}

void test_automatic_checks_are_off_by_default_and_wait_for_the_portal()
{
    Device d;
    d.connect();
    d.advance(UpdateManager::kDefaultCheckIntervalMs + 100000);
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);

    Device e;
    e.updates().setAutoCheck(true);
    e.connect();
    e.esp.startPortal();
    e.esp.process();
    TEST_ASSERT_EQUAL(PortalState::Active, e.esp.portalState());
    e.advance(200000);
    TEST_ASSERT_EQUAL(0, e.fakes.updates.fetches);
    e.esp.stopPortal();
    e.esp.process();
    e.advance(10);
    TEST_ASSERT_EQUAL(1, e.fakes.updates.fetches);
}

void test_the_check_interval_has_a_minimum()
{
    Device d;
    TEST_ASSERT_FALSE(d.updates().setCheckInterval(60000));
    TEST_ASSERT_EQUAL(UpdateManager::kDefaultCheckIntervalMs, d.updates().checkInterval());
    TEST_ASSERT_TRUE(d.updates().setCheckInterval(UpdateManager::kMinCheckIntervalMs));
}

void test_the_install_policy_installs_when_the_condition_allows()
{
    Device d;
    bool allowed = false;
    d.updates()
        .setInstallPolicy(InstallPolicy::Install)
        .setInstallCondition([&] { return allowed; });
    d.connect();
    d.checkWith(manifest("2.0.0"));
    d.advance(1000);
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
    TEST_ASSERT_EQUAL(0, d.fakes.updates.downloads);
    // Waiting for the condition is quiet: no error, no log line on every process().
    TEST_ASSERT_TRUE(d.failures.empty());
    TEST_ASSERT_FALSE(d.fakes.log.contains("refusing to install"));
    // An install by hand is refused too.
    TEST_ASSERT_FALSE(d.updates().install());
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.failures.size());
    TEST_ASSERT_EQUAL(UpdateErrorCode::Blocked, d.failures.back().code);
    d.failures.clear();
    allowed = true;
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateState::Downloading, d.updates().state());
    d.settle();
    TEST_ASSERT_TRUE(d.failures.empty());
    d.fakes.updates.fail(UpdateErrorCode::DownloadFailed);
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateMethod::Automatic, d.updates().lastResult().method);
    // Not tried again until the next check finds it.
    d.advance(1000);
    TEST_ASSERT_EQUAL(1, d.fakes.updates.downloads);
    d.checkWith(manifest("2.0.0"));
    d.esp.process();
    d.settle();
    TEST_ASSERT_EQUAL(2, d.fakes.updates.downloads);
}

void test_the_install_condition_refuses_an_install_by_hand()
{
    Device d;
    bool heating = true;
    d.updates().setInstallCondition(
        [&](std::string& reason)
        {
            if (heating)
            {
                reason = "heating is on";
            }
            return !heating;
        });
    d.connect();
    d.checkWith(manifest("2.0.0"));
    TEST_ASSERT_EQUAL(InstallPolicy::Notify, d.updates().installPolicy());

    TEST_ASSERT_FALSE(d.updates().install());
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.failures.size());
    TEST_ASSERT_EQUAL(UpdateErrorCode::Blocked, d.failures.back().code);
    TEST_ASSERT_EQUAL_STRING("2.0.0", d.failures.back().version.c_str());
    TEST_ASSERT_EQUAL_STRING("heating is on", d.failures.back().reason.c_str());
    TEST_ASSERT_EQUAL(UpdateErrorCode::Blocked, d.updates().lastError().code);
    TEST_ASSERT_EQUAL_STRING("heating is on", d.updates().lastError().reason.c_str());
    TEST_ASSERT_TRUE(d.fakes.log.contains("refusing to install 2.0.0: heating is on"));
    // Nothing was downloaded, the update stays available, and a refusal isn't an install
    // attempt, so the history record is untouched.
    TEST_ASSERT_EQUAL(0, d.fakes.updates.downloads);
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
    TEST_ASSERT_EQUAL(UpdateOutcome::None, d.updates().lastResult().outcome);

    // Refused again while it lasts; with the Notify policy nothing installs by itself.
    TEST_ASSERT_FALSE(d.updates().install());
    d.esp.process();
    TEST_ASSERT_EQUAL(2, d.failures.size());
    heating = false;
    d.advance(1000);
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());

    // Once the condition allows, the same update installs, and an older reason is gone.
    TEST_ASSERT_TRUE(d.updates().install());
    TEST_ASSERT_EQUAL(UpdateState::Downloading, d.updates().state());
    d.settle();
    d.fakes.updates.finishDownload(kSize, imageHash());
    d.esp.process();
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateState::Restarting, d.updates().state());
    TEST_ASSERT_EQUAL(UpdateOutcome::Pending, d.updates().lastResult().outcome);
    TEST_ASSERT_EQUAL(2, d.failures.size());
}

void test_an_install_condition_without_a_reason_and_a_long_reason()
{
    Device d;
    bool allowed = false;
    d.updates().setInstallCondition([&] { return allowed; });
    d.connect();
    d.checkWith(manifest("2.0.0"));
    TEST_ASSERT_FALSE(d.updates().install());
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateErrorCode::Blocked, d.failures.back().code);
    TEST_ASSERT_EQUAL_STRING("", d.failures.back().reason.c_str());
    TEST_ASSERT_TRUE(
        d.fakes.log.contains("refusing to install 2.0.0: the install condition doesn't allow it"));

    // A reason is cut to 64 bytes, and one set while allowing is ignored.
    d.updates().setInstallCondition(
        [&](std::string& reason)
        {
            reason = std::string(100, 'x');
            return allowed;
        });
    TEST_ASSERT_FALSE(d.updates().install());
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateManager::kMaxReasonLength, d.failures.back().reason.size());

    // Removing the condition lets it install.
    d.updates().setInstallCondition(nullptr);
    TEST_ASSERT_TRUE(d.updates().install());
}

void test_an_empty_install_condition_allows()
{
    Device d;
    d.updates().setInstallCondition(std::function<bool()>());
    d.connect();
    d.checkWith(manifest("2.0.0"));
    TEST_ASSERT_TRUE(d.updates().install());
}

void test_without_restarting_the_installed_version_isnt_offered_again()
{
    Device d;
    d.updates().setRestartAfterInstall(false);
    d.connect();
    d.installNewVersion();
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    d.advance(5000);
    TEST_ASSERT_EQUAL(0, d.fakes.system.restarts);
    d.checkWith(manifest("2.0.0"));
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
}

void test_the_portal_waits_for_a_download()
{
    Device d;
    d.connect();
    d.checkWith(manifest("2.0.0"));
    TEST_ASSERT_TRUE(d.updates().install());
    d.esp.startPortal();
    d.settle();
    TEST_ASSERT_EQUAL(PortalState::Off, d.esp.portalState());
    d.fakes.updates.fail(UpdateErrorCode::DownloadFailed);
    d.esp.process();
    d.esp.process();
    TEST_ASSERT_EQUAL(PortalState::Active, d.esp.portalState());
}

void test_new_firmware_is_confirmed_once_connected()
{
    Device d;
    d.fakes.storage.putU32(UpdateManager::kNamespace, "outcome", 1);  // Pending
    d.fakes.storage.putString(UpdateManager::kNamespace, "from", "1.0.0");
    d.fakes.storage.putString(UpdateManager::kNamespace, "to", "2.0.0");
    d.esp.setFirmwareVersion("2.0.0");
    d.fakes.system.pending = true;
    d.esp.begin();
    d.esp.process();
    TEST_ASSERT_TRUE(d.updates().pending());
    TEST_ASSERT_EQUAL(0, d.fakes.system.confirms);
    d.fakes.wifi.completeConnect(11);
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.fakes.system.confirms);
    TEST_ASSERT_FALSE(d.updates().pending());
    TEST_ASSERT_EQUAL(UpdateOutcome::Succeeded, d.updates().lastResult().outcome);
    TEST_ASSERT_EQUAL(1, *d.fakes.storage.getU32(UpdateManager::kNamespace, "outcome") - 1);
    TEST_ASSERT_TRUE(d.failures.empty());
}

void test_new_firmware_is_confirmed_after_ten_minutes_without_a_connection()
{
    Device d;
    d.fakes.system.pending = true;
    d.esp.begin();
    d.esp.process();
    d.advance(UpdateManager::kConfirmAfterMs - 1000);
    TEST_ASSERT_EQUAL(0, d.fakes.system.confirms);
    d.advance(1000);
    TEST_ASSERT_EQUAL(1, d.fakes.system.confirms);
}

void test_confirming_manually_waits_for_mark_valid()
{
    Device d;
    d.updates().confirmManually();
    d.fakes.system.pending = true;
    d.connect();
    d.advance(UpdateManager::kConfirmAfterMs + 1000);
    TEST_ASSERT_EQUAL(0, d.fakes.system.confirms);
    TEST_ASSERT_TRUE(d.updates().markValid());
    TEST_ASSERT_EQUAL(1, d.fakes.system.confirms);
    TEST_ASSERT_FALSE(d.updates().markValid());
}

void test_a_rolled_back_update_is_reported()
{
    Device d;
    d.fakes.storage.putU32(UpdateManager::kNamespace, "outcome", 1);  // Pending
    d.fakes.storage.putString(UpdateManager::kNamespace, "from", "1.0.0");
    d.fakes.storage.putString(UpdateManager::kNamespace, "to", "2.0.0");
    d.esp.begin();
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.failures.size());
    TEST_ASSERT_EQUAL(UpdateErrorCode::RolledBack, d.failures[0].code);
    TEST_ASSERT_EQUAL_STRING("2.0.0", d.failures[0].version.c_str());
    TEST_ASSERT_EQUAL(UpdateOutcome::RolledBack, d.updates().lastResult().outcome);
    TEST_ASSERT_EQUAL(4, *d.fakes.storage.getU32(UpdateManager::kNamespace, "outcome"));
}

void test_without_updates_pending_firmware_is_confirmed_at_begin()
{
    // A sketch that doesn't call esp.updates() before begin(), for example one using ArduinoOTA.
    Device d(false);
    d.fakes.system.pending = true;
    d.esp.begin();
    TEST_ASSERT_EQUAL(1, d.fakes.system.confirms);
    TEST_ASSERT_FALSE(d.esp.updates().pending());
}

void test_the_record_survives_a_restart_and_status_shows_it()
{
    Device d;
    d.connect();
    d.installNewVersion();
    Device e;
    e.fakes.storage = d.fakes.storage;
    e.esp.setFirmwareVersion("2.0.0");
    e.connect();
    TEST_ASSERT_EQUAL(UpdateOutcome::Succeeded, e.updates().lastResult().outcome);
    const espmgr::DeviceStatus status = e.esp.status();
    TEST_ASSERT_TRUE(status.update.configured);
    TEST_ASSERT_EQUAL_STRING("stable", status.update.channel.c_str());
    TEST_ASSERT_EQUAL(UpdateOutcome::Succeeded, status.update.last.outcome);
    TEST_ASSERT_EQUAL_STRING("1.0.0", status.update.last.fromVersion.c_str());
    TEST_ASSERT_EQUAL_STRING("2.0.0", status.update.last.toVersion.c_str());
}

void test_error_codes_have_names()
{
    TEST_ASSERT_EQUAL_STRING("server-unreachable",
                             espmgr::toString(UpdateErrorCode::ServerUnreachable));
    TEST_ASSERT_EQUAL_STRING("signature-invalid",
                             espmgr::toString(UpdateErrorCode::SignatureInvalid));
    TEST_ASSERT_EQUAL_STRING("rolled-back", espmgr::toString(UpdateErrorCode::RolledBack));
    TEST_ASSERT_EQUAL_STRING("blocked", espmgr::toString(UpdateErrorCode::Blocked));
    TEST_ASSERT_EQUAL_STRING("downloading", espmgr::toString(UpdateState::Downloading));
    TEST_ASSERT_EQUAL_STRING("rolled-back", espmgr::toString(UpdateOutcome::RolledBack));
    TEST_ASSERT_EQUAL_STRING("automatic", espmgr::toString(UpdateMethod::Automatic));
}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(test_updates_need_a_server_and_a_connection);
    RUN_TEST(test_server_and_channel_are_checked);
    RUN_TEST(test_a_check_fetches_the_manifest_with_headers_and_root_ca);
    RUN_TEST(test_headers_are_limited_and_never_logged);
    RUN_TEST(test_a_newer_version_is_available_and_announced_once);
    RUN_TEST(test_the_same_or_an_older_version_is_no_update);
    RUN_TEST(test_a_failed_check_raises_the_error_and_keeps_what_was_available);
    RUN_TEST(test_a_check_short_of_memory_reports_low_memory_and_logs_the_heap);
    RUN_TEST(test_a_failure_without_measurements_logs_no_memory_line);
    RUN_TEST(test_invalid_manifests_and_versions_are_errors);
    RUN_TEST(test_a_device_below_the_minimum_version_is_too_old);
    RUN_TEST(test_the_manifest_signature_is_checked_before_downloading);
    RUN_TEST(test_a_manifest_without_a_manifest_signature_is_unsigned);
    RUN_TEST(test_changing_a_signed_field_breaks_the_signature);
    RUN_TEST(test_a_manifest_is_signed_for_one_channel);
    RUN_TEST(test_a_downgrade_needs_allow_downgrade);
    RUN_TEST(test_a_downgrade_is_offered_only_from_the_versions_it_names);
    RUN_TEST(test_a_downgrade_still_respects_the_minimum_version);
    RUN_TEST(test_a_newer_version_with_a_downgrade_list_is_an_ordinary_update);
    RUN_TEST(test_an_invalid_downgrade_list_is_a_version_error);
    RUN_TEST(test_an_installed_downgrade_is_recorded);
    RUN_TEST(test_an_install_downloads_verifies_activates_and_restarts);
    RUN_TEST(test_install_without_a_public_key_is_refused_unless_allowed);
    RUN_TEST(test_check_says_why_it_didnt_start);
    RUN_TEST(test_install_says_why_it_didnt_start);
    RUN_TEST(test_install_checks_space_memory_and_partitions_first);
    RUN_TEST(test_a_wrong_size_or_hash_is_rejected);
    RUN_TEST(test_a_bad_signature_encoding_or_activation_failure_is_an_error);
    RUN_TEST(test_a_failed_or_interrupted_download_keeps_the_firmware);
    RUN_TEST(test_automatic_checks_follow_the_connection_and_interval);
    RUN_TEST(test_automatic_checks_are_off_by_default_and_wait_for_the_portal);
    RUN_TEST(test_a_check_needs_free_heap_and_a_large_enough_block);
    RUN_TEST(test_the_sketch_sets_the_memory_an_update_needs);
    RUN_TEST(test_an_install_short_of_a_large_block_is_refused);
    RUN_TEST(test_an_automatic_check_short_of_memory_waits_a_minute_without_failing);
    RUN_TEST(test_the_check_interval_has_a_minimum);
    RUN_TEST(test_the_install_policy_installs_when_the_condition_allows);
    RUN_TEST(test_the_install_condition_refuses_an_install_by_hand);
    RUN_TEST(test_an_install_condition_without_a_reason_and_a_long_reason);
    RUN_TEST(test_an_empty_install_condition_allows);
    RUN_TEST(test_without_restarting_the_installed_version_isnt_offered_again);
    RUN_TEST(test_the_portal_waits_for_a_download);
    RUN_TEST(test_new_firmware_is_confirmed_once_connected);
    RUN_TEST(test_new_firmware_is_confirmed_after_ten_minutes_without_a_connection);
    RUN_TEST(test_confirming_manually_waits_for_mark_valid);
    RUN_TEST(test_a_rolled_back_update_is_reported);
    RUN_TEST(test_without_updates_pending_firmware_is_confirmed_at_begin);
    RUN_TEST(test_the_record_survives_a_restart_and_status_shows_it);
    RUN_TEST(test_error_codes_have_names);
    return UNITY_END();
}
