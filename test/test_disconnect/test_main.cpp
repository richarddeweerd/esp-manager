// esp.disconnect() and esp.reconnect(): leaving the network on purpose and staying off it until the
// sketch, or an Owner setting up a network in the Provisioning Portal, says otherwise.

#include <EspManager.h>
#include <FakePlatform.h>
#include <unity.h>

#include <string>
#include <vector>

using espmgr::ConnectionEvent;
using espmgr::ConnectionState;
using espmgr::FailureReason;
using espmgr::FakePlatform;
using espmgr::HttpMethod;
using espmgr::PortalState;

namespace
{

// A connected EspManager with one Saved Network, recording its events as text.
struct Device
{
    FakePlatform fakes;
    EspManager esp{fakes.platform};
    std::vector<std::string> events;

    Device()
    {
        fakes.wifi.scanStartSucceeds = false;
        esp.onDisconnected([this](FailureReason reason)
                           { events.push_back(std::string("disconnected ") + toString(reason)); })
            .onConnected([this](const espmgr::ConnectedInfo& info)
                         { events.push_back("connected " + info.ssid); })
            .onConnectFailed([this](const std::string& ssid, FailureReason)
                             { events.push_back("failed " + ssid); });
        TEST_ASSERT_TRUE(esp.networks().save("Home", "correct horse"));
        esp.begin();
        esp.process();
        fakes.wifi.completeConnect();
        esp.process();
        TEST_ASSERT_EQUAL(ConnectionState::Connected, esp.state());
        events.clear();
    }

    void wait(uint64_t ms)
    {
        fakes.clock.advance(ms);
        esp.process();
    }
};

}  // namespace

void setUp()
{
}

void tearDown()
{
}

void test_disconnect_leaves_the_network_and_reports_it()
{
    Device device;
    const int before = device.fakes.wifi.disconnectCalls;
    device.esp.disconnect();
    device.esp.process();
    TEST_ASSERT_EQUAL(ConnectionState::Idle, device.esp.state());
    TEST_ASSERT_EQUAL(before + 1, device.fakes.wifi.disconnectCalls);
    TEST_ASSERT_EQUAL(1, device.events.size());
    TEST_ASSERT_EQUAL_STRING("disconnected none", device.events[0].c_str());
    const auto history = device.esp.connectionHistory().entries();
    TEST_ASSERT_EQUAL(ConnectionEvent::Kind::Disconnected, history.back().kind);
    TEST_ASSERT_EQUAL(FailureReason::None, history.back().reason);
    // The Saved Networks stay.
    TEST_ASSERT_EQUAL(1, device.esp.networks().count());
}

void test_a_disconnected_device_does_not_retry()
{
    Device device;
    device.esp.disconnect();
    device.esp.process();
    const size_t calls = device.fakes.wifi.connectCalls.size();
    device.wait(10 * 60 * 1000);
    device.wait(10 * 60 * 1000);
    TEST_ASSERT_EQUAL(ConnectionState::Idle, device.esp.state());
    TEST_ASSERT_EQUAL(calls, device.fakes.wifi.connectCalls.size());
}

void test_saving_a_network_while_disconnected_does_not_connect()
{
    Device device;
    device.esp.disconnect();
    device.esp.process();
    const size_t calls = device.fakes.wifi.connectCalls.size();
    TEST_ASSERT_TRUE(device.esp.networks().save("Office", "another password"));
    device.wait(5000);
    TEST_ASSERT_EQUAL(ConnectionState::Idle, device.esp.state());
    TEST_ASSERT_EQUAL(calls, device.fakes.wifi.connectCalls.size());
}

void test_reconnect_connects_on_the_next_process()
{
    Device device;
    device.esp.disconnect();
    device.esp.process();
    const size_t calls = device.fakes.wifi.connectCalls.size();
    device.esp.reconnect();
    TEST_ASSERT_EQUAL(ConnectionState::Idle, device.esp.state());
    device.esp.process();
    TEST_ASSERT_EQUAL(ConnectionState::Connecting, device.esp.state());
    TEST_ASSERT_EQUAL(calls + 1, device.fakes.wifi.connectCalls.size());
    device.fakes.wifi.completeConnect();
    device.esp.process();
    TEST_ASSERT_EQUAL(ConnectionState::Connected, device.esp.state());
}

void test_disconnect_while_waiting_stops_the_retries()
{
    Device device;
    device.fakes.wifi.loseConnection();
    device.esp.process();
    TEST_ASSERT_EQUAL(ConnectionState::Waiting, device.esp.state());
    device.esp.disconnect();
    device.esp.process();
    const size_t calls = device.fakes.wifi.connectCalls.size();
    device.wait(10 * 60 * 1000);
    TEST_ASSERT_EQUAL(ConnectionState::Idle, device.esp.state());
    TEST_ASSERT_EQUAL(calls, device.fakes.wifi.connectCalls.size());
    // Only the lost connection was reported, not a second disconnect.
    TEST_ASSERT_EQUAL(1, device.events.size());
}

void test_disconnect_while_connecting_raises_no_failure()
{
    Device device;
    device.fakes.wifi.loseConnection();
    device.esp.process();
    device.wait(60 * 1000);
    TEST_ASSERT_EQUAL(ConnectionState::Connecting, device.esp.state());
    device.events.clear();
    device.esp.disconnect();
    device.wait(60 * 1000);
    TEST_ASSERT_EQUAL(ConnectionState::Idle, device.esp.state());
    TEST_ASSERT_TRUE(device.events.empty());
}

void test_wait_for_connection_returns_at_once_while_disconnected()
{
    Device device;
    device.esp.disconnect();
    const uint64_t start = device.fakes.clock.nowMs();
    TEST_ASSERT_FALSE(device.esp.waitForConnection(30000));
    TEST_ASSERT_EQUAL_UINT64(start, device.fakes.clock.nowMs());
}

void test_the_time_disconnected_does_not_open_the_portal()
{
    Device device;
    device.esp.portal().setOpenAfterFailingFor(60 * 1000);
    device.esp.disconnect();
    device.wait(30 * 1000);
    device.wait(60 * 1000);
    TEST_ASSERT_EQUAL(PortalState::Off, device.esp.portalState());
    // After reconnect() the time counts from then.
    device.esp.reconnect();
    device.wait(30 * 1000);
    TEST_ASSERT_EQUAL(PortalState::Off, device.esp.portalState());
    device.wait(31 * 1000);
    device.esp.process();
    TEST_ASSERT_EQUAL(PortalState::Active, device.esp.portalState());
}

void test_a_network_provisioned_in_the_portal_ends_the_disconnect()
{
    Device device;
    device.esp.disconnect();
    device.esp.startPortal();
    device.esp.process();
    device.esp.process();
    TEST_ASSERT_EQUAL(PortalState::Active, device.esp.portalState());
    device.fakes.http.localIp = device.fakes.wifi.apIp;
    const auto response = device.fakes.http.request(
        HttpMethod::Post, "/api/connect", {{"ssid", "Office"}, {"password", "another password"}},
        {{"X-Requested-With", "EspManager"}});
    TEST_ASSERT_EQUAL_INT(200, response.status);
    device.esp.process();
    device.fakes.wifi.completeConnect();
    device.esp.process();
    device.esp.process();
    TEST_ASSERT_EQUAL(ConnectionState::Connected, device.esp.state());
    TEST_ASSERT_TRUE(device.esp.networks().contains("Office"));
    // Losing it now retries as usual.
    device.fakes.wifi.loseConnection();
    device.esp.process();
    TEST_ASSERT_EQUAL(ConnectionState::Waiting, device.esp.state());
}

void test_a_trial_that_fails_while_disconnected_stays_idle()
{
    Device device;
    device.esp.disconnect();
    device.esp.startPortal();
    device.esp.process();
    device.esp.process();
    device.fakes.http.localIp = device.fakes.wifi.apIp;
    device.fakes.http.request(HttpMethod::Post, "/api/connect",
                              {{"ssid", "Office"}, {"password", "wrong password"}},
                              {{"X-Requested-With", "EspManager"}});
    device.esp.process();
    device.fakes.wifi.failConnect(FailureReason::WrongPassword);
    device.esp.process();
    const size_t calls = device.fakes.wifi.connectCalls.size();
    device.wait(60 * 1000);
    TEST_ASSERT_EQUAL(ConnectionState::Idle, device.esp.state());
    TEST_ASSERT_EQUAL(calls, device.fakes.wifi.connectCalls.size());
}

void test_a_network_reset_keeps_the_device_disconnected_until_provisioned()
{
    Device device;
    device.esp.disconnect();
    TEST_ASSERT_TRUE(device.esp.networkReset());
    device.esp.process();
    device.esp.process();
    TEST_ASSERT_EQUAL(PortalState::Active, device.esp.portalState());
    TEST_ASSERT_EQUAL(ConnectionState::Idle, device.esp.state());
}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(test_disconnect_leaves_the_network_and_reports_it);
    RUN_TEST(test_a_disconnected_device_does_not_retry);
    RUN_TEST(test_saving_a_network_while_disconnected_does_not_connect);
    RUN_TEST(test_reconnect_connects_on_the_next_process);
    RUN_TEST(test_disconnect_while_waiting_stops_the_retries);
    RUN_TEST(test_disconnect_while_connecting_raises_no_failure);
    RUN_TEST(test_wait_for_connection_returns_at_once_while_disconnected);
    RUN_TEST(test_the_time_disconnected_does_not_open_the_portal);
    RUN_TEST(test_a_network_provisioned_in_the_portal_ends_the_disconnect);
    RUN_TEST(test_a_trial_that_fails_while_disconnected_stays_idle);
    RUN_TEST(test_a_network_reset_keeps_the_device_disconnected_until_provisioned);
    return UNITY_END();
}
