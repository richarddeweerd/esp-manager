// Installing firmware the Owner uploads in the Management Interface (F17.12, ADR 0010): the
// checks before any image byte arrives, the one-time token, the Receiving state, the events and
// the history record. The receiver itself is the platform's (FakeUpdateDriver here).

#include <DigestClient.h>
#include <EspManager.h>
#include <FakePlatform.h>
#include <unity.h>

#include <string>
#include <vector>

using espmgr::DigestClient;
using espmgr::FakeHttpServer;
using espmgr::FakePlatform;
using espmgr::FakeUpdateDriver;
using espmgr::HttpMethod;
using espmgr::HttpRequest;
using espmgr::Ipv4Address;
using espmgr::LogLevel;
using espmgr::Manifest;
using espmgr::UpdateDriver;
using espmgr::UpdateError;
using espmgr::UpdateErrorCode;
using espmgr::UpdateInfo;
using espmgr::UpdateManager;
using espmgr::UpdateMethod;
using espmgr::UpdateOutcome;
using espmgr::UpdateProgress;
using espmgr::UpdateState;

namespace
{

const char* const kOwnerPassword = "owner password";
const HttpRequest::Fields kFromPage = {{"X-Requested-With", "EspManager"}};
const char* const kHashHex = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";

bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

UpdateDriver::Sha256 theHash()
{
    UpdateDriver::Sha256 hash{};
    for (size_t i = 0; i < hash.size(); ++i)
    {
        hash[i] = static_cast<uint8_t>(i);
    }
    return hash;
}

// The Manifest fields the page sends, signed for `channel` the way the fake driver accepts.
struct Upload
{
    std::string version = "2.0.0";
    size_t size = 1000;
    std::string sha256 = kHashHex;
    std::string notes = "Better";
    std::string minimumVersion;
    std::string downgradeFrom;
    std::string channel = "stable";
    bool signedUpload = true;

    HttpRequest::Fields fields() const
    {
        Manifest manifest;
        manifest.version = version;
        manifest.size = size;
        manifest.sha256 = sha256;
        manifest.notes = notes;
        manifest.minimumVersion = minimumVersion;
        manifest.downgradeFrom = downgradeFrom;
        HttpRequest::Fields form = {{"version", version},
                                    {"size", std::to_string(size)},
                                    {"sha256", sha256},
                                    {"notes", notes}};
        if (signedUpload)
        {
            form.emplace_back("manifestSignature", FakeUpdateDriver::signFor(manifest, channel));
        }
        if (!minimumVersion.empty())
        {
            form.emplace_back("minimumVersion", minimumVersion);
        }
        if (!downgradeFrom.empty())
        {
            form.emplace_back("downgradeFrom", downgradeFrom);
        }
        return form;
    }
};

// An EspManager on fakes with the Management Interface on, running 1.0.0 with upload allowed and
// a Public Key, but no Update Server. `begin()` is left to the test.
struct Device
{
    FakePlatform fakes;
    EspManager esp{fakes.platform};
    DigestClient client;
    uint32_t nextRandom = 0;
    // The random words the next upload's token is made of.
    std::vector<uint32_t> tokenWords = {0x0123, 0x4567, 0x89ab, 0xcdef,
                                        0xfedc, 0xba98, 0x7654, 0x3210};

    std::vector<std::string> started;
    std::vector<int> percents;
    std::vector<std::string> completed;
    std::vector<UpdateError> failures;
    int available = 0;

    explicit Device(bool upload = true)
    {
        fakes.wifi.scanStartSucceeds = false;
        client.realm = "esp-abcdef";
        client.password = kOwnerPassword;
        esp.setLogLevel(LogLevel::Verbose);
        esp.management().enable();
        esp.setFirmwareVersion("1.0.0");
        esp.updates().setPublicKey("KEY");
        if (upload)
        {
            esp.updates().allowUpload();
        }
        esp.onUpdateAvailable([this](const UpdateInfo&) { ++available; })
            .onUpdateStarted([this](const UpdateInfo& i) { started.push_back(i.version); })
            .onUpdateProgress([this](const UpdateProgress& p) { percents.push_back(p.percent); })
            .onUpdateCompleted([this](const UpdateInfo& i) { completed.push_back(i.version); })
            .onUpdateFailed([this](const UpdateError& e) { failures.push_back(e); });
    }

    void begin()
    {
        TEST_ASSERT_TRUE(esp.management().setPassword(kOwnerPassword));
        TEST_ASSERT_TRUE(esp.networks().save("Home", "correct horse"));
        esp.begin();
        esp.process();
        fakes.wifi.completeConnect();
        esp.process();
        TEST_ASSERT_TRUE(esp.management().active());
    }

    FakeHttpServer::Response send(HttpMethod method, const std::string& path,
                                  HttpRequest::Fields form, HttpRequest::Fields headers)
    {
        fakes.http.localIp = fakes.wifi.ip;
        for (int word = 0; word < 4; ++word)
        {
            fakes.clock.randomValues.push_back(++nextRandom);
        }
        const FakeHttpServer::Response challenge = fakes.http.request(method, path, form, headers);
        if (challenge.status != 401)
        {
            return challenge;
        }
        for (const uint32_t word : tokenWords)
        {
            fakes.clock.randomValues.push_back(word);
        }
        const std::string nonce = DigestClient::nonceFrom(challenge.header("WWW-Authenticate"));
        headers.push_back({"Authorization",
                           client.header(nonce, method == HttpMethod::Get ? "GET" : "POST", path)});
        FakeHttpServer::Response response =
            fakes.http.request(method, path, std::move(form), std::move(headers));
        fakes.clock.randomValues.clear();
        esp.process();
        return response;
    }

    FakeHttpServer::Response get(const std::string& path)
    {
        return send(HttpMethod::Get, path, {}, {});
    }

    FakeHttpServer::Response upload(const Upload& upload = Upload(),
                                    HttpRequest::Fields headers = kFromPage)
    {
        return send(HttpMethod::Post, "/api/updates/upload", upload.fields(), std::move(headers));
    }

    // Uploads 2.0.0 and checks that the device waits for the image.
    void startUpload()
    {
        const FakeHttpServer::Response response = upload();
        TEST_ASSERT_EQUAL_INT(200, response.status);
        TEST_ASSERT_EQUAL(UpdateState::Receiving, esp.updates().state());
    }

    // The image arrives completely, with `hash`.
    void deliver(const UpdateDriver::Sha256& hash = theHash(), size_t bytes = 1000)
    {
        fakes.updates.finishDownload(bytes, hash);
        esp.process();
        esp.process();
    }

    // Asserts an upload refused before any byte, with `status` and the error `code`.
    void assertRefused(const FakeHttpServer::Response& response, int status, const char* code)
    {
        TEST_ASSERT_EQUAL_INT(status, response.status);
        TEST_ASSERT_TRUE_MESSAGE(has(response.body, std::string(R"({"error":")") + code + "\""),
                                 response.body.c_str());
        TEST_ASSERT_EQUAL(0, fakes.updates.receives);
        TEST_ASSERT_TRUE(started.empty());
        TEST_ASSERT_NOT_EQUAL(UpdateState::Receiving, esp.updates().state());
    }
};

}  // namespace

void setUp()
{
}

void tearDown()
{
}

// --- Turning it on ---

void test_upload_is_off_by_default()
{
    Device d(false);
    d.begin();
    TEST_ASSERT_FALSE(d.esp.updates().uploadAllowed());
    TEST_ASSERT_EQUAL_INT(404, d.upload().status);
    TEST_ASSERT_TRUE(has(d.get("/api/updates").body, R"("upload":false)"));
}

void test_upload_works_without_an_update_server()
{
    Device d;
    d.begin();
    TEST_ASSERT_TRUE(d.esp.updates().uploadAllowed());
    TEST_ASSERT_FALSE(d.esp.updates().configured());
    // The page offers the Updates tab when either is set.
    TEST_ASSERT_TRUE(
        has(d.get("/api/status").body, R"("update":{"configured":false,"upload":true)"));
    TEST_ASSERT_TRUE(has(d.get("/api/updates").body, R"("upload":true)"));
    d.startUpload();
}

void test_the_upload_route_is_behind_the_password_and_the_page_header()
{
    Device d;
    d.begin();
    d.fakes.http.localIp = d.fakes.wifi.ip;
    TEST_ASSERT_EQUAL_INT(
        401,
        d.fakes.http.request(HttpMethod::Post, "/api/updates/upload", Upload().fields(), kFromPage)
            .status);
    TEST_ASSERT_EQUAL_INT(403, d.upload(Upload(), {}).status);
    TEST_ASSERT_EQUAL(0, d.fakes.updates.receives);
}

void test_the_upload_port_is_checked()
{
    Device d;
    UpdateManager& updates = d.esp.updates();
    TEST_ASSERT_EQUAL_UINT16(8080, updates.uploadPort());
    for (const uint16_t refused : {0, 80, 443, 1023})
    {
        d.fakes.log.lines.clear();
        TEST_ASSERT_FALSE(updates.setUploadPort(refused));
        TEST_ASSERT_TRUE(d.fakes.log.contains("refusing upload port"));
    }
    TEST_ASSERT_EQUAL_UINT16(8080, updates.uploadPort());
    TEST_ASSERT_TRUE(updates.setUploadPort(1024));
    TEST_ASSERT_TRUE(updates.setUploadPort(65535));
    TEST_ASSERT_TRUE(updates.setUploadPort(8888));
    d.begin();
    const FakeHttpServer::Response response = d.upload();
    TEST_ASSERT_TRUE(has(response.body, R"({"port":8888,)"));
    TEST_ASSERT_EQUAL_UINT16(8888, d.fakes.updates.receivePort);
}

// --- The token ---

void test_an_accepted_upload_answers_the_port_and_a_one_time_token()
{
    Device d;
    d.begin();
    const FakeHttpServer::Response response = d.upload();
    TEST_ASSERT_EQUAL_INT(200, response.status);
    TEST_ASSERT_EQUAL_STRING(R"({"port":8080,"token":"0123456789abcdeffedcba9876543210"})",
                             response.body.c_str());
    TEST_ASSERT_EQUAL(1, d.fakes.updates.receives);
    TEST_ASSERT_EQUAL_STRING("0123456789abcdeffedcba9876543210",
                             d.fakes.updates.receiveToken.c_str());
    TEST_ASSERT_EQUAL(1000, d.fakes.updates.downloadSize);
    // Only the browser that asked may send the image.
    TEST_ASSERT_TRUE(d.fakes.updates.receiveClient == Ipv4Address(192, 168, 1, 50));
}

void test_each_upload_gets_a_new_token()
{
    Device d;
    d.begin();
    d.startUpload();
    const std::string first = d.fakes.updates.receiveToken;
    d.fakes.updates.fail(UpdateErrorCode::DownloadFailed);
    d.esp.process();
    d.tokenWords = {1, 2, 3, 4, 5, 6, 7, 8};
    d.startUpload();
    TEST_ASSERT_EQUAL_STRING("00010002000300040005000600070008",
                             d.fakes.updates.receiveToken.c_str());
    TEST_ASSERT_NOT_EQUAL(0, first.compare(d.fakes.updates.receiveToken));
}

void test_the_token_never_reaches_the_log()
{
    Device d;
    d.begin();
    d.startUpload();
    const std::string token = d.fakes.updates.receiveToken;
    TEST_ASSERT_EQUAL(32, token.size());
    d.deliver();
    TEST_ASSERT_FALSE(d.fakes.log.lines.empty());
    for (const auto& line : d.fakes.log.lines)
    {
        TEST_ASSERT_TRUE_MESSAGE(line.text.find(token) == std::string::npos, line.text.c_str());
    }
    TEST_ASSERT_FALSE(has(d.get("/api/updates").body, token));
    TEST_ASSERT_FALSE(has(d.get("/api/status").body, token));
}

void test_an_unused_token_expires_after_60_seconds()
{
    Device d;
    d.begin();
    d.startUpload();
    d.fakes.clock.advance(59999);
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateState::Receiving, d.esp.updates().state());
    TEST_ASSERT_EQUAL(0, d.fakes.updates.aborts);
    d.fakes.clock.advance(1);
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.aborts);
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.esp.updates().state());
    TEST_ASSERT_EQUAL(1, d.failures.size());
    TEST_ASSERT_EQUAL(UpdateErrorCode::DownloadFailed, d.failures[0].code);
    TEST_ASSERT_EQUAL_STRING("2.0.0", d.failures[0].version.c_str());
    TEST_ASSERT_TRUE(d.fakes.log.contains("upload didn't start"));
}

void test_an_image_that_started_in_time_may_take_longer()
{
    Device d;
    d.begin();
    d.startUpload();
    d.fakes.clock.advance(30000);
    d.fakes.updates.progress(100);
    d.esp.process();
    d.fakes.clock.advance(60000);
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateState::Receiving, d.esp.updates().state());
    TEST_ASSERT_EQUAL(0, d.fakes.updates.aborts);
    d.deliver();
    TEST_ASSERT_EQUAL(1, d.completed.size());
}

// --- The checks before any image byte ---

void test_missing_or_malformed_fields_are_refused()
{
    Device d;
    d.begin();
    Upload noHash;
    noHash.sha256 = "";
    d.assertRefused(d.upload(noHash), 400, "manifest-invalid");
    Upload shortHash;
    shortHash.sha256 = "abcd";
    d.assertRefused(d.upload(shortHash), 400, "manifest-invalid");
    Upload noSize;
    noSize.size = 0;
    d.assertRefused(d.upload(noSize), 400, "manifest-invalid");
    Upload longNotes;
    longNotes.notes = std::string(Manifest::kMaxNotes + 1, 'n');
    d.assertRefused(d.upload(longNotes), 400, "manifest-invalid");
    for (const auto& [field, value] : std::vector<std::pair<std::string, std::string>>{
             {"size", "12x"}, {"size", "-5"}, {"size", ""}})
    {
        HttpRequest::Fields form = Upload().fields();
        for (auto& entry : form)
        {
            if (entry.first == field)
            {
                entry.second = value;
            }
        }
        d.assertRefused(d.send(HttpMethod::Post, "/api/updates/upload", form, kFromPage), 400,
                        "manifest-invalid");
    }
    TEST_ASSERT_EQUAL(UpdateErrorCode::ManifestInvalid, d.failures.back().code);
}

void test_an_unsigned_upload_is_refused()
{
    Device d;
    d.begin();
    Upload upload;
    upload.signedUpload = false;
    d.assertRefused(d.upload(upload), 409, "unsigned");
    TEST_ASSERT_EQUAL(UpdateErrorCode::Unsigned, d.failures.back().code);
}

void test_an_upload_signed_for_another_channel_is_refused()
{
    Device d;
    d.begin();
    Upload upload;
    upload.channel = "beta";
    d.assertRefused(d.upload(upload), 409, "signature-invalid");
    TEST_ASSERT_EQUAL(UpdateErrorCode::SignatureInvalid, d.failures.back().code);
    TEST_ASSERT_TRUE(d.fakes.log.contains("doesn't match the Public Key for channel stable"));
}

void test_a_tampered_field_breaks_the_signature()
{
    Device d;
    d.begin();
    HttpRequest::Fields form = Upload().fields();
    for (auto& entry : form)
    {
        if (entry.first == "notes")
        {
            entry.second = "Worse";
        }
    }
    d.assertRefused(d.send(HttpMethod::Post, "/api/updates/upload", form, kFromPage), 409,
                    "signature-invalid");
}

void test_without_a_public_key_uploads_are_refused_unless_unsigned_is_allowed()
{
    {
        Device d;
        d.esp.updates().setPublicKey(nullptr);
        d.begin();
        d.assertRefused(d.upload(), 409, "unsigned");
        TEST_ASSERT_TRUE(d.fakes.log.contains("no Public Key set"));
    }
    {
        Device d;
        d.esp.updates().setPublicKey(nullptr);
        d.esp.updates().allowUnsigned();
        d.begin();
        Upload upload;
        upload.signedUpload = false;
        TEST_ASSERT_EQUAL_INT(200, d.upload(upload).status);
        TEST_ASSERT_EQUAL(0, d.fakes.updates.verifications);
    }
}

void test_the_same_or_an_older_version_is_refused()
{
    Device d;
    d.begin();
    Upload same;
    same.version = "1.0.0";
    d.assertRefused(d.upload(same), 409, "not-newer");
    Upload older;
    older.version = "0.9.0";
    d.assertRefused(d.upload(older), 409, "not-newer");
    // Named in downgradeFrom, but the Developer didn't allow downgrades.
    older.downgradeFrom = "1.0.0";
    d.assertRefused(d.upload(older), 409, "not-newer");
    TEST_ASSERT_TRUE(d.fakes.log.contains("isn't newer than"));
}

void test_a_downgrade_follows_the_signed_rules()
{
    Device d;
    d.esp.updates().allowDowngrade();
    d.begin();
    Upload other;
    other.version = "0.9.0";
    other.downgradeFrom = "1.1.0";
    d.assertRefused(d.upload(other), 409, "not-newer");
    Upload reinstall;
    reinstall.version = "1.0.0";
    reinstall.downgradeFrom = "1.0.0";
    d.assertRefused(d.upload(reinstall), 409, "not-newer");

    Upload downgrade;
    downgrade.version = "0.9.0";
    downgrade.downgradeFrom = "0.9.5,1.0.0";
    TEST_ASSERT_EQUAL_INT(200, d.upload(downgrade).status);
    TEST_ASSERT_TRUE(d.esp.updates().available().downgrade);
    d.deliver();
    TEST_ASSERT_TRUE(d.esp.updates().lastResult().downgrade);
}

void test_bad_versions_are_refused()
{
    Device d;
    d.begin();
    Upload bad;
    bad.version = "two";
    d.assertRefused(d.upload(bad), 400, "version-invalid");
    Upload badMinimum;
    badMinimum.minimumVersion = "1.x";
    d.assertRefused(d.upload(badMinimum), 400, "version-invalid");
    Upload badList;
    badList.downgradeFrom = "1.0.0, 0.9.0";
    d.assertRefused(d.upload(badList), 400, "version-invalid");
    TEST_ASSERT_EQUAL(UpdateErrorCode::VersionInvalid, d.failures.back().code);
}

void test_an_installed_version_that_isnt_semver_is_refused()
{
    Device d;
    d.esp.setFirmwareVersion("dev build");
    d.begin();
    d.assertRefused(d.upload(), 400, "version-invalid");
}

void test_a_too_old_device_is_refused()
{
    Device d;
    d.begin();
    Upload upload;
    upload.minimumVersion = "1.5.0";
    d.assertRefused(d.upload(upload), 409, "too-old");
    TEST_ASSERT_EQUAL(UpdateErrorCode::TooOld, d.failures.back().code);
    TEST_ASSERT_EQUAL_STRING("2.0.0", d.failures.back().version.c_str());
}

void test_space_memory_and_slots_are_checked()
{
    Device d;
    d.begin();
    d.fakes.updates.slot = 999;
    d.assertRefused(d.upload(), 409, "no-space");
    d.fakes.updates.slot = 0;
    d.assertRefused(d.upload(), 409, "no-ota-partition");
    d.fakes.updates.slot = 1310720;
    d.fakes.system.heap = UpdateManager::kMinFreeHeapUpload - 1;
    d.assertRefused(d.upload(), 409, "low-memory");
    TEST_ASSERT_EQUAL(UpdateErrorCode::LowMemory, d.failures.back().code);
}

void test_the_install_condition_applies_to_uploads()
{
    Device d;
    bool allowed = false;
    d.esp.updates().setInstallCondition(
        [&allowed](std::string& reason)
        {
            reason = "heating is on";
            return allowed;
        });
    d.begin();
    const FakeHttpServer::Response refused = d.upload();
    d.assertRefused(refused, 409, "blocked");
    TEST_ASSERT_TRUE(has(refused.body, R"("reason":"heating is on")"));
    TEST_ASSERT_EQUAL(UpdateErrorCode::Blocked, d.failures.back().code);
    TEST_ASSERT_EQUAL_STRING("heating is on", d.failures.back().reason.c_str());
    TEST_ASSERT_TRUE(d.fakes.log.contains("refusing the upload of 2.0.0: heating is on"));
    allowed = true;
    d.startUpload();
}

void test_a_refused_upload_writes_no_history()
{
    Device d;
    d.begin();
    d.fakes.updates.slot = 10;
    d.upload();
    TEST_ASSERT_EQUAL(UpdateOutcome::None, d.esp.updates().lastResult().outcome);
    TEST_ASSERT_FALSE(d.fakes.storage.getU32(UpdateManager::kNamespace, "outcome").has_value());
}

void test_an_upload_waits_while_another_update_runs()
{
    Device d;
    TEST_ASSERT_TRUE(d.esp.updates().setServer("https://updates.example.com/lamp/"));
    d.begin();
    TEST_ASSERT_TRUE(d.esp.updates().check());
    // The Manifest check is running.
    d.assertRefused(d.upload(), 409, "busy");
    d.fakes.updates.fail(UpdateErrorCode::ServerUnreachable);
    d.esp.process();
    d.startUpload();
    // An upload is running.
    const FakeHttpServer::Response second = d.upload();
    TEST_ASSERT_EQUAL_INT(409, second.status);
    TEST_ASSERT_TRUE(has(second.body, R"({"error":"busy"})"));
    TEST_ASSERT_EQUAL(1, d.fakes.updates.receives);
    TEST_ASSERT_FALSE(d.esp.updates().check());
}

void test_a_port_that_cant_be_opened_is_refused_as_busy()
{
    Device d;
    d.begin();
    d.fakes.updates.receiveSucceeds = false;
    d.assertRefused(d.upload(), 409, "busy");
}

// --- Receiving and installing ---

void test_an_upload_installs_like_a_download()
{
    Device d;
    d.begin();
    d.startUpload();
    TEST_ASSERT_EQUAL(1, d.started.size());
    TEST_ASSERT_EQUAL_STRING("2.0.0", d.started[0].c_str());
    TEST_ASSERT_EQUAL(0, d.available);
    TEST_ASSERT_TRUE(d.esp.updates().busy());
    TEST_ASSERT_EQUAL_STRING("Better", d.esp.updates().available().notes.c_str());

    d.fakes.updates.progress(500);
    d.fakes.clock.advance(300);
    d.esp.process();
    TEST_ASSERT_EQUAL(50, d.esp.updates().progress());
    TEST_ASSERT_TRUE(has(d.get("/api/updates").body, R"("state":"receiving","progress":50)"));

    d.deliver();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.activations);
    TEST_ASSERT_EQUAL(1, d.completed.size());
    TEST_ASSERT_EQUAL(100, d.percents.back());
    TEST_ASSERT_EQUAL(UpdateState::Restarting, d.esp.updates().state());
    const auto& record = d.esp.updates().lastResult();
    TEST_ASSERT_EQUAL(UpdateOutcome::Pending, record.outcome);
    TEST_ASSERT_EQUAL(UpdateMethod::Upload, record.method);
    TEST_ASSERT_EQUAL_STRING("1.0.0", record.fromVersion.c_str());
    TEST_ASSERT_EQUAL_STRING("2.0.0", record.toVersion.c_str());
    TEST_ASSERT_EQUAL(2, *d.fakes.storage.getU32(UpdateManager::kNamespace, "method"));
    TEST_ASSERT_TRUE(has(d.get("/api/updates").body, R"("method":"upload")"));

    // 2 s, then EspManager's usual restart delay.
    d.fakes.clock.advance(UpdateManager::kRestartDelayMs);
    d.esp.process();
    d.fakes.clock.advance(600);
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.fakes.system.restarts);
}

void test_the_upload_method_survives_a_restart()
{
    Device d;
    d.fakes.storage.putU32(UpdateManager::kNamespace, "outcome", 2);  // Succeeded
    d.fakes.storage.putString(UpdateManager::kNamespace, "from", "0.9.0");
    d.fakes.storage.putString(UpdateManager::kNamespace, "to", "1.0.0");
    d.fakes.storage.putU32(UpdateManager::kNamespace, "method", 2);
    d.begin();
    TEST_ASSERT_EQUAL(UpdateMethod::Upload, d.esp.updates().lastResult().method);
    TEST_ASSERT_EQUAL_STRING("upload", espmgr::toString(UpdateMethod::Upload));
    TEST_ASSERT_EQUAL_STRING("receiving", espmgr::toString(UpdateState::Receiving));
}

void test_an_image_with_the_wrong_hash_is_not_installed()
{
    Device d;
    d.begin();
    d.startUpload();
    UpdateDriver::Sha256 wrong = theHash();
    wrong[0] ^= 1;
    d.deliver(wrong);
    TEST_ASSERT_EQUAL(0, d.fakes.updates.activations);
    TEST_ASSERT_EQUAL(UpdateErrorCode::HashMismatch, d.failures.back().code);
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.esp.updates().state());
    TEST_ASSERT_TRUE(d.esp.updates().available().version.empty());
    const auto& record = d.esp.updates().lastResult();
    TEST_ASSERT_EQUAL(UpdateOutcome::Failed, record.outcome);
    TEST_ASSERT_EQUAL(UpdateMethod::Upload, record.method);
    TEST_ASSERT_EQUAL(UpdateErrorCode::HashMismatch, record.error);
}

void test_an_image_with_the_wrong_size_is_not_installed()
{
    Device d;
    d.begin();
    d.startUpload();
    d.deliver(theHash(), 999);
    TEST_ASSERT_EQUAL(0, d.fakes.updates.activations);
    TEST_ASSERT_EQUAL(UpdateErrorCode::SizeMismatch, d.failures.back().code);
}

void test_a_broken_transfer_leaves_the_firmware_alone()
{
    Device d;
    d.begin();
    d.startUpload();
    d.fakes.updates.progress(300);
    d.esp.process();
    d.fakes.updates.fail(UpdateErrorCode::DownloadFailed);
    d.esp.process();
    TEST_ASSERT_EQUAL(0, d.fakes.updates.activations);
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.esp.updates().state());
    TEST_ASSERT_EQUAL(0, d.esp.updates().progress());
    TEST_ASSERT_EQUAL(UpdateErrorCode::DownloadFailed, d.failures.back().code);
    TEST_ASSERT_EQUAL(UpdateOutcome::Failed, d.esp.updates().lastResult().outcome);
    // The Owner may try again.
    d.startUpload();
}

void test_losing_the_connection_stops_the_upload()
{
    Device d;
    d.begin();
    d.startUpload();
    d.fakes.wifi.loseConnection();
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.aborts);
    TEST_ASSERT_EQUAL(UpdateErrorCode::DownloadFailed, d.failures.back().code);
    TEST_ASSERT_NOT_EQUAL(UpdateState::Receiving, d.esp.updates().state());
}

void test_a_failed_upload_keeps_the_update_the_server_offered()
{
    Device d;
    TEST_ASSERT_TRUE(d.esp.updates().setServer("https://updates.example.com/lamp/"));
    d.begin();
    TEST_ASSERT_TRUE(d.esp.updates().check());
    Manifest offered;
    offered.version = "1.5.0";
    offered.size = 1000;
    offered.sha256 = kHashHex;
    d.fakes.updates.finishFetch(
        std::string(R"({"version":"1.5.0","url":"fw.bin","size":1000,"sha256":")") + kHashHex +
        R"(","manifestSignature":")" + FakeUpdateDriver::signFor(offered, "stable") + "\"}");
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateState::Available, d.esp.updates().state());

    d.startUpload();
    TEST_ASSERT_EQUAL_STRING("2.0.0", d.esp.updates().available().version.c_str());
    d.fakes.updates.fail(UpdateErrorCode::DownloadFailed);
    d.esp.process();
    TEST_ASSERT_EQUAL_STRING("2.0.0", d.failures.back().version.c_str());
    TEST_ASSERT_EQUAL(UpdateState::Available, d.esp.updates().state());
    TEST_ASSERT_EQUAL_STRING("1.5.0", d.esp.updates().available().version.c_str());
    // And it still installs from the server.
    TEST_ASSERT_TRUE(d.esp.updates().install());
    TEST_ASSERT_EQUAL(1, d.fakes.updates.downloads);
    TEST_ASSERT_EQUAL_STRING("https://updates.example.com/lamp/fw.bin",
                             d.fakes.updates.requests.back().url.c_str());
}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(test_upload_is_off_by_default);
    RUN_TEST(test_upload_works_without_an_update_server);
    RUN_TEST(test_the_upload_route_is_behind_the_password_and_the_page_header);
    RUN_TEST(test_the_upload_port_is_checked);
    RUN_TEST(test_an_accepted_upload_answers_the_port_and_a_one_time_token);
    RUN_TEST(test_each_upload_gets_a_new_token);
    RUN_TEST(test_the_token_never_reaches_the_log);
    RUN_TEST(test_an_unused_token_expires_after_60_seconds);
    RUN_TEST(test_an_image_that_started_in_time_may_take_longer);
    RUN_TEST(test_missing_or_malformed_fields_are_refused);
    RUN_TEST(test_an_unsigned_upload_is_refused);
    RUN_TEST(test_an_upload_signed_for_another_channel_is_refused);
    RUN_TEST(test_a_tampered_field_breaks_the_signature);
    RUN_TEST(test_without_a_public_key_uploads_are_refused_unless_unsigned_is_allowed);
    RUN_TEST(test_the_same_or_an_older_version_is_refused);
    RUN_TEST(test_a_downgrade_follows_the_signed_rules);
    RUN_TEST(test_bad_versions_are_refused);
    RUN_TEST(test_an_installed_version_that_isnt_semver_is_refused);
    RUN_TEST(test_a_too_old_device_is_refused);
    RUN_TEST(test_space_memory_and_slots_are_checked);
    RUN_TEST(test_the_install_condition_applies_to_uploads);
    RUN_TEST(test_a_refused_upload_writes_no_history);
    RUN_TEST(test_an_upload_waits_while_another_update_runs);
    RUN_TEST(test_a_port_that_cant_be_opened_is_refused_as_busy);
    RUN_TEST(test_an_upload_installs_like_a_download);
    RUN_TEST(test_the_upload_method_survives_a_restart);
    RUN_TEST(test_an_image_with_the_wrong_hash_is_not_installed);
    RUN_TEST(test_an_image_with_the_wrong_size_is_not_installed);
    RUN_TEST(test_a_broken_transfer_leaves_the_firmware_alone);
    RUN_TEST(test_losing_the_connection_stops_the_upload);
    RUN_TEST(test_a_failed_upload_keeps_the_update_the_server_offered);
    return UNITY_END();
}
