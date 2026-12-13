#pragma once

#include "EspManagerVersion.h"
#include "core/Branding.h"
#include "core/ConnectionHistory.h"
#include "core/DeviceName.h"
#include "core/DeviceStatus.h"
#include "core/Events.h"
#include "core/Logger.h"
#include "core/ManagementInterface.h"
#include "core/NetworkScanner.h"
#include "core/NetworkTime.h"
#include "core/Platform.h"
#include "core/ProvisioningPortal.h"
#include "core/SavedNetworkStore.h"
#include "core/SavedNetworks.h"
#include "core/SavedNetworksApi.h"
#include "core/Settings.h"
#include "core/SettingsApi.h"
#include "core/StringArg.h"
#include "core/UpdateManager.h"
#include "core/WebRoutes.h"
#include "core/WifiConnection.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace espmgr
{

class Esp32Platform;
struct EspManagerTestAccess;

// The library's single entry point: call begin() from setup() and process() from loop().
class EspManager
{
public:
    // Uses the ESP32's own Wi-Fi, NVS storage and web server.
    EspManager();
    // Uses the given hardware instead; meant for tests. `platform` must outlive this object.
    explicit EspManager(Platform& platform);

    EspManager(const EspManager&) = delete;
    EspManager& operator=(const EspManager&) = delete;

    // Loads the Saved Networks and returns immediately; connecting happens in process().
    void begin();

    // Handles pending work without blocking. Call it on every loop().
    void process();

    // Optional: blocks, calling process() itself, until connected or `timeoutMs` has passed.
    // Returns true if connected. Returns false at once if begin() wasn't called, there's no
    // Saved Network or disconnect() holds the connection. Listeners are called as usual while it
    // waits (US01.1.2).
    bool waitForConnection(uint32_t timeoutMs);

    // How much the library logs; off by default. For example
    // `esp.setLogLevel(espmgr::LogLevel::Debug);`. Lines go to Serial (call Serial.begin()
    // first) or to the handler set with setLogHandler().
    void setLogLevel(LogLevel level);

    // Sends every log line to `handler` instead of Serial; nullptr goes back to Serial
    // (US10.1.2). It doesn't change the level: nothing is logged until setLogLevel(). The handler
    // is called at once from whichever call logged, gets an espmgr::LogEntry whose strings are
    // valid only during the call, and must not call back into EspManager. Passwords are never
    // logged, so they never reach it.
    void setLogHandler(LogHandler handler);

    // Everything the status pages show: connection, SSID, IP address, signal, hostname, MAC,
    // uptime, free heap, chip and versions (US11.2.4). Never a password.
    DeviceStatus status() const;

    // Your sketch's version, shown on the status pages, such as "1.4.2". Empty by default.
    void setFirmwareVersion(const StringArg& version);

    // Where the Wi-Fi connection stands: Idle, Connecting, Connected or Waiting (to retry).
    ConnectionState state() const;

    // Why the last connection attempt failed or the connection was lost (None until then), for
    // example to show it to the Owner. espmgr::toString() gives a short English text.
    FailureReason lastFailure() const;

    // Leaves the network and stays Idle, without retrying, until reconnect(), for example to save
    // power between measurements. onDisconnected(None) follows if the device was connected. The
    // Saved Networks stay, saving one doesn't connect, and setOpenAfterFailingFor() doesn't count
    // the time; a network the Owner sets up in the Provisioning Portal ends it. Not stored: after
    // a restart the device connects as usual.
    void disconnect();
    // Connects to the Saved Networks again after disconnect(), from the next process().
    void reconnect();

    // How long to wait before retrying after a failure: `minMs` after the first, doubling after
    // each further failure in a row up to `maxMs`, with some random variation below it. The
    // defaults are 1 s and 5 min. Returns false, changing nothing, unless 0 < minMs <= maxMs.
    bool setRetryDelays(uint32_t minMs, uint32_t maxMs);

    // The name the device gives the router (DHCP) and the network. Defaults to
    // "<prefix>-<last 6 hex digits of the MAC>", such as "esp-abcdef". Call these before begin();
    // a change later reaches the router with the next connection.
    std::string hostname() const;
    // Uses `hostname` instead of the default. It must be 1 to 31 letters, digits and hyphens, not
    // starting or ending with a hyphen; returns false, changing nothing, otherwise.
    bool setHostname(const StringArg& hostname);
    // Changes the default name's prefix ("esp"), which the Provisioning Portal's network name
    // will use too. Returns false, changing nothing, if the resulting name isn't valid.
    bool setNamePrefix(const StringArg& prefix);

    // Opens the Provisioning Portal, also when there are Saved Networks, for example from the
    // Developer's own button. It opens by itself only when there's no Saved Network. Returns at
    // once; onPortalStarted reports when the access point is up. Settings are on portal().
    void startPortal();
    // Closes the Provisioning Portal.
    void stopPortal();
    // Off or Active.
    PortalState portalState() const;
    // The Provisioning Portal's settings, for example `esp.portal().setPassword("12345678");`.
    ProvisioningPortal& portal();

    // --- Resets (EP09) ---

    // Network Reset: forgets every Saved Network and leaves the network, keeping everything
    // else. The Provisioning Portal then opens, as on a new device. Returns false if the Saved
    // Networks couldn't be erased.
    bool networkReset();

    // Settings Reset: returns every Setting to its default, keeping the Saved Networks. Listeners
    // of onSettingChanged hear about the ones that changed. Returns false, changing nothing, if
    // the stored values couldn't be erased.
    bool settingsReset();

    // Factory Reset: erases everything stored on the device (all of NVS, so the sketch's own
    // Preferences too) and restarts it, so it starts as if new. Returns false if erasing failed;
    // it restarts anyway.
    bool factoryReset();

    // Restarts the device, from process() a moment later, so a pending answer still goes out.
    void restart();

    // The Management Interface, off by default: `esp.management().enable();` before begin()
    // turns it on, and the Owner chooses its password in the Provisioning Portal.
    ManagementInterface& management();

    // Scans for networks without blocking: startScan() returns at once (false if no scan could
    // be started), scanComplete() turns true when it's done, and scanResults() then lists what
    // was found, cleaned up as in the Provisioning Portal: hidden networks left out, each SSID
    // once at its strongest, networks below esp.portal().setMinSignal() dropped, strongest
    // first. The device's own connection attempts share these scans.
    bool startScan();
    bool scanComplete() const;
    std::vector<ScanResult> scanResults() const;

    // The Connection History (F10.3): the most recent connection events, oldest first, from
    // `esp.connectionHistory().entries()`. 20 are kept by default; change it before begin() with
    // `esp.connectionHistory().setCapacity(n)`, 0 to 50. Kept in RAM, so a restart clears it.
    ConnectionHistory& connectionHistory();

    // The Branding of the web pages (EP15): a title, logo, theme and CSS for the Provisioning
    // Portal and the Management Interface, for example `esp.ui().setTitle("Acme Thermostat");`.
    // May be called at any time.
    Branding& ui();

    // Network Time (EP18), off by default: `esp.ntp().enable();` syncs the clock from NTP servers
    // once the station is connected, and `esp.ntp().setTimezone("CET-1CEST,M3.5.0,M10.5.0/3");`
    // sets local time. Then the C library's time() and localtime_r() give the real time.
    NetworkTime& ntp();

    // Firmware updates (EP17) from the Developer's Update Server, for example
    // `esp.updates().setServer("https://updates.example.com/thermostat/");` with
    // `esp.updates().setPublicKey(kPublicKey);`, then `esp.updates().setAutoCheck(true);` or
    // `esp.updates().check();`. Set it up before begin(). Sketches that never call this don't
    // carry the HTTPS and update code.
    UpdateManager& updates();

    // The Saved Networks, for example `esp.networks().save("Home", "password");`. A network
    // saved while Idle is connected to on the next process().
    SavedNetworks& networks();

    // The Settings your firmware declares, for the Owner to edit in the web pages. Declare them
    // before begin(), for example `auto& port = esp.settings().addNumber("port", "Port", 1883);`.
    Settings& settings();

    // Events. Each call adds a listener; any number can be added, and they can't be removed.
    // Listeners are only ever called from inside process(), after the change they report, so
    // they may call back into EspManager. Each returns *this, so calls can be chained.

    // The station connected and has an IP address (US12.1.1).
    EspManager& onConnected(std::function<void(const ConnectedInfo&)> listener);
    // An established connection was lost (US12.1.2).
    EspManager& onDisconnected(std::function<void(FailureReason)> listener);
    // A connection attempt to a Saved Network failed (US12.1.3).
    EspManager&
    onConnectFailed(std::function<void(const std::string& ssid, FailureReason)> listener);
    // The connection state changed (US07.2.2).
    EspManager& onConnectionStateChanged(
        std::function<void(ConnectionState from, ConnectionState to)> listener);
    // The Provisioning Portal started, with the SSID of its access point (US12.2.1).
    EspManager& onPortalStarted(std::function<void(const std::string& accessPointSsid)> listener);
    // The Provisioning Portal stopped.
    EspManager& onPortalStopped(std::function<void()> listener);
    // The Owner finished the Provisioning Portal and the device saved the network (US12.2.2).
    EspManager& onProvisioningCompleted(std::function<void(const std::string& ssid)> listener);
    // A Setting has a new value, from a web page, the sketch or a Settings Reset. Called once per
    // Setting that changed; not when values load at begin(), or when a value is saved unchanged.
    EspManager& onSettingChanged(std::function<void(const Setting&)> listener);
    // The Saved Networks changed: one was added, updated, removed or moved, from a web page or
    // the sketch, or a Network Reset or Factory Reset cleared them (US12.2.3). Read the new list
    // with networks(). Not called when they load at begin(), or for a change that leaves the
    // list as it was.
    EspManager& onNetworksChanged(std::function<void()> listener);
    // Network Time synchronised the clock; `first` is set for the first time since start-up
    // (US18.7.1, US18.7.3).
    EspManager& onTimeSynced(std::function<void(const TimeSyncInfo&)> listener);
    // Network Time got no answer from its servers within 30 s (US18.7.2). It keeps trying.
    EspManager& onTimeSyncFailed(std::function<void()> listener);
    // A check found a newer version; raised once per version (US17.10.1).
    EspManager& onUpdateAvailable(std::function<void(const UpdateInfo&)> listener);
    // A download started (US17.10.2).
    EspManager& onUpdateStarted(std::function<void(const UpdateInfo&)> listener);
    // Download progress, per whole percent, at most every 250 ms (US17.10.3).
    EspManager& onUpdateProgress(std::function<void(const UpdateProgress&)> listener);
    // The new firmware is installed; the device restarts in 2 s unless told not to (US17.10.4).
    EspManager& onUpdateCompleted(std::function<void(const UpdateInfo&)> listener);
    // A check or install failed, or new firmware was rolled back (US17.10.5).
    EspManager& onUpdateFailed(std::function<void(const UpdateError&)> listener);
    // A connection to the Update Server is about to open, for a check or a download. With a
    // listener, the check or download waits for the next process(), so the listener can first
    // pause the sketch's own TLS connections to free memory; the memory check comes after it.
    EspManager& onUpdateStarting(std::function<void(UpdateActivity)> listener);
    // The connection onUpdateStarting announced is closed, whatever the outcome; raised after
    // that outcome's own event (onUpdateAvailable, onUpdateFailed, onUpdateCompleted).
    EspManager& onUpdateEnded(std::function<void(UpdateActivity)> listener);

private:
    friend struct EspManagerTestAccess;

    // How long waitForConnection() pauses between process() calls.
    static constexpr uint32_t kWaitStepMs = 10;
    // restart() waits this long, so answers and log lines still go out.
    static constexpr uint32_t kRestartDelayMs = 500;

    explicit EspManager(std::shared_ptr<Esp32Platform> owned);
    // Used by the default constructor, which keeps the ESP32 hardware objects in `owned`.
    EspManager(std::shared_ptr<Esp32Platform> owned, Platform& platform);

    // Owns the ESP32 hardware objects when the default constructor made them.
    std::shared_ptr<Esp32Platform> ownedPlatform_;
    Platform& platform_;
    Logger log_{platform_.log, platform_.clock};
    Events events_{log_};
    ConnectionHistory history_{platform_.clock, log_};
    Settings settings_{platform_.storage, events_, log_};
    SavedNetworkStore store_{platform_.storage, log_};
    SavedNetworks networks_{store_, events_, log_};
    NetworkScanner scanner_{platform_.wifi, platform_.clock, log_};
    WifiConnection connection_{platform_.wifi, platform_.clock, scanner_, networks_, events_, log_};
    NetworkTime time_{platform_.time, platform_.clock, connection_, settings_, events_, log_};
    // Made by the first updates() call; only used through its virtual functions otherwise.
    std::unique_ptr<UpdateManager> updates_;
    WebRoutes routes_{platform_.wifi, platform_.http};
    SavedNetworksApi networksApi_{routes_, networks_, connection_, log_};
    SettingsApi settingsApi_{routes_, settings_, log_};
    Branding branding_{routes_, log_};
    ManagementInterface management_{routes_,
                                    networksApi_,
                                    settingsApi_,
                                    branding_,
                                    platform_.storage,
                                    platform_.clock,
                                    connection_,
                                    history_,
                                    log_,
                                    [this] { return hostname(); },
                                    [this] { return status(); },
                                    {[this] { restart(); }, [this] { networkReset(); },
                                     [this] { factoryReset(); }, [this] { return settingsReset(); },
                                     [this] { return time_.sync(); }}};
    ProvisioningPortal portal_{platform_.wifi,
                               routes_,
                               networksApi_,
                               settings_,
                               settingsApi_,
                               branding_,
                               platform_.clock,
                               scanner_,
                               networks_,
                               connection_,
                               management_,
                               events_,
                               log_,
                               [this] { return hostname(); },
                               [this] { return status(); }};
    std::string namePrefix_ = kDefaultNamePrefix;
    std::string hostname_;  // empty: the default name
    std::string firmwareVersion_;
    bool begun_ = false;
    bool restartPending_ = false;
    // startPortal() was called during an update; it opens once the update is done.
    bool portalAfterUpdate_ = false;
    uint64_t restartAtMs_ = 0;
};

}  // namespace espmgr

using espmgr::EspManager;
