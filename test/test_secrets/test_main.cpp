// Passwords never leave the device and never reach the log (US08.2.1, US08.2.3): every answer
// of the Provisioning Portal and the Management Interface, and every log line, is searched for
// each password the device knows, password-type Settings included. The one-time token of a
// firmware upload (ADR 0010) is treated the same way: only the answer that hands it out has it.

#include <DigestClient.h>
#include <EspManager.h>
#include <FakePlatform.h>
#include <unity.h>
#include <web/Pages.h>

#include <string>
#include <vector>

using espmgr::DigestClient;
using espmgr::FakeHttpServer;
using espmgr::FakePlatform;
using espmgr::HttpMethod;
using espmgr::HttpRequest;
using espmgr::LogLevel;
using espmgr::PortalState;

namespace
{

const char* const kWifiPassword = "wifi secret 123";
const char* const kManagementPassword = "management secret";
const char* const kPortalPassword = "portal secret";
const char* const kSettingPassword = "setting secret";
const char* const kNewSettingPassword = "new setting secret";
const char* const kHiddenSettingPassword = "hidden setting secret";

const char* const kSecrets[] = {kWifiPassword,    kManagementPassword, kPortalPassword,
                                kSettingPassword, kNewSettingPassword, kHiddenSettingPassword};

// An EspManager with every password set, provisioned through the portal at full logging.
struct Device
{
    FakePlatform fakes;
    EspManager esp{fakes.platform};
    std::vector<std::string> answers;
    // What a Developer's log handler received, when the device has one (US10.1.2).
    std::vector<std::string> handled;
    uint32_t logins = 0;
    // Random numbers left for the request itself after the login's nonce, such as an upload
    // token's.
    std::vector<uint32_t> extraRandom;

    explicit Device(bool withLogHandler = false, bool upload = false)
    {
        fakes.wifi.scanStartSucceeds = false;
        if (withLogHandler)
        {
            esp.setLogHandler(
                [this](const espmgr::LogEntry& entry)
                {
                    handled.push_back(std::string(entry.tag) + "|" + entry.message + "|" +
                                      entry.line);
                });
        }
        esp.setLogLevel(LogLevel::Verbose);
        esp.management().enable();
        if (upload)
        {
            esp.setFirmwareVersion("1.0.0");
            esp.updates().allowUpload().allowUnsigned();
        }
        TEST_ASSERT_TRUE(esp.portal().setPassword(kPortalPassword));
        esp.settings().addPassword("mqtt_pass", "MQTT password").editableInManagement();
        esp.settings().addPassword("hidden_pass", "Password the Owner only sets in the portal");
        esp.settings().addText("mqtt_host", "MQTT server").editableInManagement();
        esp.begin();
        esp.process();
        TEST_ASSERT_EQUAL(PortalState::Active, esp.portalState());
    }

    // Sends a request on the access point's address and keeps the answer.
    FakeHttpServer::Response portal(HttpMethod method, const std::string& path,
                                    HttpRequest::Fields args = {})
    {
        fakes.http.localIp = fakes.wifi.apIp;
        // As the page does: every POST carries the header (WebRoutes refuses one without).
        HttpRequest::Fields headers;
        if (method == HttpMethod::Post)
        {
            headers.emplace_back("X-Requested-With", "EspManager");
        }
        return keep(fakes.http.request(method, path, std::move(args), std::move(headers)));
    }

    // Logs in on the station's address, as the Owner's browser would, and keeps both answers.
    FakeHttpServer::Response management(const std::string& path)
    {
        return management(HttpMethod::Get, path, {});
    }

    FakeHttpServer::Response management(HttpMethod method, const std::string& path,
                                        HttpRequest::Fields args)
    {
        fakes.http.localIp = fakes.wifi.ip;
        // A new nonce for each login; the fake clock's random numbers are 0 unless queued.
        ++logins;
        fakes.clock.randomValues = {logins, logins, logins, logins};
        fakes.clock.randomValues.insert(fakes.clock.randomValues.end(), extraRandom.begin(),
                                        extraRandom.end());
        const FakeHttpServer::Response challenge = keep(fakes.http.request(method, path, args));
        DigestClient client;
        client.realm = esp.management().realm();
        client.password = kManagementPassword;
        const std::string nonce = DigestClient::nonceFrom(challenge.header("WWW-Authenticate"));
        const char* const methodName = method == HttpMethod::Get ? "GET" : "POST";
        return keep(fakes.http.request(method, path, std::move(args),
                                       {{"Authorization", client.header(nonce, methodName, path)},
                                        {"X-Requested-With", "EspManager"}}));
    }

    FakeHttpServer::Response keep(FakeHttpServer::Response response)
    {
        std::string all = response.body + response.location;
        for (const auto& [name, value] : response.headers)
        {
            all += name + ": " + value + "\n";
        }
        answers.push_back(all);
        return response;
    }

    void submit(const std::string& wifiPassword, bool saveAnyway = false)
    {
        HttpRequest::Fields form = {{"ssid", "Home"},
                                    {"password", wifiPassword},
                                    {"managementPassword", kManagementPassword},
                                    {"setting.mqtt_pass", kSettingPassword},
                                    {"setting.hidden_pass", kHiddenSettingPassword}};
        if (saveAnyway)
        {
            form.emplace_back("saveAnyway", "1");
        }
        portal(HttpMethod::Post, "/api/connect", form);
        esp.process();
    }

    // Every portal page and API call.
    void walkPortal()
    {
        portal(HttpMethod::Get, "/");
        portal(HttpMethod::Get, "/api/scan");
        portal(HttpMethod::Get, "/api/setup");
        portal(HttpMethod::Get, "/api/status");
        portal(HttpMethod::Get, "/api/result");
        portal(HttpMethod::Get, "/generate_204");
        portal(HttpMethod::Get, "/api/settings");
    }

    void walkManagement()
    {
        TEST_ASSERT_EQUAL_INT(200, management("/").status);
        TEST_ASSERT_EQUAL_INT(200, management("/api/status").status);
        TEST_ASSERT_EQUAL_INT(200, management("/api/networks").status);
        TEST_ASSERT_EQUAL_INT(200, management("/api/settings").status);
    }

    void assertNoSecretAnywhere()
    {
        for (const char* secret : kSecrets)
        {
            for (const std::string& answer : answers)
            {
                TEST_ASSERT_TRUE_MESSAGE(answer.find(secret) == std::string::npos, secret);
            }
            for (const auto& line : fakes.log.lines)
            {
                TEST_ASSERT_TRUE_MESSAGE(line.text.find(secret) == std::string::npos,
                                         line.text.c_str());
            }
            for (const std::string& entry : handled)
            {
                TEST_ASSERT_TRUE_MESSAGE(entry.find(secret) == std::string::npos, entry.c_str());
            }
            // Only the Digest hash of the management password is stored.
            for (const char* key : {"ha1", "id"})
            {
                const std::string stored = fakes.storage.getString("espmgr-mgmt", key).value_or("");
                TEST_ASSERT_TRUE(stored.find(kManagementPassword) == std::string::npos);
            }
        }
        TEST_ASSERT_FALSE(answers.empty());
        TEST_ASSERT_FALSE(fakes.log.lines.empty() && handled.empty());
    }
};

}  // namespace

void setUp()
{
}

void tearDown()
{
}

void test_no_secret_leaves_the_device_during_a_successful_setup()
{
    Device d;
    d.walkPortal();
    d.submit(kWifiPassword);
    d.walkPortal();
    d.fakes.wifi.completeConnect();
    d.esp.process();
    d.walkPortal();
    d.walkManagement();
    d.assertNoSecretAnywhere();
}

void test_no_secret_reaches_the_log_handler()
{
    Device d(/*withLogHandler=*/true);
    d.walkPortal();
    d.submit(kWifiPassword);
    d.fakes.wifi.completeConnect();
    d.esp.process();
    d.walkManagement();
    TEST_ASSERT_TRUE(d.fakes.log.lines.empty());
    TEST_ASSERT_FALSE(d.handled.empty());
    d.assertNoSecretAnywhere();
}

void test_no_secret_leaves_the_device_after_a_failed_test()
{
    Device d;
    d.submit(kWifiPassword);
    d.fakes.wifi.failConnect(espmgr::FailureReason::WrongPassword);
    d.esp.process();
    d.walkPortal();
    d.assertNoSecretAnywhere();
}

void test_no_secret_leaves_the_device_with_save_anyway()
{
    Device d;
    d.submit(kWifiPassword, true);
    d.walkPortal();
    d.fakes.wifi.completeConnect();
    d.esp.process();
    d.walkManagement();
    d.assertNoSecretAnywhere();
}

// A refused value is never echoed back or logged either.
void test_refused_passwords_are_not_echoed()
{
    Device d;
    const std::string tooLong(70, 'x');
    d.portal(HttpMethod::Post, "/api/connect", {{"ssid", "Home"}, {"password", tooLong}});
    d.portal(HttpMethod::Post, "/api/connect",
             {{"ssid", "Home"}, {"password", kWifiPassword}, {"managementPassword", "short"}});
    for (const std::string& answer : d.answers)
    {
        TEST_ASSERT_TRUE(answer.find(tooLong) == std::string::npos);
        TEST_ASSERT_TRUE(answer.find("short\"") == std::string::npos);
    }
    d.assertNoSecretAnywhere();
}

// A password-type Setting reaches the sketch, and nothing else: saved or changed from either site,
// checked or refused, and after a Settings Reset.
void test_setting_passwords_never_leave_the_device()
{
    Device d;
    d.submit(kWifiPassword);
    d.fakes.wifi.completeConnect();
    d.esp.process();
    TEST_ASSERT_EQUAL_STRING(kSettingPassword, d.esp.settings().text("mqtt_pass").c_str());
    TEST_ASSERT_EQUAL_STRING(kHiddenSettingPassword, d.esp.settings().text("hidden_pass").c_str());
    d.walkPortal();
    d.walkManagement();

    const HttpRequest::Fields change = {{"setting.mqtt_pass", kNewSettingPassword}};
    TEST_ASSERT_EQUAL_INT(200,
                          d.management(HttpMethod::Post, "/api/settings/check", change).status);
    TEST_ASSERT_EQUAL_INT(200, d.management(HttpMethod::Post, "/api/settings", change).status);
    d.esp.process();
    TEST_ASSERT_EQUAL_STRING(kNewSettingPassword, d.esp.settings().text("mqtt_pass").c_str());
    d.walkManagement();

    TEST_ASSERT_EQUAL_INT(200, d.management(HttpMethod::Post, "/api/settings-reset", {}).status);
    d.esp.process();
    TEST_ASSERT_TRUE(d.esp.settings().text("mqtt_pass").empty());
    d.assertNoSecretAnywhere();
}

// A refused value isn't echoed either: not one that's too long, not one for a Setting the site
// doesn't show.
void test_refused_setting_passwords_are_not_echoed()
{
    Device d;
    d.submit(kWifiPassword);
    d.fakes.wifi.completeConnect();
    d.esp.process();
    const std::string tooLong(70, 'x');
    for (const char* const path : {"/api/settings", "/api/settings/check"})
    {
        const HttpRequest::Fields longValue = {{"setting.mqtt_pass", tooLong}};
        TEST_ASSERT_EQUAL_INT(400, d.management(HttpMethod::Post, path, longValue).status);
        const HttpRequest::Fields hidden = {{"setting.hidden_pass", kNewSettingPassword}};
        TEST_ASSERT_EQUAL_INT(400, d.management(HttpMethod::Post, path, hidden).status);
    }
    TEST_ASSERT_EQUAL_STRING(kHiddenSettingPassword, d.esp.settings().text("hidden_pass").c_str());
    for (const std::string& answer : d.answers)
    {
        TEST_ASSERT_TRUE(answer.find(tooLong) == std::string::npos);
    }
    for (const auto& line : d.fakes.log.lines)
    {
        TEST_ASSERT_TRUE(line.text.find(tooLong) == std::string::npos);
    }
    d.assertNoSecretAnywhere();
}

// The pages are fixed bytes from flash: a stored password can't end up in them.
void test_pages_are_the_same_bytes_with_passwords_stored()
{
    Device d;
    d.submit(kWifiPassword, true);
    TEST_ASSERT_EQUAL_size_t(espmgr::web::kPortalPageSize,
                             d.portal(HttpMethod::Get, "/").body.size());
    TEST_ASSERT_TRUE(d.answers.back() ==
                     std::string(reinterpret_cast<const char*>(espmgr::web::kPortalPage),
                                 espmgr::web::kPortalPageSize));
    d.fakes.wifi.completeConnect();
    d.esp.process();
    const FakeHttpServer::Response page = d.management("/");
    TEST_ASSERT_TRUE(page.body ==
                     std::string(reinterpret_cast<const char*>(espmgr::web::kManagementPage),
                                 espmgr::web::kManagementPageSize));
}

// The upload token is handed out once and appears nowhere else: not in the log, not in the
// handler's entries, not in any other answer.
void test_the_upload_token_leaves_the_device_only_once()
{
    Device d(true, true);
    d.submit(kWifiPassword);
    d.fakes.wifi.completeConnect();
    d.esp.process();
    d.walkManagement();
    d.extraRandom = {0x5eed, 0xc0de, 0xf00d, 0xbeef, 0x1234, 0x5678, 0x9abc, 0xdef0};
    const FakeHttpServer::Response upload = d.management(HttpMethod::Post, "/api/updates/upload",
                                                         {{"version", "2.0.0"},
                                                          {"size", "1000"},
                                                          {"sha256", std::string(64, 'a')},
                                                          {"notes", "Better"}});
    d.extraRandom.clear();
    TEST_ASSERT_EQUAL_INT(200, upload.status);
    const std::string token = "5eedc0def00dbeef123456789abcdef0";
    TEST_ASSERT_TRUE(upload.body.find(token) != std::string::npos);
    TEST_ASSERT_EQUAL_STRING(token.c_str(), d.fakes.updates.receiveToken.c_str());
    d.esp.process();
    d.answers.pop_back();
    d.walkManagement();
    TEST_ASSERT_EQUAL_INT(200, d.management("/api/updates").status);
    for (const std::string& answer : d.answers)
    {
        TEST_ASSERT_TRUE_MESSAGE(answer.find(token) == std::string::npos, answer.c_str());
    }
    for (const auto& line : d.fakes.log.lines)
    {
        TEST_ASSERT_TRUE_MESSAGE(line.text.find(token) == std::string::npos, line.text.c_str());
    }
    for (const std::string& entry : d.handled)
    {
        TEST_ASSERT_TRUE_MESSAGE(entry.find(token) == std::string::npos, entry.c_str());
    }
    TEST_ASSERT_FALSE(d.handled.empty());
    d.assertNoSecretAnywhere();
}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(test_no_secret_leaves_the_device_during_a_successful_setup);
    RUN_TEST(test_no_secret_reaches_the_log_handler);
    RUN_TEST(test_no_secret_leaves_the_device_after_a_failed_test);
    RUN_TEST(test_no_secret_leaves_the_device_with_save_anyway);
    RUN_TEST(test_refused_passwords_are_not_echoed);
    RUN_TEST(test_setting_passwords_never_leave_the_device);
    RUN_TEST(test_refused_setting_passwords_are_not_echoed);
    RUN_TEST(test_pages_are_the_same_bytes_with_passwords_stored);
    RUN_TEST(test_the_upload_token_leaves_the_device_only_once);
    return UNITY_END();
}
