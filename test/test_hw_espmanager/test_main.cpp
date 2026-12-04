// On-device test of EspManager as a sketch uses it: the default constructor on real hardware,
// a network saved with esp.networks(), then begin() and waitForConnection(), which calls
// process() (#7, #9), the default hostname and a static-IP Saved Network (#10), and the
// Provisioning Portal opened next to the connection (#12). The rig can't join the portal's
// access point, so it checks from the test network that the portal refuses it there and that the
// captive DNS server answers every name with the access point's address (#13), the status
// against what the Wi-Fi library and the chip report (#16), and the Management Interface, which
// the rig logs in to with Digest over the test network (#17), moving between two Saved Networks
// while the rig switches its access point from one name to the other and back (#21), and a
// Network Reset at the end (#19), so the test networks are forgotten afterwards. Network Time
// syncs from the public NTP servers through the rig's NAT (#43). Before the reset, the rig
// takes the test network away for a while to check the backoff and the reconnect, and the test
// checks esp.disconnect() and reconnect() (#56).
//
// Run it with scripts/run-hw-tests.py, which sends the test network; see test/hw/HostLink.h.

#include <Arduino.h>
#include <EspManager.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <unity.h>

#include "../hw/HostLink.h"

#include <algorithm>
#include <ctime>
#include <string>
#include <vector>

using espmgr::ConnectedInfo;
using espmgr::ConnectionState;
using espmgr::FailureReason;
using espmgr::LogLevel;
using espmgr::PortalState;

namespace
{

EspManager esp;
std::vector<std::string> events;
ConnectedInfo connected;
std::string portalSsid;
std::vector<espmgr::TimeSyncInfo> timeSyncs;

// What the connection listeners reported, in order, with millis() when each was called (#56).
struct Seen
{
    enum class Kind
    {
        State,
        Connected,
        Disconnected,
        ConnectFailed,
    };
    Kind kind;
    uint32_t ms;
    // For State: the new state.
    ConnectionState to;
    // For Connected and ConnectFailed.
    std::string ssid;
    // For Disconnected and ConnectFailed.
    FailureReason reason;
};
std::vector<Seen> seen;

// Must match scripts/run-hw-tests.py. Set with setPassword(), since the rig can't use the
// Provisioning Portal; a real device never has a password in its firmware.
const char* const kManagementPassword = "rig-management";

// Removes a Management Interface password an earlier run left on the board.
void clearManagementPassword()
{
    Preferences preferences;
    if (preferences.begin(espmgr::ManagementInterface::kStorageNamespace, false))
    {
        preferences.clear();
        preferences.end();
    }
}

const char* name(ConnectionState state)
{
    switch (state)
    {
    case ConnectionState::Idle:
        return "Idle";
    case ConnectionState::Connecting:
        return "Connecting";
    case ConnectionState::Connected:
        return "Connected";
    case ConnectionState::Waiting:
        return "Waiting";
    }
    return "?";
}

}  // namespace

void setUp()
{
    hostlink::printWifiEvents();
}

void tearDown()
{
}

void test_saved_network_is_stored()
{
    HOSTLINK_REQUIRE_NETWORK();
    TEST_ASSERT_TRUE(esp.networks().save(hostlink::testSsid, hostlink::testPassword));
    TEST_ASSERT_EQUAL(1, esp.networks().count());
}

void test_begin_returns_at_once_and_stays_idle()
{
    const uint32_t start = millis();
    esp.begin();
    TEST_ASSERT_LESS_THAN_UINT32(100, millis() - start);
    TEST_ASSERT_EQUAL_STRING("Idle", name(esp.state()));
}

void test_wait_for_connection_connects_to_the_saved_network()
{
    HOSTLINK_REQUIRE_NETWORK();
    const uint32_t start = millis();
    TEST_ASSERT_TRUE_MESSAGE(esp.waitForConnection(30000), "not connected within 30 s");
    TEST_ASSERT_LESS_THAN_UINT32(30000, millis() - start);
    TEST_ASSERT_EQUAL_STRING("Connected", name(esp.state()));
    TEST_ASSERT_EQUAL_STRING(hostlink::testSsid.c_str(), connected.ssid.c_str());
    TEST_ASSERT_FALSE(connected.ip.isUnset());
    TEST_ASSERT_NOT_EQUAL(0, connected.channel);
    TEST_ASSERT_TRUE(events.size() >= 2);
    TEST_ASSERT_EQUAL_STRING("Idle>Connecting", events.front().c_str());
    TEST_ASSERT_EQUAL_STRING("Connecting>Connected", events.back().c_str());
}

void test_each_process_call_is_short()
{
    HOSTLINK_REQUIRE_NETWORK();
    uint32_t longest = 0;
    for (int i = 0; i < 200; ++i)
    {
        const uint32_t start = micros();
        esp.process();
        longest = std::max(longest, micros() - start);
    }
    TEST_ASSERT_LESS_THAN_UINT32_MESSAGE(5000, longest, "process() took 5 ms or more");
    TEST_ASSERT_EQUAL_STRING("Connected", name(esp.state()));
}

// Reconnects through the state machine: drops the connection and waits for the next attempt.
bool reconnect()
{
    WiFi.disconnect();
    return esp.waitForConnection(30000);
}

void test_hostname_reaches_the_wifi_stack()
{
    HOSTLINK_REQUIRE_NETWORK();
    uint8_t mac[6];
    WiFi.macAddress(mac);
    char expected[16];
    snprintf(expected, sizeof(expected), "esp-%02x%02x%02x", mac[3], mac[4], mac[5]);
    TEST_ASSERT_EQUAL_STRING(expected, esp.hostname().c_str());
    TEST_ASSERT_EQUAL_STRING(expected, WiFi.STA.getHostname());
}

void test_static_ip_saved_network_gets_its_address()
{
    HOSTLINK_REQUIRE_NETWORK();
    // Below the range the rig's access point hands out (10.42.0.10 and up).
    espmgr::SavedNetwork network;
    network.ssid = hostlink::testSsid;
    network.password = hostlink::testPassword;
    network.dhcp = false;
    network.staticIp = {espmgr::Ipv4Address(10, 42, 0, 5), espmgr::Ipv4Address(10, 42, 0, 1),
                        espmgr::Ipv4Address(255, 255, 255, 0), espmgr::Ipv4Address(10, 42, 0, 1),
                        espmgr::Ipv4Address()};
    TEST_ASSERT_TRUE(esp.networks().save(network));
    TEST_ASSERT_TRUE_MESSAGE(reconnect(), "not reconnected within 30 s");
    TEST_ASSERT_EQUAL_STRING("10.42.0.5", connected.ip.toString().c_str());
    TEST_ASSERT_EQUAL_STRING("10.42.0.5", WiFi.localIP().toString().c_str());
    TEST_ASSERT_EQUAL_STRING("10.42.0.1", WiFi.gatewayIP().toString().c_str());
}

void test_back_to_dhcp_gets_a_leased_address()
{
    HOSTLINK_REQUIRE_NETWORK();
    TEST_ASSERT_TRUE(esp.networks().save(hostlink::testSsid, hostlink::testPassword));
    TEST_ASSERT_TRUE_MESSAGE(reconnect(), "not reconnected within 30 s");
    TEST_ASSERT_NOT_EQUAL(5, connected.ip[3]);
    TEST_ASSERT_EQUAL_UINT8(10, connected.ip[0]);
    TEST_ASSERT_EQUAL_UINT8(42, connected.ip[1]);
}

void test_status_matches_the_hardware()
{
    HOSTLINK_REQUIRE_NETWORK();
    esp.setFirmwareVersion("hw-test");
    const espmgr::DeviceStatus status = esp.status();
    TEST_ASSERT_EQUAL_STRING("Connected", name(status.connection));
    TEST_ASSERT_EQUAL_STRING(hostlink::testSsid.c_str(), status.ssid.c_str());
    TEST_ASSERT_EQUAL_STRING(WiFi.localIP().toString().c_str(), status.ip.toString().c_str());
    TEST_ASSERT_EQUAL_STRING(WiFi.gatewayIP().toString().c_str(),
                             status.gateway.toString().c_str());
    // The Pi's access point is the test network's DNS server too.
    TEST_ASSERT_EQUAL_STRING(WiFi.dnsIP(0).toString().c_str(), status.dns.toString().c_str());
    TEST_ASSERT_EQUAL_STRING("10.42.0.1", status.dns.toString().c_str());
    // The host resets the board after flashing it: through EN on an ESP32 (which reports
    // power-on), over USB on an ESP32-S3.
    const espmgr::ResetReason reset = status.resetReason;
    TEST_ASSERT_TRUE_MESSAGE(reset == espmgr::ResetReason::PowerOn ||
                                 reset == espmgr::ResetReason::External,
                             espmgr::toString(reset));
    TEST_ASSERT_INT_WITHIN(15, WiFi.RSSI(), status.rssi);
    TEST_ASSERT_EQUAL_UINT8(WiFi.channel(), status.channel);
    String mac = WiFi.macAddress();
    mac.toLowerCase();
    TEST_ASSERT_EQUAL_STRING(mac.c_str(), status.mac.c_str());
    TEST_ASSERT_UINT32_WITHIN(1000, millis(), static_cast<uint32_t>(status.uptimeMs));
    TEST_ASSERT_UINT32_WITHIN(20000, ESP.getFreeHeap(), status.freeHeap);
    TEST_ASSERT_EQUAL_STRING(ESP.getChipModel(),
                             status.chip.substr(0, status.chip.find(" rev")).c_str());
    TEST_ASSERT_EQUAL_STRING("hw-test", status.firmwareVersion.c_str());
    TEST_ASSERT_EQUAL_STRING(ESPMGR_VERSION, status.libraryVersion.c_str());
}

// Calls process() until the portal is in `state`, for at most 10 s.
bool waitForPortal(PortalState state)
{
    const uint32_t start = millis();
    while (esp.portalState() != state && millis() - start < 10000)
    {
        esp.process();
        delay(5);
    }
    return esp.portalState() == state;
}

wifi_auth_mode_t accessPointAuthMode()
{
    wifi_config_t config{};
    esp_wifi_get_config(WIFI_IF_AP, &config);
    return config.ap.authmode;
}

void test_network_time_syncs_through_the_rig()
{
    esp.ntp().setTimezone("CET-1CEST,M3.5.0,M10.5.0/3");
    esp.ntp().enable();
    const uint32_t start = millis();
    while (!esp.ntp().synchronised() && millis() - start < 30000)
    {
        esp.process();
        delay(10);
    }
    TEST_ASSERT_TRUE_MESSAGE(esp.ntp().synchronised(), "no time sync within 30 s");
    Serial.printf("synced in %lu ms with %s: %s\n", static_cast<unsigned long>(millis() - start),
                  esp.ntp().server().c_str(), esp.ntp().localTime().c_str());
    TEST_ASSERT_EQUAL_UINT(1, timeSyncs.size());
    TEST_ASSERT_TRUE(timeSyncs[0].first);
    // Later than 2026-01-01, and the C library's own clock agrees.
    TEST_ASSERT_TRUE(esp.ntp().lastSync() > 1767225600);
    const int64_t drift = static_cast<int64_t>(time(nullptr)) - esp.ntp().lastSync();
    TEST_ASSERT_TRUE(drift >= 0 && drift <= 5);
    // Amsterdam is one or two hours ahead of UTC, and localtime_r() knows it.
    const std::string local = esp.status().time.localTime;
    TEST_ASSERT_TRUE_MESSAGE(local.size() == 25 && (local.compare(19, 6, "+01:00") == 0 ||
                                                    local.compare(19, 6, "+02:00") == 0),
                             local.c_str());
    const time_t now = time(nullptr);
    struct tm parts;
    localtime_r(&now, &parts);
    TEST_ASSERT_TRUE(parts.tm_year + 1900 >= 2026);
    TEST_ASSERT_TRUE(esp.ntp().sync());
    esp.ntp().disable();
}

void test_portal_opens_next_to_the_connection_on_its_channel()
{
    HOSTLINK_REQUIRE_NETWORK();
    esp.startPortal();
    TEST_ASSERT_TRUE_MESSAGE(waitForPortal(PortalState::Active), "portal didn't open in 10 s");
    TEST_ASSERT_EQUAL(WIFI_AP_STA, WiFi.getMode());
    TEST_ASSERT_EQUAL_STRING(esp.hostname().c_str(), WiFi.softAPSSID().c_str());
    TEST_ASSERT_EQUAL_STRING(esp.hostname().c_str(), portalSsid.c_str());
    TEST_ASSERT_EQUAL_STRING("192.168.4.1", WiFi.softAPIP().toString().c_str());
    TEST_ASSERT_EQUAL(WIFI_AUTH_OPEN, accessPointAuthMode());
    TEST_ASSERT_EQUAL_UINT8(connected.channel, WiFi.channel());
    TEST_ASSERT_EQUAL_STRING("Connected", name(esp.state()));
}

void test_portal_refuses_requests_from_the_test_network()
{
    HOSTLINK_REQUIRE_NETWORK();
    TEST_ASSERT_EQUAL(PortalState::Active, esp.portalState());
    Serial.printf("ESPMGR-HW PORTAL %s\n", WiFi.localIP().toString().c_str());
    std::string answer;
    const uint32_t start = millis();
    while (millis() - start < 30000)
    {
        esp.process();
        if (Serial.available() > 0 && hostlink::readLine(answer, 1000) &&
            answer.rfind("PORTAL DONE ", 0) == 0)
        {
            break;
        }
        delay(2);
    }
    TEST_ASSERT_TRUE_MESSAGE(answer.rfind("PORTAL DONE ", 0) == 0, "no answer from the host");
    TEST_ASSERT_EQUAL_STRING("ok", answer.substr(12).c_str());
}

void test_stop_portal_closes_the_access_point()
{
    HOSTLINK_REQUIRE_NETWORK();
    esp.stopPortal();
    TEST_ASSERT_TRUE(waitForPortal(PortalState::Off));
    TEST_ASSERT_EQUAL(WIFI_STA, WiFi.getMode());
    TEST_ASSERT_EQUAL_STRING("Connected", name(esp.state()));
}

void test_portal_password_makes_the_access_point_wpa2()
{
    HOSTLINK_REQUIRE_NETWORK();
    TEST_ASSERT_TRUE(esp.portal().setPassword("hw-portal-pw"));
    esp.startPortal();
    TEST_ASSERT_TRUE(waitForPortal(PortalState::Active));
    TEST_ASSERT_NOT_EQUAL(WIFI_AUTH_OPEN, accessPointAuthMode());
    esp.stopPortal();
    TEST_ASSERT_TRUE(waitForPortal(PortalState::Off));
    TEST_ASSERT_TRUE(esp.portal().setPassword(""));
}

void test_management_interface_logs_the_host_in()
{
    HOSTLINK_REQUIRE_NETWORK();
    TEST_ASSERT_TRUE(esp.management().setPassword(kManagementPassword));
    // The next process() starts it, since the station is connected.
    esp.process();
    TEST_ASSERT_TRUE(esp.management().active());

    Serial.printf("ESPMGR-HW MGMT %s %s\n", WiFi.localIP().toString().c_str(),
                  esp.hostname().c_str());
    std::string answer;
    const uint32_t start = millis();
    while (millis() - start < 30000)
    {
        esp.process();
        if (Serial.available() > 0 && hostlink::readLine(answer, 1000) &&
            answer.rfind("MGMT DONE ", 0) == 0)
        {
            break;
        }
        delay(2);
    }
    TEST_ASSERT_TRUE_MESSAGE(answer.rfind("MGMT DONE ", 0) == 0, "no answer from the host");
    TEST_ASSERT_EQUAL_STRING("ok", answer.substr(10).c_str());
}

// The host saved the test network again with a static address through the Management Interface
// in the previous test (US13.2.1, US13.2.2).
void test_static_address_from_the_management_interface()
{
    HOSTLINK_REQUIRE_NETWORK();
    const espmgr::SavedNetwork network = esp.networks().list()[0];
    TEST_ASSERT_EQUAL_STRING(hostlink::testSsid.c_str(), network.ssid.c_str());
    TEST_ASSERT_FALSE_MESSAGE(network.dhcp, "the host didn't save a static address");
    TEST_ASSERT_EQUAL_STRING("10.42.0.5", network.staticIp.ip.toString().c_str());
    TEST_ASSERT_TRUE_MESSAGE(reconnect(), "not reconnected within 30 s");
    TEST_ASSERT_EQUAL_STRING("10.42.0.5", WiFi.localIP().toString().c_str());

    TEST_ASSERT_TRUE(esp.networks().save(hostlink::testSsid, hostlink::testPassword));
    TEST_ASSERT_TRUE_MESSAGE(reconnect(), "not reconnected within 30 s");
    TEST_ASSERT_NOT_EQUAL(5, WiFi.localIP()[3]);
}

// Keeps calling process() until connected to `ssid`, for at most `timeoutMs`.
bool waitForConnectionTo(const std::string& ssid, uint32_t timeoutMs)
{
    const uint32_t start = millis();
    while (millis() - start < timeoutMs)
    {
        esp.process();
        if (esp.state() == ConnectionState::Connected && ssid == WiFi.SSID().c_str())
        {
            return true;
        }
        delay(10);
    }
    return false;
}

const char* kindName(Seen::Kind kind)
{
    switch (kind)
    {
    case Seen::Kind::State:
        return "state";
    case Seen::Kind::Connected:
        return "connected";
    case Seen::Kind::Disconnected:
        return "disconnected";
    case Seen::Kind::ConnectFailed:
        return "connect-failed";
    }
    return "?";
}

// Prints what the listeners reported from `from` on.
void printSeen(size_t from)
{
    for (size_t i = from; i < seen.size(); ++i)
    {
        const Seen& s = seen[i];
        Serial.printf("seen %lu ms %s %s %s %s\n", static_cast<unsigned long>(s.ms),
                      kindName(s.kind), s.kind == Seen::Kind::State ? name(s.to) : "",
                      s.ssid.c_str(), espmgr::failureCode(s.reason));
    }
}

// The index of the first report from `from` on of `kind` (and `ssid`, if not empty), or
// seen.size().
size_t findSeen(size_t from, Seen::Kind kind, const std::string& ssid = "")
{
    for (size_t i = from; i < seen.size(); ++i)
    {
        if (seen[i].kind == kind && (ssid.empty() || seen[i].ssid == ssid))
        {
            return i;
        }
    }
    return seen.size();
}

size_t countSeen(size_t from, Seen::Kind kind)
{
    size_t n = 0;
    for (size_t i = from; i < seen.size(); ++i)
    {
        n += seen[i].kind == kind ? 1 : 0;
    }
    return n;
}

void test_moves_between_two_saved_networks()
{
    HOSTLINK_REQUIRE_SECOND_NETWORK();
    const size_t mark = seen.size();
    TEST_ASSERT_TRUE(esp.setRetryDelays(1000, 4000));
    TEST_ASSERT_TRUE(esp.networks().save(hostlink::testSsidB, hostlink::testPassword));
    TEST_ASSERT_EQUAL(2, esp.networks().count());
    TEST_ASSERT_EQUAL_STRING(hostlink::testSsidB.c_str(), esp.networks().list()[0].ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("Connected", name(esp.state()));

    const auto idle = [] { esp.process(); };
    const std::string toB = hostlink::ask("ESPMGR-HW SWITCH b", "SWITCH DONE ", 30000, idle);
    const bool movedToB = toB == "ok" && waitForConnectionTo(hostlink::testSsidB, 60000);
    // Back to the first name before any check can end the test, so the next tests have it.
    const std::string toA = hostlink::ask("ESPMGR-HW SWITCH a", "SWITCH DONE ", 30000, idle);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("ok", toB.c_str(), "the host didn't switch to b");
    TEST_ASSERT_TRUE_MESSAGE(movedToB, "didn't move to the second network within 60 s");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("ok", toA.c_str(), "the host didn't switch back to a");
    TEST_ASSERT_TRUE_MESSAGE(waitForConnectionTo(hostlink::testSsid, 60000),
                             "didn't move back to the first network within 60 s");

    TEST_ASSERT_TRUE(esp.networks().remove(hostlink::testSsidB));
    TEST_ASSERT_TRUE(esp.setRetryDelays(espmgr::WifiConnection::kDefaultMinRetryDelayMs,
                                        espmgr::WifiConnection::kDefaultMaxRetryDelayMs));

    // The listeners heard it in this order: the first network lost, the second joined, the first
    // joined again.
    printSeen(mark);
    const size_t lost = findSeen(mark, Seen::Kind::Disconnected);
    TEST_ASSERT_TRUE_MESSAGE(lost < seen.size(), "no onDisconnected");
    TEST_ASSERT_TRUE_MESSAGE(seen[lost].reason != FailureReason::None,
                             "onDisconnected without a reason");
    const size_t joinedB = findSeen(lost, Seen::Kind::Connected, hostlink::testSsidB);
    TEST_ASSERT_TRUE_MESSAGE(joinedB < seen.size(), "no onConnected for the second network");
    TEST_ASSERT_TRUE_MESSAGE(findSeen(joinedB, Seen::Kind::Connected, hostlink::testSsid) <
                                 seen.size(),
                             "no onConnected for the first network after the second");
    TEST_ASSERT_EQUAL(Seen::Kind::Connected, seen.back().kind);
}

// The Connection History after the real connects and the switch above (F10.3).
void test_connection_history_records_the_moves()
{
    HOSTLINK_REQUIRE_SECOND_NETWORK();
    using Kind = espmgr::ConnectionEvent::Kind;
    const std::vector<espmgr::ConnectionEvent> entries = esp.connectionHistory().entries();
    for (const auto& e : entries)
    {
        Serial.printf("history %lu ms %s %s %s %d\n", static_cast<unsigned long>(e.uptimeMs),
                      espmgr::toString(e.kind), e.ssid.c_str(), espmgr::failureCode(e.reason),
                      e.rssi);
    }
    TEST_ASSERT_FALSE(entries.empty());
    TEST_ASSERT_EQUAL(Kind::Started, entries.front().kind);

    // Joined the first network, lost it when the access point switched to b, joined b, and is
    // back on the first network.
    size_t lostFirst = entries.size();
    size_t joinedB = entries.size();
    for (size_t i = 0; i < entries.size(); ++i)
    {
        const auto& e = entries[i];
        if (e.kind == Kind::Disconnected && e.ssid == hostlink::testSsid &&
            e.reason != espmgr::FailureReason::None && lostFirst == entries.size())
        {
            lostFirst = i;
        }
        if (e.kind == Kind::Connected && e.ssid == hostlink::testSsidB && joinedB == entries.size())
        {
            joinedB = i;
            TEST_ASSERT_LESS_THAN_INT8(0, e.rssi);
            TEST_ASSERT_NOT_EQUAL(0, e.channel);
        }
        if (i > 0)
        {
            TEST_ASSERT_TRUE(entries[i - 1].uptimeMs <= e.uptimeMs);
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(lostFirst < entries.size(), "no lost connection to the first network");
    TEST_ASSERT_TRUE_MESSAGE(joinedB < entries.size(), "no connect to the second network");
    TEST_ASSERT_TRUE(lostFirst < joinedB);
    TEST_ASSERT_EQUAL(Kind::Connected, entries.back().kind);
    TEST_ASSERT_EQUAL_STRING(hostlink::testSsid.c_str(), entries.back().ssid.c_str());
    TEST_ASSERT_TRUE(entries.back().uptimeMs <= millis());
}

// Keeps calling process() for `ms`.
void processFor(uint32_t ms)
{
    const uint32_t start = millis();
    while (millis() - start < ms)
    {
        esp.process();
        delay(10);
    }
}

// The test network goes away for a while: the rig switches its access point to the second name,
// which isn't saved here. The device loses the connection, goes Waiting and retries with growing
// delays (1 s, 2 s, 4 s with setRetryDelays(1000, 4000)), never joins the unsaved network, and
// connects again once the test network is back (US01.2.1-3, #56). The listeners and the
// Connection History report the same.
void test_lost_network_backs_off_and_reconnects()
{
    HOSTLINK_REQUIRE_SECOND_NETWORK();
    TEST_ASSERT_EQUAL_UINT32(1, esp.networks().count());
    TEST_ASSERT_EQUAL_STRING("Connected", name(esp.state()));
    TEST_ASSERT_TRUE(esp.setRetryDelays(1000, 4000));
    const size_t mark = seen.size();

    const auto idle = [] { esp.process(); };
    const std::string off = hostlink::ask("ESPMGR-HW SWITCH b", "SWITCH DONE ", 30000, idle);
    // Three failed attempts give the three delays to check.
    const uint32_t start = millis();
    while (off == "ok" && countSeen(mark, Seen::Kind::ConnectFailed) < 3 &&
           millis() - start < 90000)
    {
        esp.process();
        delay(10);
    }
    const size_t failures = countSeen(mark, Seen::Kind::ConnectFailed);
    const bool joinedWhileOff = findSeen(mark, Seen::Kind::Connected) < seen.size();
    const size_t backMark = seen.size();
    // Back to the first name before any check can end the test, so the next tests have it.
    const std::string on = hostlink::ask("ESPMGR-HW SWITCH a", "SWITCH DONE ", 30000, idle);
    const bool back = on == "ok" && waitForConnectionTo(hostlink::testSsid, 60000);
    TEST_ASSERT_TRUE(esp.setRetryDelays(espmgr::WifiConnection::kDefaultMinRetryDelayMs,
                                        espmgr::WifiConnection::kDefaultMaxRetryDelayMs));
    printSeen(mark);

    TEST_ASSERT_EQUAL_STRING_MESSAGE("ok", off.c_str(), "the host didn't switch to b");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("ok", on.c_str(), "the host didn't switch back to a");
    TEST_ASSERT_TRUE_MESSAGE(back, "didn't reconnect within 60 s of the network coming back");
    TEST_ASSERT_FALSE_MESSAGE(joinedWhileOff, "connected while the test network was off");
    TEST_ASSERT_TRUE_MESSAGE(failures >= 3, "fewer than 3 failed attempts in 90 s");

    // Lost first, with a reason, then each failure for the test network with a reason.
    const size_t lost = findSeen(mark, Seen::Kind::Disconnected);
    TEST_ASSERT_TRUE_MESSAGE(lost < seen.size(), "no onDisconnected");
    TEST_ASSERT_TRUE(seen[lost].reason != FailureReason::None);
    TEST_ASSERT_TRUE(lost < findSeen(mark, Seen::Kind::ConnectFailed));
    for (size_t i = mark; i < seen.size(); ++i)
    {
        if (seen[i].kind == Seen::Kind::ConnectFailed)
        {
            TEST_ASSERT_EQUAL_STRING(hostlink::testSsid.c_str(), seen[i].ssid.c_str());
            TEST_ASSERT_TRUE(seen[i].reason != FailureReason::None);
        }
    }
    TEST_ASSERT_TRUE(findSeen(backMark, Seen::Kind::Connected, hostlink::testSsid) < seen.size());
    TEST_ASSERT_EQUAL_STRING("Connected", name(esp.state()));
    TEST_ASSERT_TRUE(esp.lastFailure() != FailureReason::None);

    // Each wait, from Waiting to Connecting, is 75-100 % of its base delay. The listeners run at
    // the end of the process() call that changed the state, so allow a little either way.
    const uint32_t bases[] = {1000, 2000, 4000};
    size_t checked = 0;
    uint32_t waitingSince = 0;
    for (size_t i = mark; i < backMark && checked < 3; ++i)
    {
        if (seen[i].kind != Seen::Kind::State)
        {
            continue;
        }
        if (seen[i].to == ConnectionState::Waiting)
        {
            waitingSince = seen[i].ms;
        }
        else if (seen[i].to == ConnectionState::Connecting && waitingSince != 0)
        {
            const uint32_t waited = seen[i].ms - waitingSince;
            const uint32_t base = bases[checked];
            Serial.printf("wait %u: %lu ms (base %lu)\n", static_cast<unsigned>(checked + 1),
                          static_cast<unsigned long>(waited), static_cast<unsigned long>(base));
            TEST_ASSERT_GREATER_OR_EQUAL_UINT32(base * 3 / 4 - 50, waited);
            TEST_ASSERT_LESS_OR_EQUAL_UINT32(base + 250, waited);
            ++checked;
            waitingSince = 0;
        }
    }
    TEST_ASSERT_EQUAL_MESSAGE(3, checked, "fewer than 3 waits before the network came back");

    // The Connection History ends with the same story: lost, the failed attempts, connected.
    using Kind = espmgr::ConnectionEvent::Kind;
    const std::vector<espmgr::ConnectionEvent> entries = esp.connectionHistory().entries();
    TEST_ASSERT_TRUE(entries.size() >= failures + 2);
    size_t i = entries.size() - 1;
    TEST_ASSERT_EQUAL(Kind::Connected, entries[i].kind);
    TEST_ASSERT_EQUAL_STRING(hostlink::testSsid.c_str(), entries[i].ssid.c_str());
    size_t failedInHistory = 0;
    while (i > 0 && entries[i - 1].kind == Kind::ConnectFailed)
    {
        --i;
        ++failedInHistory;
        TEST_ASSERT_EQUAL_STRING(hostlink::testSsid.c_str(), entries[i].ssid.c_str());
        TEST_ASSERT_TRUE(entries[i].reason != FailureReason::None);
    }
    TEST_ASSERT_EQUAL_UINT32(countSeen(mark, Seen::Kind::ConnectFailed), failedInHistory);
    TEST_ASSERT_TRUE(i > 0);
    TEST_ASSERT_EQUAL(Kind::Disconnected, entries[i - 1].kind);
    TEST_ASSERT_EQUAL_STRING(hostlink::testSsid.c_str(), entries[i - 1].ssid.c_str());
    TEST_ASSERT_TRUE(entries[i - 1].reason != FailureReason::None);
}

// esp.disconnect() leaves the network and stays Idle, without retrying, until esp.reconnect().
void test_disconnect_stays_off_until_reconnect()
{
    HOSTLINK_REQUIRE_NETWORK();
    TEST_ASSERT_EQUAL_STRING("Connected", name(esp.state()));
    const size_t mark = seen.size();

    esp.disconnect();
    processFor(10000);
    printSeen(mark);
    TEST_ASSERT_EQUAL_STRING("Idle", name(esp.state()));
    TEST_ASSERT_NOT_EQUAL(WL_CONNECTED, WiFi.status());
    TEST_ASSERT_EQUAL_UINT32(1, countSeen(mark, Seen::Kind::Disconnected));
    TEST_ASSERT_TRUE(seen[findSeen(mark, Seen::Kind::Disconnected)].reason == FailureReason::None);
    TEST_ASSERT_EQUAL_UINT32(0, countSeen(mark, Seen::Kind::ConnectFailed));
    TEST_ASSERT_EQUAL_UINT32(1, countSeen(mark, Seen::Kind::State));
    const uint32_t start = millis();
    TEST_ASSERT_FALSE(esp.waitForConnection(5000));
    TEST_ASSERT_LESS_THAN_UINT32(100, millis() - start);

    esp.reconnect();
    TEST_ASSERT_TRUE_MESSAGE(waitForConnectionTo(hostlink::testSsid, 30000),
                             "not reconnected within 30 s of reconnect()");
}

void test_network_reset_leaves_and_opens_the_portal()
{
    HOSTLINK_REQUIRE_NETWORK();
    TEST_ASSERT_TRUE(esp.networkReset());
    TEST_ASSERT_EQUAL_UINT32(0, esp.networks().count());
    TEST_ASSERT_EQUAL_STRING("Idle", name(esp.state()));
    TEST_ASSERT_TRUE_MESSAGE(waitForPortal(PortalState::Active), "portal didn't open in 10 s");
    TEST_ASSERT_NOT_EQUAL(WL_CONNECTED, WiFi.status());
    TEST_ASSERT_EQUAL_STRING("Idle", name(esp.state()));
    esp.stopPortal();
    TEST_ASSERT_TRUE(waitForPortal(PortalState::Off));
}

void setup()
{
    Serial.begin(115200);
    hostlink::askForNetwork(10000);
    hostlink::startWifiEventLog();

    clearManagementPassword();
    esp.management().enable();
    // Checked by the host in test_management_interface_logs_the_host_in.
    static const uint8_t kLogo[] = "<svg xmlns=\"http://www.w3.org/2000/svg\"/>";
    esp.ui().setTitle("EspManager rig");
    esp.ui().setLogo(kLogo, sizeof(kLogo) - 1, "image/svg+xml");
    esp.ui().setTheme(espmgr::Theme::Dark);
    esp.ui().setCss(":root { --accent: #0f766e; }");
    // Room for every event of this run, so Started is still first at the end.
    esp.connectionHistory().setCapacity(espmgr::ConnectionHistory::kMaxCapacity);
    esp.setLogLevel(LogLevel::Info);
    esp.onConnectionStateChanged(
        [](ConnectionState from, ConnectionState to)
        {
            events.push_back(std::string(name(from)) + ">" + name(to));
            seen.push_back({Seen::Kind::State, millis(), to, "", FailureReason::None});
        });
    esp.onConnected(
        [](const ConnectedInfo& info)
        {
            connected = info;
            seen.push_back({Seen::Kind::Connected, millis(), ConnectionState::Connected, info.ssid,
                            FailureReason::None});
        });
    esp.onDisconnected(
        [](FailureReason reason)
        {
            seen.push_back({Seen::Kind::Disconnected, millis(), ConnectionState::Idle, "", reason});
        });
    esp.onPortalStarted([](const std::string& ssid) { portalSsid = ssid; });
    esp.onTimeSynced([](const espmgr::TimeSyncInfo& info) { timeSyncs.push_back(info); });
    esp.onConnectFailed(
        [](const std::string& ssid, FailureReason reason)
        {
            Serial.printf("connect failed, reason %d\n", static_cast<int>(reason));
            seen.push_back(
                {Seen::Kind::ConnectFailed, millis(), ConnectionState::Waiting, ssid, reason});
        });

    UNITY_BEGIN();
    RUN_TEST(test_saved_network_is_stored);
    RUN_TEST(test_begin_returns_at_once_and_stays_idle);
    RUN_TEST(test_wait_for_connection_connects_to_the_saved_network);
    RUN_TEST(test_each_process_call_is_short);
    RUN_TEST(test_hostname_reaches_the_wifi_stack);
    RUN_TEST(test_static_ip_saved_network_gets_its_address);
    RUN_TEST(test_back_to_dhcp_gets_a_leased_address);
    RUN_TEST(test_status_matches_the_hardware);
    RUN_TEST(test_network_time_syncs_through_the_rig);
    RUN_TEST(test_portal_opens_next_to_the_connection_on_its_channel);
    RUN_TEST(test_portal_refuses_requests_from_the_test_network);
    RUN_TEST(test_stop_portal_closes_the_access_point);
    RUN_TEST(test_portal_password_makes_the_access_point_wpa2);
    RUN_TEST(test_management_interface_logs_the_host_in);
    RUN_TEST(test_static_address_from_the_management_interface);
    RUN_TEST(test_moves_between_two_saved_networks);
    RUN_TEST(test_connection_history_records_the_moves);
    RUN_TEST(test_lost_network_backs_off_and_reconnects);
    RUN_TEST(test_disconnect_stays_off_until_reconnect);
    RUN_TEST(test_network_reset_leaves_and_opens_the_portal);
    hostlink::printWifiEvents();
    UNITY_END();
    clearManagementPassword();

    // Leave the test network properly before the next test is flashed. A board that is just
    // reset stays listed at the Pi's access point, which then refuses its next attempts for a
    // while. The Network Reset has left already; this makes sure, whatever test failed.
    WiFi.disconnect();
    delay(500);
}

void loop()
{
}
