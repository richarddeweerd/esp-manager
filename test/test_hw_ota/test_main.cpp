// On-device test of firmware updates (#47): a real download over HTTPS into the other OTA slot,
// a real restart into it, confirming, a real rollback by the bootloader, and an image the host
// uploads as the Owner's browser would (#53). It runs over five boots of the same image;
// scripts/run-hw-tests.py serves the Manifests and the image (this test's own app image, signed
// with the test-only key in test/keys/) and tells each boot which version it is:
//   1. 1.0.0 refuses a relabelled Manifest and one signed for another channel before downloading,
//      and an image that doesn't match the signed SHA-256 after, then installs 2.0.0 and
//      restarts.
//   2. 2.0.0 starts pending, confirms once connected, then installs 3.0.0 and restarts.
//   3. 3.0.0 starts pending with confirmManually() and restarts without confirming, as a firmware
//      that crashes would.
//   4. The bootloader has gone back to 2.0.0, which reports the rollback. Then the host uploads
//      4.0.0 through the Management Interface: a relabelled Manifest is refused, a wrong token
//      and a wrong client get no answer, and the image arrives with Expect: 100-continue while
//      the board measures its longest loop() gap. The board installs it and restarts.
//   5. 4.0.0 starts pending, from an upload, and confirms once connected.
//
// Each boot asks the host:  "ESPMGR-HW OTA <running slot>"
//                     →     "OTA <boot> <version> <server> <expected slot, or ->"
// The upload in boot 4 asks:  "ESPMGR-HW UPLOAD <ip>"  →  "UPLOAD TOKEN <port> <token> <size>"
//                              "ESPMGR-HW UPLOAD SEND"  →  "UPLOAD DONE <outcome>"
// The summary at the end counts the last boot's tests; run-hw-tests.py also counts failures
// reported by the earlier boots. A failure ends the run in that boot. Needs the min_spiffs.csv
// partition table (the -ota environments), since the HTTPS client doesn't fit the default slots.
#include <Arduino.h>
#include <EspManager.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <unity.h>

#include "../hw/HostLink.h"
#include "TestKeys.h"

#include <cstdio>
#include <string>
#include <vector>

using espmgr::UpdateErrorCode;
using espmgr::UpdateOutcome;
using espmgr::UpdateState;

namespace
{

EspManager esp;

int boot = 0;
std::string version;
std::string server;
std::string expectedSlot;

// Must match scripts/run-hw-tests.py. Set with setPassword(), since the rig can't use the
// Provisioning Portal; a real device never has a password in its firmware.
const char* const kManagementPassword = "rig-management";

std::vector<espmgr::UpdateError> failures;
std::vector<std::string> available;
int progressEvents = 0;

// Removes the Management Interface password the upload boot sets.
void clearManagementPassword()
{
    Preferences preferences;
    if (preferences.begin(espmgr::ManagementInterface::kStorageNamespace, false))
    {
        preferences.clear();
        preferences.end();
    }
}

std::string runningSlot()
{
    const esp_partition_t* running = esp_ota_get_running_partition();
    return running == nullptr ? "?" : running->label;
}

void idle()
{
    esp.process();
    delay(5);
}

// Asks the host which boot this is. False when the host doesn't serve updates (a plain
// `pio test`), or answers something else.
bool askHost()
{
    const std::string answer =
        hostlink::ask("ESPMGR-HW OTA " + runningSlot(), "OTA ", 10000, [] { delay(5); });
    char versionText[32];
    char serverText[128];
    char slotText[16];
    if (std::sscanf(answer.c_str(), "%d %31s %127s %15s", &boot, versionText, serverText,
                    slotText) != 4)
    {
        return false;
    }
    version = versionText;
    server = serverText;
    expectedSlot = slotText;
    return true;
}

void setUpUpdates(bool manualConfirm)
{
    esp.setFirmwareVersion(version);
    TEST_ASSERT_TRUE(esp.updates().setServer(server));
    esp.updates().setPublicKey(testkeys::kPublicKey).setRootCa(testkeys::kRootCa);
    if (manualConfirm)
    {
        esp.updates().confirmManually();
    }
    // The upload in boot 4 goes through the Management Interface.
    esp.updates().allowUpload();
    esp.management().enable();
    esp.onUpdateFailed([](const espmgr::UpdateError& error) { failures.push_back(error); });
    esp.onUpdateAvailable([](const espmgr::UpdateInfo& info)
                          { available.push_back(info.version); });
    esp.onUpdateProgress([](const espmgr::UpdateProgress&) { ++progressEvents; });
}

// Runs process() until `done` or `timeoutMs` pass.
template <typename Done> bool processUntil(Done done, uint32_t timeoutMs)
{
    const uint32_t start = millis();
    while (millis() - start < timeoutMs)
    {
        idle();
        if (done())
        {
            return true;
        }
    }
    return false;
}

// Checks `channel` and waits for the answer: the version found, or "" with the failure counted.
std::string checkChannel(const char* channel)
{
    TEST_ASSERT_TRUE(esp.updates().setChannel(channel));
    const size_t failed = failures.size();
    TEST_ASSERT_TRUE_MESSAGE(esp.updates().check(), "check() didn't start");
    TEST_ASSERT_TRUE_MESSAGE(
        processUntil([] { return esp.updates().state() != UpdateState::Checking; }, 30000),
        "no answer to the check within 30 s");
    // Events are delivered at the end of process(), after the state changed.
    idle();
    if (failures.size() > failed)
    {
        Serial.printf("check failed: %s (HTTP %d)\n", espmgr::toString(failures.back().code),
                      failures.back().httpStatus);
        return "";
    }
    return esp.updates().available().version;
}

// Installs what the check found; doesn't return when the board restarts into it.
void installAndRestart()
{
    Serial.flush();
    TEST_ASSERT_TRUE_MESSAGE(esp.updates().install(), "install() didn't start");
    const size_t failed = failures.size();
    processUntil([&] { return failures.size() > failed; }, 120000);
    if (failures.size() > failed)
    {
        Serial.printf("install failed: %s\n", espmgr::toString(failures.back().code));
        TEST_FAIL_MESSAGE("the install failed");
    }
    TEST_FAIL_MESSAGE("still running 2 minutes after install()");
}

void connect()
{
    // The Saved Network stored in the first boot.
    TEST_ASSERT_TRUE_MESSAGE(esp.waitForConnection(30000), "not connected within 30 s");
}

}  // namespace

void setUp()
{
    hostlink::printWifiEvents();
}

void tearDown()
{
}

// --- Boot 1: 1.0.0, freshly flashed ---

void test_runs_from_the_first_slot()
{
    TEST_ASSERT_FALSE(esp.updates().pending());
    TEST_ASSERT_EQUAL(UpdateOutcome::None, esp.updates().lastResult().outcome);
}

void test_a_relabelled_manifest_is_refused_before_downloading()
{
    connect();
    // Signed for 2.0.0, offered as 9.0.0: the real ECDSA check of the Signed Statement fails.
    TEST_ASSERT_EQUAL_STRING("", checkChannel("relabelled").c_str());
    TEST_ASSERT_EQUAL_STRING("signature-invalid", espmgr::toString(failures.back().code));
    TEST_ASSERT_EQUAL(UpdateState::Idle, esp.updates().state());
    TEST_ASSERT_FALSE(esp.updates().install());
    TEST_ASSERT_EQUAL(0, progressEvents);
}

void test_a_manifest_for_another_channel_is_refused()
{
    // A good Manifest signed for "stable", served as "elsewhere".
    TEST_ASSERT_EQUAL_STRING("", checkChannel("elsewhere").c_str());
    TEST_ASSERT_EQUAL_STRING("signature-invalid", espmgr::toString(failures.back().code));
    TEST_ASSERT_EQUAL(0, progressEvents);
}

void test_an_image_that_doesnt_match_the_signed_hash_is_refused()
{
    TEST_ASSERT_EQUAL_STRING("9.0.0", checkChannel("tampered").c_str());
    const size_t failed = failures.size();
    TEST_ASSERT_TRUE(esp.updates().install());
    TEST_ASSERT_TRUE_MESSAGE(processUntil([&] { return failures.size() > failed; }, 120000),
                             "the install didn't end within 2 minutes");
    TEST_ASSERT_EQUAL_STRING("hash-mismatch", espmgr::toString(failures.back().code));
    TEST_ASSERT_GREATER_THAN(0, progressEvents);
    TEST_ASSERT_EQUAL(UpdateOutcome::Failed, esp.updates().lastResult().outcome);
    // Still the same firmware next time.
    TEST_ASSERT_EQUAL_STRING(runningSlot().c_str(), esp_ota_get_boot_partition()->label);
}

void test_installs_2_0_0()
{
    TEST_ASSERT_EQUAL_STRING("2.0.0", checkChannel("stable").c_str());
    installAndRestart();
}

void firstBoot()
{
    {
        // A record from an earlier run would confuse the outcome checks.
        Preferences preferences;
        preferences.begin(espmgr::UpdateManager::kNamespace, false);
        preferences.clear();
        preferences.end();
    }
    clearManagementPassword();
    setUpUpdates(false);
    // Kept in NVS for the later boots.
    esp.networks().save(hostlink::testSsid, hostlink::testPassword);
    esp.begin();
    RUN_TEST(test_runs_from_the_first_slot);
    RUN_TEST(test_a_relabelled_manifest_is_refused_before_downloading);
    RUN_TEST(test_a_manifest_for_another_channel_is_refused);
    RUN_TEST(test_an_image_that_doesnt_match_the_signed_hash_is_refused);
    if (Unity.TestFailures == 0)
    {
        RUN_TEST(test_installs_2_0_0);
    }
}

// --- Boot 2: 2.0.0, pending ---

void test_new_firmware_starts_pending_in_the_other_slot()
{
    TEST_ASSERT_EQUAL_STRING(expectedSlot.c_str(), runningSlot().c_str());
    TEST_ASSERT_TRUE(esp.updates().pending());
    TEST_ASSERT_EQUAL(UpdateOutcome::Pending, esp.updates().lastResult().outcome);
    TEST_ASSERT_EQUAL_STRING("2.0.0", esp.updates().lastResult().toVersion.c_str());
}

void test_connecting_confirms_it()
{
    connect();
    TEST_ASSERT_TRUE(processUntil([] { return !esp.updates().pending(); }, 5000));
    const espmgr::UpdateRecord& record = esp.updates().lastResult();
    TEST_ASSERT_EQUAL(UpdateOutcome::Succeeded, record.outcome);
    TEST_ASSERT_EQUAL_STRING("1.0.0", record.fromVersion.c_str());
    TEST_ASSERT_EQUAL_STRING("2.0.0", record.toVersion.c_str());
    TEST_ASSERT_EQUAL(espmgr::UpdateMethod::Manual, record.method);
    esp_ota_img_states_t state;
    TEST_ASSERT_EQUAL(ESP_OK, esp_ota_get_state_partition(esp_ota_get_running_partition(), &state));
    TEST_ASSERT_EQUAL(ESP_OTA_IMG_VALID, state);
}

void test_installs_3_0_0()
{
    TEST_ASSERT_EQUAL_STRING("3.0.0", checkChannel("stable").c_str());
    installAndRestart();
}

void secondBoot()
{
    setUpUpdates(false);
    esp.begin();
    RUN_TEST(test_new_firmware_starts_pending_in_the_other_slot);
    RUN_TEST(test_connecting_confirms_it);
    if (Unity.TestFailures == 0)
    {
        RUN_TEST(test_installs_3_0_0);
    }
}

// --- Boot 3: 3.0.0, which never confirms ---

void test_manual_confirm_waits_for_the_sketch()
{
    TEST_ASSERT_EQUAL_STRING(expectedSlot.c_str(), runningSlot().c_str());
    TEST_ASSERT_TRUE(esp.updates().pending());
    connect();
    processUntil([] { return false; }, 1000);
    TEST_ASSERT_TRUE(esp.updates().pending());
    TEST_ASSERT_EQUAL(UpdateOutcome::Pending, esp.updates().lastResult().outcome);
}

// Restarts the way a crash would: no confirmation, no esp.restart().
void test_restarts_without_confirming()
{
    WiFi.disconnect();
    delay(200);
    Serial.flush();
    esp_restart();
}

void thirdBoot()
{
    setUpUpdates(true);
    esp.begin();
    RUN_TEST(test_manual_confirm_waits_for_the_sketch);
    if (Unity.TestFailures == 0)
    {
        RUN_TEST(test_restarts_without_confirming);
    }
}

// --- Boot 4: back on 2.0.0 ---

void test_the_bootloader_rolled_back()
{
    TEST_ASSERT_EQUAL_STRING(expectedSlot.c_str(), runningSlot().c_str());
    TEST_ASSERT_FALSE(esp.updates().pending());
    const espmgr::UpdateRecord& record = esp.updates().lastResult();
    TEST_ASSERT_EQUAL(UpdateOutcome::RolledBack, record.outcome);
    TEST_ASSERT_EQUAL_STRING("3.0.0", record.toVersion.c_str());
    // Raised from the first process().
    idle();
    TEST_ASSERT_EQUAL(1, failures.size());
    TEST_ASSERT_EQUAL(UpdateErrorCode::RolledBack, failures[0].code);
    TEST_ASSERT_EQUAL_STRING("3.0.0", failures[0].version.c_str());
}

void test_nothing_newer_is_offered_after_the_rollback()
{
    connect();
    // The host serves 2.0.0 again, which is what's running.
    TEST_ASSERT_EQUAL_STRING("", checkChannel("stable").c_str());
    TEST_ASSERT_TRUE(available.empty());
}

// The host's side of the upload: refusals, then the token for the real one. Fills `port`,
// `token` and `size`.
void askForUploadToken(uint16_t& port, std::string& token, size_t& size)
{
    TEST_ASSERT_TRUE(esp.management().setPassword(kManagementPassword));
    TEST_ASSERT_TRUE_MESSAGE(processUntil([] { return esp.management().active(); }, 5000),
                             "the Management Interface didn't become active");
    const std::string answer =
        hostlink::ask("ESPMGR-HW UPLOAD " + std::string(WiFi.localIP().toString().c_str()),
                      "UPLOAD ", 60000, idle);
    unsigned portNumber = 0;
    char tokenText[40];
    unsigned long sizeNumber = 0;
    if (std::sscanf(answer.c_str(), "TOKEN %u %39s %lu", &portNumber, tokenText, &sizeNumber) != 3)
    {
        Serial.printf("the host answered: %s\n", answer.c_str());
        TEST_FAIL_MESSAGE("the host's upload checks failed");
    }
    port = static_cast<uint16_t>(portNumber);
    token = tokenText;
    size = sizeNumber;
}

void test_an_upload_is_refused_unless_signed_and_from_the_browser_that_asked()
{
    uint16_t port = 0;
    std::string token;
    size_t size = 0;
    askForUploadToken(port, token, size);
    TEST_ASSERT_EQUAL(esp.updates().uploadPort(), port);
    TEST_ASSERT_EQUAL(UpdateState::Receiving, esp.updates().state());

    // The right token from another address (the board itself) gets no answer either.
    WiFiClient other;
    TEST_ASSERT_TRUE_MESSAGE(other.connect(WiFi.localIP(), port, 3000),
                             "couldn't reach the upload port from the board itself");
    other.printf("POST /upload?token=%s HTTP/1.1\r\nHost: %s\r\nContent-Length: %u\r\n\r\n",
                 token.c_str(), WiFi.localIP().toString().c_str(), static_cast<unsigned>(size));
    token.assign(token.size(), '\0');
    int answered = 0;
    const uint32_t start = millis();
    while (millis() - start < 5000 && other.connected())
    {
        while (other.available() > 0)
        {
            other.read();
            ++answered;
        }
        idle();
    }
    TEST_ASSERT_FALSE_MESSAGE(other.connected(),
                              "the upload port kept another client's connection");
    TEST_ASSERT_EQUAL_MESSAGE(0, answered, "the upload port answered another client");
    other.stop();
    TEST_ASSERT_EQUAL(UpdateState::Receiving, esp.updates().state());
}

void test_installs_an_uploaded_4_0_0()
{
    // Measured between process() calls while the image comes in: the receiver runs in its own
    // task, so loop() keeps going.
    uint32_t lastCall = millis();
    uint32_t longestGap = 0;
    const std::string answer = hostlink::ask(
        "ESPMGR-HW UPLOAD SEND", "UPLOAD DONE ", 120000,
        [&]
        {
            const uint32_t now = millis();
            if (esp.updates().state() == UpdateState::Receiving && now - lastCall > longestGap)
            {
                longestGap = now - lastCall;
            }
            lastCall = now;
            idle();
        });
    Serial.printf("longest loop() gap while receiving: %u ms\n", static_cast<unsigned>(longestGap));
    TEST_ASSERT_EQUAL_STRING_MESSAGE("ok", answer.c_str(), "the host's upload failed");
    TEST_ASSERT_LESS_THAN_MESSAGE(250, longestGap, "loop() stalled while the image came in");

    const size_t failed = failures.size();
    TEST_ASSERT_TRUE_MESSAGE(
        processUntil(
            [&] { return failures.size() > failed || esp.updates().state() == UpdateState::Idle; },
            60000),
        "the install didn't end within a minute");
    if (failures.size() > failed)
    {
        Serial.printf("install failed: %s\n", espmgr::toString(failures.back().code));
        TEST_FAIL_MESSAGE("the uploaded image wasn't installed");
    }
    TEST_ASSERT_EQUAL(UpdateOutcome::Pending, esp.updates().lastResult().outcome);
    TEST_ASSERT_EQUAL_STRING("4.0.0", esp.updates().lastResult().toVersion.c_str());
    TEST_ASSERT_EQUAL(espmgr::UpdateMethod::Upload, esp.updates().lastResult().method);
    Serial.flush();
    esp.restart();
    processUntil([] { return false; }, 5000);
    TEST_FAIL_MESSAGE("still running 5 s after restart()");
}

void fourthBoot()
{
    setUpUpdates(false);
    // Restarted by the test once it has checked the install.
    esp.updates().setRestartAfterInstall(false);
    esp.begin();
    RUN_TEST(test_the_bootloader_rolled_back);
    RUN_TEST(test_nothing_newer_is_offered_after_the_rollback);
    if (Unity.TestFailures == 0)
    {
        RUN_TEST(test_an_upload_is_refused_unless_signed_and_from_the_browser_that_asked);
    }
    if (Unity.TestFailures == 0)
    {
        RUN_TEST(test_installs_an_uploaded_4_0_0);
    }
}

// --- Boot 5: 4.0.0, uploaded ---

void test_uploaded_firmware_starts_pending_in_the_other_slot()
{
    TEST_ASSERT_EQUAL_STRING(expectedSlot.c_str(), runningSlot().c_str());
    TEST_ASSERT_TRUE(esp.updates().pending());
    const espmgr::UpdateRecord& record = esp.updates().lastResult();
    TEST_ASSERT_EQUAL(UpdateOutcome::Pending, record.outcome);
    TEST_ASSERT_EQUAL(espmgr::UpdateMethod::Upload, record.method);
}

void test_connecting_confirms_the_upload()
{
    connect();
    TEST_ASSERT_TRUE(processUntil([] { return !esp.updates().pending(); }, 5000));
    const espmgr::UpdateRecord& record = esp.updates().lastResult();
    TEST_ASSERT_EQUAL(UpdateOutcome::Succeeded, record.outcome);
    TEST_ASSERT_EQUAL_STRING("2.0.0", record.fromVersion.c_str());
    TEST_ASSERT_EQUAL_STRING("4.0.0", record.toVersion.c_str());
    TEST_ASSERT_EQUAL(espmgr::UpdateMethod::Upload, record.method);
}

void fifthBoot()
{
    setUpUpdates(false);
    esp.begin();
    RUN_TEST(test_uploaded_firmware_starts_pending_in_the_other_slot);
    RUN_TEST(test_connecting_confirms_the_upload);
}

void test_needs_the_host()
{
    TEST_IGNORE_MESSAGE("no test network or update server (run through scripts/run-hw-tests.py)");
}

void setup()
{
    Serial.begin(115200);
    hostlink::startWifiEventLog();
    // Every boot after the first starts through a restart: esp.restart(), esp_restart() or the
    // bootloader's rollback after one.
    if (esp_reset_reason() == ESP_RST_SW)
    {
        hostlink::waitForHostAfterRestart(10000);
    }
    else
    {
        hostlink::askForNetwork(10000);
    }
    UNITY_BEGIN();
    const bool host = askHost();
    if (!host || (boot == 1 && !hostlink::haveNetwork()))
    {
        RUN_TEST(test_needs_the_host);
    }
    else if (boot == 1)
    {
        firstBoot();
    }
    else if (boot == 2)
    {
        secondBoot();
    }
    else if (boot == 3)
    {
        thirdBoot();
    }
    else if (boot == 4)
    {
        fourthBoot();
    }
    else
    {
        fifthBoot();
    }
    // Leave the board as the other tests expect it: no Saved Network, no management password,
    // not associated.
    esp.networkReset();
    clearManagementPassword();
    WiFi.disconnect();
    delay(200);
    UNITY_END();
    hostlink::printWifiEvents();
}

void loop()
{
}
