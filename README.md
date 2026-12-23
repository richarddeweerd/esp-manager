# EspManager

EspManager is an Arduino library for ESP32 boards. It gets a device onto Wi-Fi, lets its Owner set it up from a phone, and keeps it connected, without ever blocking your `loop()`.

```cpp
#include <Arduino.h>  // needed in a .cpp file; an .ino gets it by itself
#include <EspManager.h>

EspManager esp;

void setup()
{
    esp.begin();    // returns at once
}

void loop()
{
    esp.process();  // does the work in small steps; never blocks
    // your own code
}
```

That's the whole [Basic example](examples/Basic). On a new board it opens a Wi-Fi access point with a setup page; once the Owner has picked a network there, the device joins it, and after every restart it reconnects by itself.

Version `1.2.0`. What changed in each release is in [CHANGELOG.md](CHANGELOG.md).

- [What it does](#what-it-does)
- [Terms](#terms)
- [Quick start](#quick-start)
- [Guide](#guide)
- [Examples](#examples)
- [Supported hardware](#supported-hardware)
- [Security notes](#security-notes)
- [Development](#development)

## What it does

- Connects to the Saved Networks by itself, in the Owner's order, and reconnects after a lost connection, waiting longer after each failure.
- Setup from a phone through a temporary access point and captive portal: pick a network from a scan or enter a hidden one. The device tests the network before it saves it.
- Up to 5 Saved Networks by default, each with DHCP or a static address.
- Your own settings on the web pages: text, passwords, numbers, checkboxes and selections, checked and stored in NVS for you.
- An optional, password-protected management page on the Owner's own network: the Saved Networks, the device's status, chosen settings, a restart and the resets.
- Events for connection and setup changes, always called from inside `process()`.
- Diagnostics: the library's log lines in your own handler, a Connection History of recent connects, failures and drops, and why the device last started.
- Your product's look on both web pages: a title, a logo, a light or dark theme and your own CSS.
- Optional Network Time: the clock set from NTP servers, local time from a time zone you set or the Owner picks.
- Optional firmware updates from your own server over HTTPS: signed images, automatic or Owner-approved installs, and a rollback when new firmware doesn't start properly.
- Everything happens in `process()`; nothing waits unless you ask for it.

## Terms

The README uses a few words in a fixed sense:

- **Developer**: you, writing the sketch that uses the library.
- **Owner**: the person who has the device and sets it up, usually from a phone. They never see your code.
- **Saved Network**: a Wi-Fi network the device has stored, with its password, to connect to.
- **Provisioning Portal**: the setup site. The device opens its own access point and serves a setup page on it, so the Owner can choose a Saved Network. It only answers on that access point.
- **Management Interface**: the management site, off unless you turn it on. A password-protected page on the device's address in the Owner's own network, once the device is connected.
- **Setting**: a named value your firmware declares and the Owner fills in on the web pages, such as a server's name. Settings are grouped in **Sections**.
- **Connection History**: the device's record of its recent connection events, kept in memory until it restarts.
- **Branding**: your title, logo, theme and CSS for the web pages.
- **Network Time**: the device's date and time, set from NTP servers once it's connected. Off unless you turn it on.

## Quick start

### 1. Install

With [PlatformIO](https://platformio.org/), add the library from the [PlatformIO Registry](https://registry.platformio.org/libraries/richarddeweerd/EspManager) and the pioarduino platform to your `platformio.ini`. EspManager needs Arduino-ESP32 core 3.x, which PlatformIO's own `espressif32` platform doesn't ship; [pioarduino](https://github.com/pioarduino/platform-espressif32) does. This is the release the library is built and tested with:

```ini
[env:esp32dev]
platform = https://github.com/pioarduino/platform-espressif32/releases/download/55.03.312-1/platform-espressif32.zip
framework = arduino
board = esp32dev
monitor_speed = 115200
lib_deps = richarddeweerd/EspManager@^1.2.0
```

Keep the `richarddeweerd/` part: the Registry also has two older ESP8266 libraries called ESPManager and espManager, which are something else.

With the Arduino IDE: install the "esp32" boards package by Espressif, version 3.x, from the Boards Manager. Then search the Library Manager for **EspManager32** and install it (with `arduino-cli`: `arduino-cli lib install EspManager32`). Every example is compiled with `arduino-cli` and Arduino-ESP32 3.3.12 on each change, as well as with PlatformIO; the on-device tests run PlatformIO builds.

In the Arduino Library Manager the library is called EspManager32, because an unrelated ESP8266 library already has the name ESPManager there. It's the same library: sketches still include `EspManager.h` and use the `EspManager` class.

### 2. Build and flash

Put the sketch above in `src/main.cpp` (or open *File → Examples → EspManager32 → Basic* in the Arduino IDE) and upload it:

```bash
pio run -t upload
```

The library prints nothing unless you ask. To follow along on the serial monitor (`pio device monitor`), add to `setup()`, before `esp.begin()`:

```cpp
Serial.begin(115200);
esp.setLogLevel(espmgr::LogLevel::Info);
```

### 3. Set it up from a phone

A new board has no Saved Network, so it opens the Provisioning Portal:

1. On the phone, join the Wi-Fi network named after the device, such as `esp-abcdef` (`esp-` and the last six hex digits of its MAC address). It's open, without a password.
2. The phone shows "sign in to network" and opens the setup page. If it doesn't, browse to `http://192.168.4.1/`.
3. Pick your network from the list, or "Other network…" for a hidden one, and enter its password.
4. The device tests the network. The phone may drop off the device's access point for a moment, because the device may have to move its access point to the router's channel; stay on the page, it picks up the result when the phone is back.
5. If the device connected, it saves the network and the page says so. If not, the page says why (wrong password, network not found, …), with *Try again* and *Save anyway*, which saves a network that's out of range right now.

The access point closes 30 seconds after setup, and the device carries on on your network. From then on it reconnects by itself after every restart. If the Owner doesn't finish, the access point closes after 10 minutes without a request and opens again.

To start over, see [Resets](#resets-and-restart), or the [Button example](examples/Button).

## Guide

Calls on `esp` live in the `EspManager` class (`src/EspManager.h`); everything else is in `namespace espmgr`. The settings described below are made before `esp.begin()` unless it says otherwise.

Text parameters take an Arduino `String`, a `std::string`, a string literal or `F("…")`, so `esp.setHostname(name)` works with whichever `name` is. Text that EspManager hands back, such as `esp.hostname()`, a Setting's value or an event's SSID, is a `std::string`; `String(esp.hostname().c_str())` makes a `String` of it.

### Connecting

`begin()` loads the Saved Networks and returns at once; connecting happens in `process()`. The connection state, `esp.state()`, is one of:

- `Idle`: there's no Saved Network, or the sketch called `disconnect()`.
- `Connecting`: an attempt is under way.
- `Connected`: connected, with an IP address.
- `Waiting`: waiting to try again after a failure or a lost connection.

```cpp
if (esp.state() == espmgr::ConnectionState::Connected) { /* … */ }
```

Each attempt scans first and joins the first Saved Network on the list that's in range. If none is in range, it tries the first one anyway, in case it's hidden. An attempt gives up after 20 seconds.

After a failure the device waits before trying again: 1 second at first, twice as long after each further failure, up to 5 minutes. It waits a random 75–100 % of that, so devices that lost the same router don't all come back at once. A successful connection starts again at 1 second. To change the limits:

```cpp
esp.setRetryDelays(2000, 60000);  // from 2 s up to 1 min; false unless 0 < min <= max
```

`esp.lastFailure()` says why the last attempt failed or the connection was lost: `None`, `NetworkNotFound`, `WrongPassword`, `Timeout`, `ConnectionLost` or `Other`. `espmgr::toString(esp.lastFailure())` gives a short English text, such as "wrong password".

`begin()` never waits. A sketch that can't do anything useful before it has Wi-Fi can wait on purpose:

```cpp
esp.begin();
if (!esp.waitForConnection(10000))  // keeps calling process(); up to 10 s
{
    // not connected yet; connecting carries on in process()
}
```

`waitForConnection()` returns `true` as soon as the device is connected, and `false` after the timeout, or at once if there's no Saved Network or the sketch called `disconnect()`.

To be off the network for a while, to save power between measurements for example, disconnect on purpose:

```cpp
esp.disconnect();  // leave the network and stay Idle, without retrying
// …
esp.reconnect();   // connect to the Saved Networks again, from the next process()
```

`disconnect()` reports `onDisconnected` with `None` if the device was connected. The Saved Networks stay, saving one doesn't connect, and the time doesn't count towards `esp.portal().setOpenAfterFailingFor()`. A network the Owner sets up in the Provisioning Portal ends it. It isn't stored: after a restart the device connects as usual.

### Saved Networks

The device keeps its Saved Networks in flash (NVS), in the Owner's order: it joins the first one on the list that's in range. Both web sites show the list, where the Owner can move networks up and down or remove them. Your sketch can change it through `esp.networks()`:

```cpp
esp.networks().setMaxNetworks(3);              // how many fit: 1 to 20, 5 by default
esp.networks().save("Home", "wifi password");  // an empty password means an open network
esp.networks().move("Home", 1);                // second place; 0 is the top
esp.networks().remove("Old router");
```

- A network saved under a new SSID goes to the top of the list. Saving an SSID that's on the list already updates it in its place.
- `save()` returns `false` if the list is full (`esp.networks().full()`) and the SSID is new, or if the network isn't valid: the SSID must be 1 to 32 bytes; the password empty, 8 to 63 printable ASCII characters, or 64 hex digits.
- A list stored by firmware with a higher limit is kept as it is, but nothing new can be added until it's below the limit.
- Removing the network the device is connected to doesn't disconnect it; the device moves on when that connection ends.
- `count()`, `contains(ssid)` and `list()` read the list. `list()` includes the passwords: never print or log them.
- A network saved while the device is `Idle` is used on the next `process()`.
- `esp.onNetworksChanged()` tells you when the list changed, whoever changed it: your sketch, the Owner on either web page, or a Network or Factory Reset. Read the new list with `esp.networks()`. It doesn't fire when the list loads at `begin()`, or for a change that leaves the list as it was.

A Saved Network uses DHCP unless you give it a static address:

```cpp
espmgr::SavedNetwork office;
office.ssid = "Office";
office.password = "wifi password";
office.dhcp = false;
office.staticIp.ip = espmgr::Ipv4Address(192, 168, 1, 50);
office.staticIp.gateway = espmgr::Ipv4Address(192, 168, 1, 1);
office.staticIp.subnet = espmgr::Ipv4Address(255, 255, 255, 0);
office.staticIp.dns1 = espmgr::Ipv4Address(192, 168, 1, 1);  // DNS server; dns2 for a second one
esp.networks().save(office);
```

The Owner can do the same without your help: the Provisioning Portal's network screen and the Management Interface's *Add network* sheet have a *Static IP address* checkbox with fields for the IP address, gateway, subnet mask and two DNS servers. The portal tests the network with that address before saving it, as it does with DHCP, and both pages refuse an incomplete address or an invalid mask. A network with a static address shows it in both lists. Picking an open network in the portal also shows this screen, so an open network can have a static address too.

### Hostname

The device gives the router a name, `esp-` plus the last six hex digits of its MAC address, such as `esp-abcdef`. The Provisioning Portal's access point uses the same name.

```cpp
esp.setHostname("kitchen-lamp");  // instead of the default name
esp.setNamePrefix("lamp");        // keep the MAC part: lamp-abcdef
esp.hostname();                   // the name in use
```

A hostname is 1 to 31 letters, digits and hyphens, not starting or ending with a hyphen; both setters return `false` otherwise. Call them before `begin()`; a later change reaches the router with the next connection.

### Provisioning Portal

The Provisioning Portal opens by itself when there's no Saved Network. `esp.startPortal()` opens it at any other time, from your own button for example, and `esp.stopPortal()` closes it. `esp.portalState()` is `Off` or `Active`. While it's open, the device keeps connecting to its Saved Networks as usual.

The setup page lists the networks in range, strongest first, each SSID once, without hidden networks or ones weaker than −90 dBm. When there are Saved Networks already, the page opens on their list instead, where the Owner can reorder or remove them before adding one. A network chosen there is tested before it's saved, as in the [Quick start](#3-set-it-up-from-a-phone).

The pages only answer on the access point, never on the network the device is connected to. The settings are on `esp.portal()`:

```cpp
esp.portal().setPassword("setup-password");           // WPA2 instead of open; 8 to 63 characters
esp.portal().setSsid("Lamp setup");                   // instead of the device name
esp.portal().setTimeout(5 * 60 * 1000);               // close after 5 min without a request; 0 never
esp.portal().setRestartOnTimeout(false);              // after a timeout, stay closed
esp.portal().setOpenAfterFailingFor(15 * 60 * 1000);  // also open after 15 min without a connection
esp.portal().setCaptivePortal(false);                 // no DNS or redirects: the Owner opens 192.168.4.1
esp.portal().setMinSignal(-80);                       // leave out networks weaker than -80 dBm
```

- `setTimeout()`: 10 minutes by default. Each request from the Owner starts it again.
- `setRestartOnTimeout()`: on by default, so without a Saved Network the portal opens again after a timeout. It opens by itself only once, though: after `stopPortal()` it stays closed until `startPortal()`.
- `setOpenAfterFailingFor()`: off (0) by default. When it's set, the portal also opens after the device has had no connection for that long, and closes once it's connected again.
- `setSsid()`, `setPassword()` and `setCaptivePortal()` take effect the next time the portal opens.

`onProvisioningCompleted` reports the network the Owner saved; the portal closes 30 seconds later, so the page can still show the result.

### Management Interface

The Management Interface is a page on the device's own address in the Owner's network, such as `http://192.168.1.50/`, with these tabs:

- **Wi-Fi**: the Saved Networks, with the one in use marked. The Owner can move or remove a network, and add one. An added network is saved without a test, since testing would drop the Owner's own connection; the Provisioning Portal is the place to test one. The last Saved Network can't be removed here; the Network Reset is for that.
- **Status**: the connection, addresses, signal, hostname, MAC, uptime, why the device last started, free memory, chip and versions, plus *Recent events* from the [Connection History](#connection-history).
- **Settings**: only when you mark a Setting for it; see [Settings](#settings).
- **Device**: restart, Settings Reset, Network Reset and Factory Reset, each after a confirmation.

It's off by default. Turn it on before `begin()`:

```cpp
esp.management().enable();
esp.management().setUser("owner");          // "admin" by default
esp.management().setRealm("Kitchen lamp");  // what the browser's login shows; the hostname by default
esp.begin();
```

With it enabled, the Provisioning Portal asks the Owner for a management password after the Wi-Fi password, and stores it when setup completes. The Management Interface only answers once a password is stored and the device is connected. Browsers ask for the user name and password themselves (HTTP Digest authentication).

If the Owner enters the password some other way, over serial or Bluetooth say, store it with `esp.management().setPassword(password)` (8 to 63 printable ASCII characters). Never hard-code a password in the firmware: every device would share it. Only a hash of the password is stored, and the hash includes the user name and realm, so changing either afterwards means the Owner sets the password again through the Provisioning Portal.

### Settings

Settings are your firmware's own values, for the Owner to fill in on the web pages: a server's name, a port, a choice of unit. The library checks every change, stores the values in NVS and tells you when one changes. Declare them before `esp.begin()`, which reads the stored values:

```cpp
auto& mqtt = esp.settings().section("MQTT");
auto& host = mqtt.addText("mqtt_host", "Server").required();
auto& port = mqtt.addNumber("mqtt_port", "Port", 1883).range(1, 65535);
auto& password = mqtt.addPassword("mqtt_pass", "Password");
auto& unit = esp.settings().addSelect("unit", "Unit", "c").option("c", "Celsius").option("f", "Fahrenheit");
auto& verbose = esp.settings().addCheckbox("verbose", "Extra output");
esp.begin();

Serial.printf("%s:%d\n", host.value().c_str(), static_cast<int>(port.value()));
```

Keep the handles, or look a value up by key: `esp.settings().text("mqtt_host")`, `number("mqtt_port")` or `checkbox("verbose")`. `text()` is also for password and select Settings.

| Declared with | Holds | Options |
| --- | --- | --- |
| `addText(key, label, default)` | a `std::string`, UTF-8 | `.required()`, `.maxLength(n)` |
| `addPassword(key, label)` | a `std::string`, never shown or logged | `.required()`, `.maxLength(n)` |
| `addNumber(key, label, default)` | an `int32_t` | `.range(min, max)` |
| `addCheckbox(key, label, default)` | a `bool` | |
| `addSelect(key, label, default)` | the value of one option, as a `std::string` | `.option(value, label)`, `.required()` |

- A key is 1 to 15 letters, digits, `_` and `-`, and unique. It's also the name in NVS, so changing it loses the stored value.
- Text and passwords are 64 bytes at most unless `.maxLength()` says otherwise, up to 512, and can't hold control characters.
- `esp.settings().section("MQTT")` names a Section. Without one, a Setting goes under a default heading. Settings stay in the order you declare them.
- A mistake in a declaration (a repeated or invalid key, or declaring after `begin()`) can't stop the build: it logs an error and gives a Setting that holds its default, isn't stored or shown, and answers `false` to `.valid()`. Turn on [logging](#logging) before you declare, as [examples/Settings](examples/Settings) does.

For your own check, `.validate()` returns the text to show the Owner, or nothing to accept the value. It isn't called for an empty value, and it's also called for the stored value at `begin()`:

```cpp
esp.settings().addText("room", "Room").validate(
    [](const std::string& value) { return value.size() < 3 ? std::string("Use at least 3 characters.") : std::string(); });
```

Your sketch can change a value too. `set()` makes the same checks, and returns `false` if the value was refused or couldn't be stored, or before `begin()`:

```cpp
auto& interval = esp.settings().addNumber("interval", "Interval (s)", 60).range(5, 3600);
esp.begin();
interval.set(120);
```

Whichever way a value changes, `onSettingChanged` reports it from inside `process()`, once per Setting. It doesn't fire when values load at `begin()`, or when a value is saved unchanged. A password's `text()` is always empty, so printing it this way is safe. A Setting that only takes effect after a restart can call `esp.restart()` here, which waits long enough for the page's answer to go out:

```cpp
esp.onSettingChanged(
    [](const espmgr::Setting& setting)
    {
        Serial.printf("%s is now '%s'\n", setting.key().c_str(), setting.text().c_str());
        if (setting.key() == "mqtt_host")
        {
            esp.restart();
        }
    });
```

**On the web pages.** During first setup, when there's no Saved Network yet, the Provisioning Portal shows one screen per Section after the management password, and the Owner can't go on while a required Setting is empty. The values are stored when setup completes. Adding a network later skips those screens; the list of Saved Networks has a *Settings* entry instead, which saves straight away. A save is all or nothing: if one value is refused, none change.

The Management Interface shows only what you mark, and refuses the rest. The *Settings* tab appears when at least one Setting is marked:

```cpp
esp.settings().addText("display", "Display name").editableInManagement();
```

A password's field stays empty on the pages. Leaving it empty keeps the stored password; a password that isn't required also gets a box to remove it.

**Required Settings** hold up first setup, but never Wi-Fi. A firmware update that adds one doesn't reopen the Provisioning Portal; the pages show a "needs attention" badge, and the sketch can decide what to do:

```cpp
if (!esp.settings().complete())
{
    esp.startPortal();
}
```

**Storage.** A value is stored only when it differs from the default, each under its own key, so a new default in your firmware reaches every device whose Owner never changed that Setting. A stored value that no longer fits, after you narrow a range or remove an option say, reads as the default and stays stored until the Setting is next saved. A Settings Reset (`esp.settingsReset()`) returns everything to the defaults and keeps the Saved Networks.

**Memory.** Measured on an ESP32 and an ESP32-S3, 32 Settings use about 7 KB of heap once declared, or about 8 KB with values stored in 20 of them, and `begin()` takes about 60 ms to read them. That's with labels of about 20 characters; longer labels, defaults and values use more. The figure comes from `test/test_hw_settings`, which prints it on every run.

### Events

To react to what the library does, add listeners. Each `onX()` adds one and returns `esp`, so calls can be chained. Any number can listen to each event, and they're only ever called from inside `process()`, after the change, so they may safely call back into `esp`:

```cpp
esp.onConnected([](const espmgr::ConnectedInfo& info)
                { Serial.printf("Connected to %s as %s\n", info.ssid.c_str(), info.ip.toString().c_str()); })
    .onPortalStarted([](const std::string& ssid) { Serial.printf("Set me up via %s\n", ssid.c_str()); });
```

| Event | Listener arguments | When |
| --- | --- | --- |
| `onConnected` | `const ConnectedInfo&` (`ssid`, `ip`, `channel`) | connected, with an IP address |
| `onDisconnected` | `FailureReason` | an established connection was lost |
| `onConnectFailed` | `const std::string& ssid, FailureReason` | an attempt to join a Saved Network failed |
| `onConnectionStateChanged` | `ConnectionState from, ConnectionState to` | `esp.state()` changed |
| `onPortalStarted` | `const std::string& accessPointSsid` | the Provisioning Portal's access point is up |
| `onPortalStopped` | none | the Provisioning Portal closed |
| `onProvisioningCompleted` | `const std::string& ssid` | the Owner finished setup and the network is saved |
| `onSettingChanged` | `const Setting&` | a Setting has a new value, once per Setting |
| `onNetworksChanged` | none | a Saved Network was added, updated, removed or moved, or a reset cleared them |

Listeners can't be removed.

### Resets and restart

The library reads no buttons; call these from your own button or menu code ([examples/Button](examples/Button) shows one way):

```cpp
esp.networkReset();   // forget every Saved Network and leave the network; the Provisioning Portal opens again
esp.settingsReset();  // Settings back to their defaults
esp.factoryReset();   // erase all of NVS, your own Preferences included, and restart
esp.restart();        // restart a moment later, from process()
```

The Network Reset keeps the management password and the Settings; the Settings Reset keeps the Saved Networks and the management password. The resets return `false` if erasing failed; `factoryReset()` restarts anyway. The Management Interface's Device tab offers all of these too. Its Settings Reset also covers Settings the page doesn't show.

### Status

`esp.status()` returns an `espmgr::DeviceStatus` with everything the status pages show: connection state, SSID, IP address, gateway, DNS server, signal and channel (while connected), hostname, MAC address, uptime, why the device last started, free heap, chip, your firmware version and the library's version. It never holds a password.

`status.resetReason` is `PowerOn`, `External` (the reset button, or a programmer over USB), `Software` (for example `esp.restart()`), `Crash`, `Watchdog`, `Brownout` (the supply voltage dropped too low), `DeepSleep` or `Other`; `espmgr::toString()` gives a short code such as `"brownout"`. A device that keeps restarting with `Brownout` usually needs a better power supply. Set your firmware's version for it with:

```cpp
esp.setFirmwareVersion("1.4.2");
```

The Provisioning Portal's page shows the same under *Status*, and the Management Interface on its Status tab.

### Scanning

Your own code can scan too, without blocking:

```cpp
esp.startScan();  // false if no scan could be started
// later, in loop():
if (esp.scanComplete())
{
    for (const espmgr::ScanResult& network : esp.scanResults())
    {
        Serial.printf("%s %d dBm, channel %u%s\n", network.ssid.c_str(), network.rssi,
                      network.channel, network.secured ? ", secured" : "");
    }
}
```

The list is cleaned up as on the setup page: no hidden networks, each SSID once at its strongest, none weaker than `esp.portal().setMinSignal()`, strongest first. The device's own connection attempts share these scans.

### Logging

The library is silent by default. To see what it does, start `Serial` and pick a level, `Error`, `Warn`, `Info`, `Debug` or `Verbose`:

```cpp
Serial.begin(115200);
esp.setLogLevel(espmgr::LogLevel::Debug);
```

Lines look like `[espmgr 12.345 I wifi] connected to Home as 192.168.1.50, channel 6`. Passwords are never logged, at any level.

To send the lines somewhere else, such as syslog or MQTT, or print them your own way, set a handler. It replaces `Serial`; `nullptr` goes back to it:

```cpp
esp.setLogHandler([](const espmgr::LogEntry& entry) {
    Serial.printf("%s: %s\n", entry.tag, entry.message);
});
esp.setLogLevel(espmgr::LogLevel::Info);
```

An `espmgr::LogEntry` has the `level`, `uptimeMs`, `tag`, `message` and the finished `line`, cut off at 160 characters. Its strings are only valid during the call, so copy what you keep. A handler doesn't turn logging on; the level still decides what's logged. It's called at once from inside the library, from whichever call logged, so keep it short and don't call back into `EspManager` from it.

Only EspManager's own lines go to the handler. The Arduino core and ESP-IDF log through their own system, set with the core's debug level (`-D CORE_DEBUG_LEVEL=…`).

### Connection History

The device keeps its most recent connection events in memory: when it started, each connect (SSID, signal, channel), each failed attempt (SSID and reason) and each lost connection (reason), with the time since start-up:

```cpp
for (const espmgr::ConnectionEvent& event : esp.connectionHistory().entries())  // oldest first
{
    Serial.printf("%llu ms %s %s %s\n", static_cast<unsigned long long>(event.uptimeMs),
                  espmgr::toString(event.kind), event.ssid.c_str(), espmgr::toString(event.reason));
}
```

It keeps the last 20 events; `esp.connectionHistory().setCapacity(n)` before `begin()` changes that, from 0 (keep none) to 50, at about 50 bytes each. A network the Owner tests in the Provisioning Portal isn't recorded unless the device joins it. A restart clears the history, while the Network Reset and Settings Reset leave it; the [status](#status) says why the device last started. The Management Interface shows it on its Status tab as *Recent events*. The Provisioning Portal doesn't, since anyone in range can open it.

### Network Time

Network Time sets the device's clock from NTP servers. It's off by default; turn it on, give it a time zone, and once it has synchronised the C library's `time()`, `localtime_r()` and `strftime()` give the real local time:

```cpp
esp.ntp().enable();                                   // syncs once the station is connected
esp.ntp().setTimezone("CET-1CEST,M3.5.0,M10.5.0/3");  // a POSIX TZ string; UTC by default

if (esp.ntp().synchronised())
{
    const time_t now = time(nullptr);
    struct tm local;
    localtime_r(&now, &local);
}
```

- **Syncing**: the first sync starts when the station connects, and every new connection starts one; then it syncs again every hour (`esp.ntp().setSyncInterval(ms)`, at least 15 s). `esp.ntp().sync()` starts one now. The platform's SNTP client does the work in the background, so `process()` never waits for it, and nothing it does affects Wi-Fi.
- **Servers**: `pool.ntp.org`, `time.google.com` and `time.cloudflare.com`, tried in that order. `setServer()` replaces the first; `addFallbackServer()` adds one to try after it, the first call replacing the two defaults, up to three in all. `useDhcpServer(true)` lets a server your router hands out come first.
- **Time zone**: a POSIX TZ string, such as `EST5EDT,M3.2.0,M11.1.0` for New York or `JST-9` for Tokyo; the time zone database's files end with the one for their zone. It applies at once, also with Network Time off, for a clock you set yourself. The library doesn't parse it: a string the C library can't read gives UTC.
- **State**: `synchronised()` turns true at the first successful sync since start-up and stays true, since the clock keeps running; `lastSync()` is when the last one was, in seconds since 1970 (UTC), 0 before the first.
- **Events**: `esp.onTimeSynced()` after each sync, with `info.first` set for the first one since start-up; `esp.onTimeSyncFailed()` when no server answers within 30 s. It keeps trying, and says so at most once an hour (once per interval).
- **Status**: `esp.status().time` and the Management Interface's Status tab show whether it's synchronised, the local time, the time zone, the last sync and the server, with a *Synchronise now* button. Once synchronised, *Recent events* show the time they happened.

The Owner can pick the time zone instead, and switch Network Time on or off:

```cpp
esp.ntp().ownerCanEdit();          // before begin(), like a Setting
esp.ntp().ownerCanEditServers();   // and the first two servers, optional
esp.ntp().editableInManagement();  // also in the Management Interface
```

This adds a **Time** Section to the [Settings](#settings). It starts with a *Network time* checkbox, ticked when your sketch called `enable()`: the Owner can turn syncing on or off, and their choice overrides `enable()` and `disable()` until a Settings Reset brings yours back. A choice that matches your sketch isn't kept as an override, so it follows your sketch, also after a firmware update that changes it. `esp.ntp().enabled()` says what's in effect. Then comes every named zone of the time zone database to choose from, the phone's own zone already selected, and a *Daylight saving time* checkbox for zones that have it. Unticked, the zone keeps its standard time all year. The Owner's choice overrides `setTimezone()`, until a Settings Reset brings yours back; `esp.ntp().zone()` and `dst()` say what they picked. The Section uses the keys `time-enabled`, `time-zone`, `time-dst`, `time-posix`, `time-server` and `time-fallback`, so don't declare Settings with those.

### Firmware updates

The device can update itself from your own web server, the Update Server. It reads a small JSON file there, the Manifest, and when that names a newer version it downloads the image over HTTPS into the board's other app slot, checks it, and restarts into it. Every Manifest is signed with your Signing Key, and the signature covers the version, the image's size and SHA-256, the channel and the notes. So the device installs nothing that didn't come from you, and not an old build of yours relabelled as a new one. New firmware has to prove it starts before the old one is given up.

**Partition table first.** A sketch with updates carries an HTTPS client and is about 200 KB larger, which doesn't fit the default app slots (1.25 MB). Use the table with two 1.9 MB slots:

- PlatformIO: `board_build.partitions = min_spiffs.csv` in your environment.
- Arduino IDE: *Tools > Partition Scheme > Minimal SPIFFS (1.9MB APP with OTA/190KB SPIFFS)*.

Changing the partition table erases the board's flash, so flash the first firmware with the new table over USB.

**1. Make a Signing Key**, once:

```bash
scripts/sign-firmware.py new-key signing-key.pem
```

It prints the Public Key, a PEM block that goes into the sketch. Keep `signing-key.pem` secret and out of your repository: anyone who has it can sign firmware your devices will install. The script needs Python 3 and the `openssl` command.

**2. Set the device up:**

```cpp
static const char kPublicKey[] = R"(-----BEGIN PUBLIC KEY-----
MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE…
-----END PUBLIC KEY-----
)";

esp.setFirmwareVersion("1.0.0");                                    // SemVer, compared with the Manifest's
esp.updates().setServer("https://updates.example.com/thermostat/"); // reads <server>stable.json
esp.updates().setPublicKey(kPublicKey);                             // not copied: a static string
esp.updates().setAutoCheck(true);                                   // or call check() yourself
esp.management().enable();                                          // the Updates tab
```

The ready-made Update Server is [esp-manager-server](https://github.com/richarddeweerd/esp-manager-server), a Docker image (`ghcr.io/richarddeweerd/esp-manager-server`) with HTTPS, an admin interface and uploads from CI, which checks every release's signature before devices see it. Any HTTPS server that serves files works too; see [Setting up an Update Server](docs/update-server.md).

**3. For each release**, raise the version in the sketch, build it, sign the image and write its Manifest:

```bash
scripts/sign-firmware.py sign --key signing-key.pem --version 1.1.0 \
    --notes "Fixes the display timeout." .pio/build/esp32dev/firmware.bin
```

This writes `stable.json` next to the image; put both in the server folder. Use the `firmware.bin` the build makes (the app alone), not a merged image for flashing at 0x0. It also writes `stable.roots.txt`, a note on the certificate roots built into that firmware and when each one expires and stops being trusted for HTTPS; keep it with the release. Add `--server https://updates.example.com/thermostat/` and signing stops if the server's certificate chain ends at a root the firmware doesn't have (see [Firmware update security](docs/update-security.md)).

```json
{
  "version": "1.1.0",
  "url": "firmware.bin",
  "size": 1315232,
  "sha256": "4bcaccb89f128135cdceeba7044f00400f1ab2f9c4110d9c4f4a2bbaa0dc4986",
  "notes": "Fixes the display timeout.",
  "manifestSignature": "MEUCIB0KptrMPxeYvWr6G2zb19Xns7GN9f4JSG0spurim/4nAiEAuZFEAgO/rb2W…",
  "signature": "MEUCIHcTrdEnZPnerZu97Yo4pEPPI4gn2kXbZ1UKsJ7CHmueAiEAm6U2jAjLXkh7…"
}
```

`url` is absolute or relative to the Manifest, and the only field that isn't signed: `sha256` already pins the image wherever it comes from. `--minimum-version 1.0.0` adds `minimumVersion`: older devices then report `TooOld` instead of installing, for a release they can't jump to. The Manifest is at most 4 KB and the notes at most 1 KB. Edit nothing in a signed Manifest but `url`; anything else breaks its signature, and devices report `SignatureInvalid`.

**Signed for one channel.** `--channel beta` signs the Manifest for the `beta` channel and writes `beta.json`. A device on another channel refuses it (`SignatureInvalid`), so a beta can't be served as stable by renaming the file. To promote a release, sign the same image again with `--channel stable`.

**Devices on EspManager 0.6.0** check only `signature`, over the image, which doesn't cover the version. By default the script writes it too, so one Manifest serves devices on either version; `--no-legacy-signature` leaves it out once none of yours run 0.6.0. Until they update, those devices keep that gap: someone who can change files on your server could serve them an old signed image as a new version. Devices from 0.7.0 on require `manifestSignature` and refuse a Manifest without one (`Unsigned`), so re-sign any Manifest made by an older script.

- **Versions**: [SemVer](https://semver.org/) precedence, so `1.10.0` is newer than `1.9.5` and `1.5.0-beta.1` older than `1.5.0`. Only a newer version is offered, unless it's a [downgrade](#downgrades) both sides agreed to. A version that isn't SemVer, in the sketch or the Manifest, offers nothing and logs an `Error`.
- **Channels**: `esp.updates().setChannel("beta")` reads `beta.json` instead of `stable.json` (1 to 32 letters, digits, `-` or `_`). For different products, give each its own server folder.
- **Checking**: with `setAutoCheck(true)` the first check runs about a minute after connecting, then every 24 hours (`setCheckInterval(ms)`, at least 15 minutes), never while the Provisioning Portal is open. `check()` checks now. A check that finds nothing new raises nothing.
- **Why it didn't start**: `check()` and `install()` return an `espmgr::UpdateStart`, which is true when the check or install started. Otherwise its `kind` says why: `NotReady` (with a `reason`: not started, no Update Server, not connected), `Busy`, `NothingAvailable` (`install()` without an update found), or `Refused` with the `error` that `onUpdateFailed()` also gets (`Blocked` with the install condition's `reason`, `Unsigned`, `NoSpace`, `NoOtaPartition`). `espmgr::toString(kind)` names it for a log line. Too little memory isn't known yet when they return: it comes a `process()` later through `onUpdateFailed()` (see *Memory*).
- **Installing**: the default policy, `Notify`, only raises `onUpdateAvailable` and shows the update in the Management Interface; `install()` or the Owner's *Install update* installs it. `setInstallPolicy(espmgr::InstallPolicy::Install)` installs by itself.
- **Install condition**: `setInstallCondition(fn)` guards every install ("not while the pump runs"). With the `Install` policy the update waits quietly until `fn` returns true. `install()` and the Owner's *Install update* are refused while it returns false: `onUpdateFailed` gets `Blocked`, the Management Interface says the device doesn't allow an update right now, and the update stays available to install later. To tell the Owner why, take a reason: `setInstallCondition([](std::string& reason) { if (pumpRunning) { reason = "the pump is running"; return false; } return true; })`. The page shows it, `UpdateError::reason` carries it and the log records it (at most 64 characters, so never a secret). A refusal isn't an install attempt, so `lastResult()` keeps the last real one. `setInstallCondition(nullptr)` removes it. The condition is asked only before the download starts; if the sketch needs to keep its state while the download runs, refuse the change itself while `state()` is `Downloading`, `Verifying`, `Installing` or `Restarting` (or `onUpdateStarted()` has been raised).
- **Before downloading**, the device checks that the image fits the other slot and that the partition table has two app slots.
- **Memory**: a check or a download starts only with 72 KB of heap free and a free block of at least 20 KB; the test comes on the next `process()` after `onUpdateStarting()`, so a sketch can free memory there first. Still short, a check or install asked for with `check()`, `install()` or the Management Interface fails with `LowMemory` through `onUpdateFailed()`, and an automatic check waits a minute and tries again without `onUpdateFailed()`. See [Memory for updates](#memory-for-updates) for how much they use and how to need less.
- **Downloading** happens in the background; `process()` keeps running, and so does Wi-Fi. The Manifest's signature is checked before anything is downloaded, and the image against the signed `size` and `sha256` before it becomes the boot image. Then the device restarts after 2 s, unless `setRestartAfterInstall(false)` leaves that to you. A failed or interrupted download leaves the running firmware alone.
- **Confirming**: new firmware starts as *pending*. It's confirmed once it connects to a Saved Network, or after running for 10 minutes. If it restarts before that, after a crash say, the bootloader goes back to the previous firmware, which reports `RolledBack`. With `confirmManually()` your sketch calls `esp.updates().markValid()` itself, once it knows it works.
- **Events**: `esp.onUpdateAvailable()`, `onUpdateStarted()`, `onUpdateProgress()` (percent, at most every 250 ms), `onUpdateCompleted()` just before the restart, `onUpdateStarting()` and `onUpdateEnded()` around each connection to the Update Server (see [Memory for updates](#memory-for-updates)), and `onUpdateFailed()` with an `UpdateError`: `ServerUnreachable`, `HttpStatus` (with the code), `ManifestInvalid`, `VersionInvalid`, `TooOld`, `NoSpace`, `LowMemory`, `NoOtaPartition`, `Unsigned`, `DownloadFailed`, `SizeMismatch`, `HashMismatch`, `SignatureInvalid`, `WriteFailed`, `RolledBack` or `Blocked` (with the install condition's `reason`), named by `espmgr::toString()`.
- **State**: `state()`, `available()` (version, notes, size, `downgrade`), `progress()`, `lastError()`, `pending()`, and `lastResult()`, the last update attempt with its versions and outcome, kept across restarts until a Factory Reset. `esp.status().update` holds them too.
- **Your own server**: certificates are checked against the public certificate authorities that Arduino-ESP32 ships, or only against `setRootCa(pem)` for a private one (not copied either). `addHeader("Authorization", "Bearer …")` sends a header with every request, up to 4; header values are never logged or shown. Redirects are followed, up to 3, and only to `https://`. [docs/update-server.md](docs/update-server.md) shows how to set up an Update Server, also behind a reverse proxy that handles HTTPS, how to prepare and publish each release, and what a server of your own must do: the Manifest format, the Signed Statement and how to check a signature. A ready-made server as a Docker image is [esp-manager-server](https://github.com/richarddeweerd/esp-manager-server).
- **Unsigned images**: without a Public Key every install is refused (`Unsigned`). `allowUnsigned()` installs unsigned images while you develop, still checking the SHA-256, and logs a warning at `begin()`. Don't ship it. With a Public Key set, every Manifest must carry a valid `manifestSignature`.

The Management Interface gets an **Updates** tab once a server is set or [uploads](#installing-from-a-file) are allowed: the installed and available version with its notes, *Check for updates*, *Install update*, the progress and the last update. `esp.updates().ownerCanEdit()` (before `begin()`, after your own settings, which become the defaults) adds an **Updates** Section to the [Settings](#settings), where the Owner can change automatic checks, the interval in hours, the policy and the channel; `editableInManagement()` shows it in the Management Interface too. It uses the keys `upd-auto`, `upd-hours`, `upd-policy` and `upd-channel`.

A sketch that never calls `esp.updates()` doesn't carry any of this, and confirms new firmware at once, as the platform does by itself.

#### Downgrades

Going back to an older version needs consent on both sides. The sketch opts in, before `begin()`:

```cpp
esp.updates().allowDowngrade();
```

and the Manifest names the releases it replaces:

```bash
scripts/sign-firmware.py sign --key signing-key.pem --version 1.0.3 \
    --downgrade-from 1.1.0,1.1.1 .pio/build/esp32dev/firmware.bin
```

Only devices that run exactly 1.1.0 or 1.1.1 and call `allowDowngrade()` are offered 1.0.3; to the others it's no update. Naming the releases keeps a downgrade Manifest harmless when it's left on the server, or copied there again later: by then devices run 1.2.0, which it doesn't name. A device that went back to 1.0.3 isn't offered 1.0.3 again. The list holds at most 8 versions, each newer than `--version`, and `minimumVersion` still applies. A downgrade Manifest carries no legacy `signature`, so devices on 0.6.0 install nothing from it; they report `ManifestInvalid` while it is on their channel.

A downgrade follows the install policy like any update, raises the same events, and confirms or rolls back the same way. `available().downgrade` and `lastResult().downgrade` are true for one, and the Management Interface shows *Downgrade to 1.0.3* with a warning and an *Install downgrade* button.

The older firmware reads what the newer one stored. Your own data is yours to handle. EspManager's Settings and update record fall back to defaults for values the older firmware doesn't understand, but its Saved Networks don't: if the newer firmware stored them in a newer format, the older one can't read them, and the Provisioning Portal opens as on a new device. The [CHANGELOG](CHANGELOG.md) marks every change to EspManager's storage formats; don't downgrade across one.

#### Installing from a file

The Owner can also install a release from a file, for a device without an Update Server, one that can't reach it, or a release you sent them. The sketch opts in, before `begin()`:

```cpp
esp.updates().allowUpload();        // Install from file on the Updates tab
esp.updates().setUploadPort(8080);  // the default; 1024 to 65535
```

It works with or without `setServer()`, needs `esp.management().enable()` for the page, and needs the Public Key and the partition table like any update. On the **Updates** tab the Owner taps *Install from file* and picks the two files of a release: the `firmware.bin` and the Manifest `sign-firmware.py` wrote for it (`stable.json`, or the device's own channel). The page shows the version and notes, and *Install update* sends it.

An uploaded release goes through the same checks as one from the server, all before the first byte of the image arrives: the `manifestSignature` for the device's channel, a newer version (or a downgrade both sides agreed to), `minimumVersion`, the install condition, room in the other slot, memory and two OTA slots. A refusal shows in the page, `not-newer` for a version that isn't newer. Then the image is hashed as it arrives and must match the signed `size` and `sha256`, and the new firmware starts pending and confirms or rolls back the same way. The same events are raised, with `UpdateState::Receiving` in place of `Downloading`, and `lastResult().method` is `UpdateMethod::Upload`. A failed upload leaves the running firmware alone, and an update the server offered stays available.

How it travels: the page first sends the Manifest's fields to `POST /api/updates/upload` (behind the Management Interface's login). The device answers with the upload port and a one-time token, valid for 60 seconds and only from the same address, and the page then sends the image to `http://<device>:<port>/upload?token=<token>`. The device receives it in the background, so `loop()` keeps running. Anything else on the upload port is closed without an answer, and the port is open only while an upload is expected. So the Owner's browser must reach the device directly: a Management Interface reached through a reverse proxy or a single forwarded port can't reach the upload port, and the page says so. A script can do the same two steps, with Digest authentication and the header `X-Requested-With: EspManager` on the first, and `curl --data-binary @firmware.bin "http://<device>:8080/upload?token=<token>"` for the second.

#### Memory for updates

A check and a download each open an HTTPS connection, and that is where the memory goes. While one runs, the device holds the update task's 8 KB stack, 2 KB receive and 2 KB transmit buffers for HTTP, a 4 KB read buffer, and the TLS session: with Arduino-ESP32's default settings, a 16 KB incoming and a 16 KB outgoing record buffer, plus what the handshake needs to check the server's certificates. Measured peaks (free heap before, minus the lowest free heap during):

| | ESP32 | ESP32-S3 | ESP32-C3 |
|---|---|---|---|
| Check, server with an ECDSA P-256 certificate | 63 KB | 64 KB | 66 KB |
| Download, same server | 70 KB | 73 KB | 75 KB |

These come from the hardware test rig (`test/test_hw_ota` prints them on every run), with nothing else using TLS. A download needs a few KB more than a check, for writing to flash. A check against a server with a Let's Encrypt RSA chain, sampled once a second on an ESP32 in use, came to about 70 KB.

So a device needs that much free at once, and in one piece for the 16 KB buffers. Every other TLS connection the sketch keeps open, MQTT say, holds a TLS session of its own, and on an ESP32 without PSRAM the two together can leave too little: the handshake then fails, which EspManager reports as `LowMemory`, and the log shows the free heap and largest block it saw. Before each check or download EspManager tests for 72 KB free, about the peak above, and a 20 KB block, so it doesn't start a handshake that would fail. `esp.updates().setMinFreeMemory(freeHeap, largestBlock)` changes those (0 skips a test): lower them after making TLS leaner as below, or raise them if your server needs more.

If memory is tight:

- **Make TLS leaner.** These settings affect every TLS connection in the sketch: they keep the 16 KB incoming buffer servers need, cut the outgoing one to 4 KB (requests and small messages fit; larger writes go out in several records), allocate the buffers only while they're used (`DYNAMIC_BUFFER`, which needs DTLS off), and drop the server's certificate after the handshake (about 4 KB). With pioarduino, put them in a file next to `platformio.ini`, say `sdkconfig.tls`:

  ```text
  CONFIG_MBEDTLS_ASYMMETRIC_CONTENT_LEN=y
  CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN=16384
  CONFIG_MBEDTLS_SSL_OUT_CONTENT_LEN=4096
  # CONFIG_MBEDTLS_SSL_KEEP_PEER_CERTIFICATE is not set
  # CONFIG_MBEDTLS_SSL_PROTO_DTLS is not set
  CONFIG_MBEDTLS_DYNAMIC_BUFFER=y
  CONFIG_MBEDTLS_DYNAMIC_FREE_CONFIG_DATA=y
  ```

  and name it in your environment with `custom_sdkconfig = file://sdkconfig.tls`. The settings must be in a file: in `platformio.ini` itself a line starting with `#` is a comment, so the two that switch something off would be lost. pioarduino then compiles Arduino-ESP32's libraries itself, which takes a few minutes the first time. Three things to know: copy the partition table into your project (`min_spiffs.csv` from Arduino-ESP32's `tools/partitions/`), since such a build doesn't find the built-in ones; delete the generated `sdkconfig.<env>` after changing the file, or the old settings stay; and don't switch DTLS off if the sketch uses it (CoAP over DTLS, say). The Arduino IDE has no such option: it uses the precompiled libraries. These settings build for all three boards with the pinned pioarduino release; we haven't measured how much each saves.
- **Pause your own TLS connections** around a check or a download. `esp.onUpdateStarting()` is raised before EspManager connects to the Update Server, for an `UpdateActivity` of `Check` or `Download`, and `esp.onUpdateEnded()` once that connection is closed, whatever the outcome (after `onUpdateAvailable()`, `onUpdateFailed()` or `onUpdateCompleted()`). The check or download always waits for the next `process()` after `onUpdateStarting()`, so the listener can close the sketch's connection first, and the memory test above comes after it, counting what the listener freed:

  ```cpp
  bool updating = false;

  esp.onUpdateStarting([](espmgr::UpdateActivity) { updating = true; mqtt.disconnect(); })
      .onUpdateEnded([](espmgr::UpdateActivity) { updating = false; });

  // in loop(): reconnect only while no update is talking to the server
  if (!updating && !mqtt.connected()) { reconnectMqtt(); }
  ```

  This covers automatic checks and installs too. When the memory is still short after the listeners, a check or download asked for fails with `LowMemory`, an automatic check is tried again a minute later without `onUpdateFailed()`, and `onUpdateEnded()` follows either way, so the listener can reconnect. An [upload](#installing-from-a-file) opens no connection to the server and raises neither.
- **Check less often.** Each check is one handshake; the default interval is 24 hours.

Both web pages can carry your product's look. Set it at any time; the pages read it each time they load:

```cpp
static const uint8_t logo[] = "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 32 32\">…</svg>";

esp.ui().setTitle("Acme Thermostat");                         // at most 64 bytes
esp.ui().setLogo(logo, sizeof(logo) - 1, "image/svg+xml");    // or image/png, image/jpeg, image/webp
esp.ui().setTheme(espmgr::Theme::Dark);                       // Auto (follow the phone), Light or Dark
esp.ui().setCss(":root { --accent: #0f766e; }");
```

- **Title**: the heading of both sites, with the built-in one (*Wi-Fi setup*, *Device management*) below it, and the start of the browser tab's title. An empty title goes back to none. A title over 64 bytes or with a control character is refused: the call returns false, logs at `Error` and changes nothing.
- **Logo**: shown next to the title and used as the tab's icon. The bytes aren't copied, so keep them in a `static const` array, as above; `setLogo(nullptr, 0, nullptr)` removes it. Keep it small: SVG is usually a few hundred bytes. Another type is refused like a bad title.
- **Theme**: `Auto`, the default, follows the phone's light or dark setting. There's no switch for the Owner.
- **CSS**: loaded after the pages' own style, so it wins. The string isn't copied either, so use a string literal. Restyle the pages through their custom properties; the class names may change between versions. Rules under `[data-theme="dark"]` apply in the dark theme, whether the phone or `setTheme()` chose it, so put them after your `:root` rule.

| Property | What it colours or sets |
| --- | --- |
| `--accent`, `--accent-text` | buttons, links and highlights, and the text on them |
| `--bg`, `--surface`, `--surface-2` | the page, cards and fields, and secondary buttons |
| `--text`, `--muted`, `--line` | text, secondary text, borders |
| `--ok`, `--warn`, `--bad` | success, warnings and errors |
| `--font` | the font, the system font by default; there's no internet during setup, so web fonts can't load |
| `--radius`, `--radius-sm`, `--space`, `--shadow` | corners, spacing and card shadows |

The pages fetch these from `GET /api/ui`, `GET /custom.css` and `GET /logo`, which the Provisioning Portal serves openly and the Management Interface behind its login.

## Examples

- [Basic](examples/Basic): the smallest sketch, `begin()` and `process()`, with an optional wait for the connection.
- [DeviceName](examples/DeviceName): the device's own name prefix, so each board is `lamp-` plus its MAC digits, and a WPA2 password for the Provisioning Portal's access point.
- [Settings](examples/Settings): your own settings in two Sections, with validation, a password, some marked for the Management Interface, and `onSettingChanged`.
- [NetworkTime](examples/NetworkTime): Network Time with the Owner's time zone, editable in both web pages, printing the local time every minute.
- [Updates](examples/Updates): firmware updates from your own server, checked once a day and installed by the Owner from the Management Interface, or installed from a file the Owner picks there, with the progress printed. Needs the `min_spiffs.csv` partition table (*Minimal SPIFFS* in the Arduino IDE).
- [Branding](examples/Branding): a title, an SVG logo, a fixed light theme and a teal accent in your own CSS, on both web pages.
- [Diagnostics](examples/Diagnostics): a log handler printing the library's lines in its own format, and every minute the status, with why the device last started, and the Connection History.
- [Button](examples/Button): the board's BOOT button opens the Provisioning Portal on a short press, starts a Network Reset when held for 5 seconds and a Factory Reset when held for 10, acting when it's let go. It's polled from `loop()` without `delay()`, and the serial monitor says what letting go will do. Build with `-D BUTTON_PIN=<n>` for another pin.

## Supported hardware

- ESP32, ESP32-S3 and ESP32-C3, on Arduino-ESP32 core 3.x. The library is built against 3.3.12 (pioarduino `55.03.312-1`).
- Every change is built for all three, and every change on `main` is tested on a real ESP32, ESP32-S3 and ESP32-C3.
- ESP8266 and Arduino-ESP32 2.x are not supported.

## Security notes

- Wi-Fi passwords are stored in the ESP32's NVS flash as plain text. They're only encrypted at rest if you enable the ESP32's flash and NVS encryption.
- The Provisioning Portal's access point is open by default, and it's up while the Owner sets the device up. Anyone in range can use it then. Give it a password with `esp.portal().setPassword()` if that matters for your device; print the password on the device or its box.
- The Management Interface is served over plain HTTP, since a small device can't realistically serve HTTPS. Its HTTP Digest authentication keeps the password itself off the network, but anyone on the same network can read the pages. It assumes a trusted local network. Only a hash of its password is stored.
- Password-type Settings are stored in NVS as plain text too, under the same condition. They never go to a page or the logs, but the sketch can read them.
- Anyone in range of an open Provisioning Portal can read and change your Settings, and can replace or remove a password-type one, though not read it. If your Settings matter, give the portal a password. In the Management Interface, marked Settings are behind its login, and travel over plain HTTP like everything else on it.
- Moving and removing Saved Networks, saving Settings, and on the Management Interface adding a network, restarting and the resets, need a header that only the device's own pages send, so another web site can't make the Owner's browser do them.
- Passwords, password-type Settings included, never appear in the logs, the status or any page the device serves. They never reach a log handler either.
- Firmware updates come only over HTTPS and are only installed when signed with your Signing Key, which never goes on the device. Keep it off your repository and your build server's logs. The keys in this repository's `test/keys/` are public and only for its tests. [Firmware update security](docs/update-security.md) explains what the signature and HTTPS each protect, how to keep and change the Signing Key, and how certificate expiry and root changes affect devices over the years.
- An image installed from a file travels over plain HTTP like the rest of the Management Interface, but it's held to the same signature as one from your Update Server, so a changed or relabelled file is refused. Only the browser that asked for the one-time token can send it.
- An update can't brick a device by failing to start: until new firmware is confirmed, a restart goes back to the previous one. It does run whatever you signed, so a firmware that starts and connects but breaks something else stays.
- The Connection History holds the names of the networks the device joined or tried. The Management Interface shows it behind its login; the Provisioning Portal doesn't serve it.

## Versioning

The library follows [semantic versioning](https://semver.org/). From `1.0.0` on, a minor or patch release doesn't break sketches. The public API is what `EspManager.h` declares on `EspManager` and what its functions return and take: `esp.portal()`, `esp.networks()`, `esp.settings()` and the others, the Settings, events and status types, and their constants.

Not part of it, and free to change in any release:

- Headers under `core/`, `platform/` or `web/` included on their own, and anything in them that `EspManager` doesn't hand out.
- The hardware interfaces in `Platform` and the `EspManager(Platform&)` constructor, which exist for the tests.
- The web pages and the HTTP routes under `/api/`, which serve the built-in pages. Their JSON may change with the pages.
- Log lines and the exact texts of `toString()`.

## Development

Building, the tests (on your computer and on a board) and the code layout are described in [CONTRIBUTING.md](CONTRIBUTING.md), with the review checklist.

## Licence

MIT, see [LICENSE](LICENSE).
