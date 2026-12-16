// onUpdateStarting and onUpdateEnded (#65): with a listener, a check or download waits for the
// next process(), so the sketch can pause its own TLS connections first; without one nothing
// changes.

#include <EspManager.h>
#include <FakePlatform.h>
#include <unity.h>

#include <string>
#include <vector>

using espmgr::ConnectionState;
using espmgr::FakePlatform;
using espmgr::FakeUpdateDriver;
using espmgr::LogLevel;
using espmgr::UpdateActivity;
using espmgr::UpdateDriver;
using espmgr::UpdateError;
using espmgr::UpdateErrorCode;
using espmgr::UpdateInfo;
using espmgr::UpdateManager;
using espmgr::UpdateState;

namespace
{

constexpr const char* kServer = "https://updates.example.com/lamp/";
constexpr const char* kKey = "-----BEGIN PUBLIC KEY-----\nTEST\n-----END PUBLIC KEY-----\n";
constexpr size_t kSize = 1000;
const char* kHashHex = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";

UpdateDriver::Sha256 imageHash()
{
    UpdateDriver::Sha256 hash{};
    for (size_t i = 0; i < hash.size(); ++i)
    {
        hash[i] = static_cast<uint8_t>(i);
    }
    return hash;
}

std::string manifest(const std::string& version)
{
    const std::string json = R"({"version":")" + version + R"(","url":"fw.bin","size":)" +
                             std::to_string(kSize) + R"(,"sha256":")" + kHashHex + R"("})";
    const std::optional<espmgr::Manifest> parsed = espmgr::Manifest::parse(json);
    TEST_ASSERT_TRUE(parsed.has_value());
    return json.substr(0, json.size() - 1) + R"(,"manifestSignature":")" +
           FakeUpdateDriver::signFor(*parsed, "stable") + "\"}";
}

// An EspManager on fakes, connected, running 1.0.0 with updates set up. `starting` adds an
// onUpdateStarting listener, which records how many connections the driver had opened by then
// and runs `whenStarting`.
struct Device
{
    FakePlatform fakes;
    EspManager esp{fakes.platform};
    std::vector<std::string> events;
    std::function<void()> whenStarting;

    explicit Device(bool starting = true)
    {
        fakes.wifi.scanStartSucceeds = false;
        esp.setLogLevel(LogLevel::Debug);
        esp.setFirmwareVersion("1.0.0");
        TEST_ASSERT_TRUE(esp.networks().save("Home", "correct horse"));
        esp.onUpdateAvailable([this](const UpdateInfo& i)
                              { events.push_back("available " + i.version); })
            .onUpdateStarted([this](const UpdateInfo& i)
                             { events.push_back("started " + i.version); })
            .onUpdateCompleted([this](const UpdateInfo& i)
                               { events.push_back("completed " + i.version); })
            .onUpdateFailed(
                [this](const UpdateError& e)
                { events.push_back(std::string("failed ") + espmgr::toString(e.code)); })
            .onUpdateEnded([this](UpdateActivity a)
                           { events.push_back(std::string("ended ") + espmgr::toString(a)); });
        if (starting)
        {
            esp.onUpdateStarting(
                [this](UpdateActivity a)
                {
                    events.push_back(
                        std::string("starting ") + espmgr::toString(a) + " after " +
                        std::to_string(fakes.updates.fetches + fakes.updates.downloads));
                    if (whenStarting)
                    {
                        whenStarting();
                    }
                });
        }
        TEST_ASSERT_TRUE(esp.updates().setServer(kServer));
        esp.updates().setPublicKey(kKey);
        esp.begin();
        esp.process();
        fakes.wifi.completeConnect(11);
        esp.process();
        TEST_ASSERT_EQUAL(ConnectionState::Connected, esp.state());
    }

    UpdateManager& updates()
    {
        return esp.updates();
    }

    void expect(const std::vector<std::string>& expected)
    {
        TEST_ASSERT_EQUAL(expected.size(), events.size());
        for (size_t i = 0; i < expected.size(); ++i)
        {
            TEST_ASSERT_EQUAL_STRING(expected[i].c_str(), events[i].c_str());
        }
    }

    // Finds 2.0.0 with a check, running the announced start if there is one.
    void find()
    {
        TEST_ASSERT_TRUE(updates().check());
        esp.process();
        esp.process();
        fakes.updates.finishFetch(manifest("2.0.0"));
        esp.process();
        TEST_ASSERT_EQUAL(UpdateState::Available, updates().state());
        events.clear();
    }

    void shortOfMemory()
    {
        fakes.system.largestBlock = UpdateManager::kMinLargestBlock - 1;
    }

    void enoughMemory()
    {
        fakes.system.largestBlock = UpdateManager::kMinLargestBlock;
    }
};

}  // namespace

void setUp()
{
}

void tearDown()
{
}

// Always announced (#74): without a listener the connection opens a process() later, and the
// memory test comes then too.
void test_without_a_starting_listener_a_check_is_announced_too()
{
    Device d(false);
    TEST_ASSERT_TRUE(d.updates().check());
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
    d.esp.process();
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.fetches);
    d.fakes.updates.finishFetch(manifest("1.0.0"));
    d.esp.process();
    // A check that finds nothing still ends.
    d.expect({"ended check"});
    d.events.clear();

    // A check asked for short of memory fails with LowMemory, then ends.
    d.shortOfMemory();
    TEST_ASSERT_TRUE(d.updates().check());
    d.esp.process();
    d.esp.process();
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.fetches);
    d.expect({"failed low-memory", "ended check"});
}

void test_a_check_waits_for_the_starting_listeners()
{
    Device d;
    TEST_ASSERT_TRUE(d.updates().check());
    TEST_ASSERT_EQUAL(UpdateState::Checking, d.updates().state());
    TEST_ASSERT_FALSE(d.updates().check());
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
    d.esp.process();  // the listeners run
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
    d.esp.process();  // then the check starts
    TEST_ASSERT_EQUAL(1, d.fakes.updates.fetches);
    d.fakes.updates.finishFetch(manifest("2.0.0"));
    d.esp.process();
    d.expect({"starting check after 0", "available 2.0.0", "ended check"});
}

void test_memory_the_listener_frees_counts()
{
    Device d;
    d.shortOfMemory();
    d.whenStarting = [&d] { d.enoughMemory(); };
    TEST_ASSERT_TRUE(d.updates().check());
    d.esp.process();
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.fetches);
}

void test_a_check_still_short_of_memory_fails_and_ends()
{
    Device d;
    d.shortOfMemory();
    TEST_ASSERT_TRUE(d.updates().check());
    d.esp.process();
    d.esp.process();
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    TEST_ASSERT_EQUAL(UpdateErrorCode::LowMemory, d.updates().lastError().code);
    d.expect({"starting check after 0", "failed low-memory", "ended check"});
}

void test_a_failed_check_ends_and_keeps_what_was_available()
{
    Device d;
    d.find();
    TEST_ASSERT_TRUE(d.updates().check());
    d.esp.process();
    d.esp.process();
    d.fakes.updates.fail(UpdateErrorCode::ServerUnreachable);
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
    d.expect({"starting check after 1", "failed server-unreachable", "ended check"});
}

void test_a_listener_calling_process_doesnt_start_the_check_early()
{
    Device d;
    d.whenStarting = [&d] { d.esp.process(); };
    TEST_ASSERT_TRUE(d.updates().check());
    d.esp.process();
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.fetches);
}

void test_an_announced_check_is_dropped_when_the_connection_goes()
{
    Device d;
    TEST_ASSERT_TRUE(d.updates().check());
    d.esp.process();
    d.fakes.wifi.loseConnection();
    d.esp.process();
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
    TEST_ASSERT_EQUAL(UpdateState::Idle, d.updates().state());
    d.expect({"starting check after 0", "ended check"});
}

void test_a_download_waits_for_the_starting_listeners()
{
    Device d;
    d.find();
    TEST_ASSERT_TRUE(d.updates().install());
    TEST_ASSERT_EQUAL(UpdateState::Downloading, d.updates().state());
    TEST_ASSERT_TRUE(d.updates().busy());
    TEST_ASSERT_FALSE(d.updates().install());
    d.esp.process();
    TEST_ASSERT_EQUAL(0, d.fakes.updates.downloads);
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.downloads);
    d.fakes.updates.finishDownload(kSize, imageHash());
    d.esp.process();  // verifying
    d.esp.process();  // installed
    TEST_ASSERT_EQUAL(UpdateState::Restarting, d.updates().state());
    d.expect({"starting download after 1", "started 2.0.0", "completed 2.0.0", "ended download"});
}

void test_a_failed_download_ends()
{
    Device d;
    d.find();
    TEST_ASSERT_TRUE(d.updates().install());
    d.esp.process();
    d.esp.process();
    d.fakes.updates.fail(UpdateErrorCode::DownloadFailed);
    d.esp.process();
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
    d.expect(
        {"starting download after 1", "started 2.0.0", "failed download-failed", "ended download"});
}

void test_a_download_short_of_memory_after_the_listeners_fails_and_ends()
{
    Device d;
    d.find();
    d.shortOfMemory();
    TEST_ASSERT_TRUE(d.updates().install());
    d.esp.process();
    d.esp.process();
    TEST_ASSERT_EQUAL(0, d.fakes.updates.downloads);
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
    d.expect({"starting download after 1", "failed low-memory", "ended download"});
}

void test_an_announced_download_fails_when_the_connection_goes()
{
    Device d;
    d.find();
    TEST_ASSERT_TRUE(d.updates().install());
    d.esp.process();
    d.fakes.wifi.loseConnection();
    d.esp.process();
    TEST_ASSERT_EQUAL(0, d.fakes.updates.downloads);
    TEST_ASSERT_EQUAL(UpdateState::Available, d.updates().state());
    d.expect({"starting download after 1", "failed download-failed", "ended download"});
}

void test_an_automatic_check_short_of_memory_waits_a_minute()
{
    Device d;
    d.updates().setAutoCheck(true);
    d.fakes.clock.randomValues.push_back(0);
    // The schedule starts with the next connection.
    d.fakes.wifi.loseConnection();
    d.esp.process();
    d.fakes.clock.advance(2000);
    d.esp.process();
    d.fakes.wifi.completeConnect(11);
    d.esp.process();
    TEST_ASSERT_EQUAL(ConnectionState::Connected, d.esp.state());
    d.events.clear();

    // Announced; still short once the listeners ran: no onUpdateFailed, but the activity ends.
    d.shortOfMemory();
    d.fakes.clock.advance(UpdateManager::kFirstCheckDelayMs);
    d.esp.process();
    d.esp.process();
    d.esp.process();
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
    d.expect({"starting check after 0", "ended check"});
    TEST_ASSERT_TRUE(d.fakes.log.contains("automatic update check put off a minute"));

    // Tried again a minute later, with or without a listener.
    d.enoughMemory();
    d.fakes.clock.advance(UpdateManager::kLowMemoryRetryMs - 1000);
    d.esp.process();
    d.esp.process();
    d.esp.process();
    TEST_ASSERT_EQUAL(0, d.fakes.updates.fetches);
    d.fakes.clock.advance(1000);
    d.esp.process();
    d.esp.process();
    d.esp.process();
    TEST_ASSERT_EQUAL(1, d.fakes.updates.fetches);
}

void test_activities_have_names()
{
    TEST_ASSERT_EQUAL_STRING("check", espmgr::toString(UpdateActivity::Check));
    TEST_ASSERT_EQUAL_STRING("download", espmgr::toString(UpdateActivity::Download));
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_without_a_starting_listener_a_check_is_announced_too);
    RUN_TEST(test_a_check_waits_for_the_starting_listeners);
    RUN_TEST(test_memory_the_listener_frees_counts);
    RUN_TEST(test_a_check_still_short_of_memory_fails_and_ends);
    RUN_TEST(test_a_failed_check_ends_and_keeps_what_was_available);
    RUN_TEST(test_a_listener_calling_process_doesnt_start_the_check_early);
    RUN_TEST(test_an_announced_check_is_dropped_when_the_connection_goes);
    RUN_TEST(test_a_download_waits_for_the_starting_listeners);
    RUN_TEST(test_a_failed_download_ends);
    RUN_TEST(test_a_download_short_of_memory_after_the_listeners_fails_and_ends);
    RUN_TEST(test_an_announced_download_fails_when_the_connection_goes);
    RUN_TEST(test_an_automatic_check_short_of_memory_waits_a_minute);
    RUN_TEST(test_activities_have_names);
    return UNITY_END();
}
