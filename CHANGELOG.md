# Changelog

All notable changes to this project are documented here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses [semantic versioning](https://semver.org/). The API could change at any time during `0.x`; from `1.0.0` on, only a major release breaks sketches (see *Versioning* in the README for what the public API covers).

## [Unreleased]

## [1.2.0] - 2026-12-16

The update code and the web pages' request checks reorganised after an architecture review, with `check()` and `install()` now saying why they didn't start. Sketches written for 1.0 and 1.1 keep compiling; read *Changed* if a script posts to the Provisioning Portal or a sketch relies on `check()` refusing for memory at once.

### Added

- `esp.updates().check()` and `install()` return an `UpdateStart` saying why they didn't start: `NotReady` with a reason, `Busy`, `NothingAvailable`, or `Refused` with the `UpdateError` code (and the install condition's reason). It converts to `bool`, true when started, so sketches that test the result as before keep working (#72).

### Changed

- Every POST to the device's web pages needs the header `X-Requested-With: EspManager`, which the pages send, so another site's page can't make the Owner's browser post to the device. The Provisioning Portal's `POST /api/connect` now needs it too. Scripts that post to it must send the header (#70).
- Updates from the Update Server and uploaded files now go through the same checks in the same order: signature, version rules, `minimumVersion`, Public Key, OTA slot, space, an upload's memory, and the install condition last. When several fail, the error reported can differ from before: the install condition is no longer asked about an update that would be refused anyway, and an upload without a Public Key reports a version problem (`not-newer`, `version-invalid`, `too-old`) before `unsigned` (#73).
- Every check and download is now announced with `onUpdateStarting()` and waits for the next `process()`, also without a listener, and its memory test comes then. So `check()` and `install()` no longer refuse for memory at once: too little memory arrives through `onUpdateFailed()` (`LowMemory`), and the Management Interface's *Check for updates* answers 200 and shows the problem afterwards. With an `onUpdateStarting()` listener, an automatic check short of memory now waits a minute and tries again without `onUpdateFailed()`, like one without a listener, instead of failing and waiting a whole interval (#74).

### Fixed

- A change to the Saved Networks refused in the Management Interface (no `X-Requested-With` header) answered "Use the setup page.", the Provisioning Portal's words. It now says "Use the management page.", like the Management Interface's other refusals (#70).
- A sketch that reached `esp.updates()` for the first time after `begin()` had no Updates tab routes in the Management Interface (`/api/updates` answered 404). They are now there whenever `updates()` is first called (#72).

## [1.1.0] - 2026-12-14

Two additions and a fix, all compatible with 1.0 sketches.

### Added

- `esp.onUpdateStarting()` and `esp.onUpdateEnded()`, with an `UpdateActivity` of `Check` or `Download`, around each connection to the Update Server, so a sketch can pause its own TLS connections (MQTT, say) to leave memory for the update. With an `onUpdateStarting()` listener, the check or download starts on the next `process()`, after the listeners, and its memory test comes then; when it is still short, the check or download fails with `LowMemory` (an automatic check too, then waiting for the next interval) and `onUpdateEnded()` follows. Sketches without such a listener behave as before (#65).
- Every text parameter of the public API takes an Arduino `String` (or anything else with `c_str()`) and `F("…")` as well as a `std::string` or a string literal: `setHostname()`, `networks().save()`, `settings().addText()`, a text Setting's `set()`, `updates().setServer()`, `portal().setPassword()` and the others. Returned text stays `std::string`.

### Fixed

- Saving Settings a second time on the same page looked like nothing happened: the "Saved." note from the first save stayed. It now goes as soon as a Setting is changed and while saving, when the button says "Saving…", and comes back once the save is done. In the Management Interface and the Provisioning Portal.

## [1.0.0] - 2026-12-12

The first stable release: the public API described in the README's *Versioning* now follows semantic versioning. The library is also in the Arduino Library Manager, as EspManager32. The only code change since 0.11.0 is the fix below, found on a real device.

### Added

- The Arduino Library Manager lists the library as EspManager32 (`name=` in `library.properties`), because an unrelated ESP8266 library already uses the name ESPManager there. The header, the class and the PlatformIO name `richarddeweerd/EspManager` stay as they were (#61).

### Fixed

- In the half second between a Factory Reset and its restart, the Provisioning Portal no longer starts its access point because it finds no Saved Network (ESP-IDF logged `wifi_init_default: netstack cb reg failed`). While a restart is pending, `process()` only answers requests and delivers events (#67). The ESP32 driver also no longer calls `WiFi.disconnect()` when Wi-Fi is already off, which logged `ESP_ERR_WIFI_NOT_INIT` just before that restart.

## [0.11.0] - 2026-12-09

The last release before 1.0.0: the API review, `disconnect()`/`reconnect()`, static addresses from the web, and updates that cope with a device short of memory.

### Added

- README *Memory for updates*: how much heap a check and a download use (measured on the rig: 63–64 KB and 70–73 KB), what to do when memory is tight, and leaner mbedtls settings for pioarduino's `custom_sdkconfig` (#65). `test_hw_ota` prints the figures on every run.
- `esp.updates().setMinFreeMemory(freeHeap, largestBlock)` sets the memory a check or a download needs before it starts; `System::largestFreeBlock()` reports the largest free block (#64).
- `esp.disconnect()` and `esp.reconnect()` (#58): leave the network and stay `Idle` without retrying, until `reconnect()` or a network the Owner sets up in the Provisioning Portal. `onDisconnected(None)` follows if the device was connected; the time doesn't count towards `setOpenAfterFailingFor()`, and `waitForConnection()` returns `false` at once meanwhile.
- README *Versioning*: what the public API covers from `1.0.0` on.
- `scripts/build-examples-arduino.sh` builds every example with `arduino-cli` and Arduino-ESP32 3.3.12, the version PlatformIO builds with, using the *Minimal SPIFFS* partition scheme for the update example; CI runs it for the three boards (#59).
- The Time Section from `esp.ntp().ownerCanEdit()` starts with a *Network time* checkbox (key `time-enabled`), so the Owner can switch Network Time on or off. It's ticked when the sketch called `enable()`; an Owner's different choice overrides `enable()`/`disable()` until a Settings Reset. `esp.ntp().enabled()` reports what's in effect (#60, US18.9.1).
- `esp.onNetworksChanged()`: the Saved Networks changed, from the sketch, either web site, a Network Reset or a Factory Reset. Not called when the list loads at `begin()`, or for a change that leaves it as it was (#55, US12.2.3).
- Static addresses from the web (#54, US13.2.1, US13.2.2). The Provisioning Portal's network screen and the Management Interface's *Add network* sheet have a *Static IP address* checkbox with IP address, gateway, subnet mask and two DNS servers. `/api/connect` and `/api/networks/add` take `addressing=static` with `ip`, `gateway`, `subnet`, `dns1`, `dns2`; the portal tests the network with that address before saving it. Refusals answer `static-ip-missing`, `subnet-invalid` or `address-invalid` (text that isn't IPv4). `GET /api/networks` lists a network's `ip` when it has a static address.

### Changed

- An update check now needs memory too (#64): a check or a download starts only with 72 KB of heap free (up from 40 KB, and only for downloads), about what one uses at its peak, and a free block of at least 20 KB, since TLS needs one contiguous record buffer and total free heap says little about that. An upload from the Management Interface keeps 40 KB. Without it, `check()` fails with `LowMemory` (`/api/updates/check` answers `low-memory`), `install()` as before, and an automatic check waits a minute and tries again without `onUpdateFailed()`.
- The members `EspManager` drives are no longer public (#58): `begin()`, `process()`, `start()`/`stop()` on `esp.portal()`, `settingChanged()`, `esp.settings().check()`/`missingRequired()`/`apply()`/`reset()`/`load()`, `esp.networks().load()`, `esp.connectionHistory().record…()`, `esp.management().addRoute()`, and `attach()`/`addRoutes()`/`writeStatus()`/`writeJson()` on `esp.updates()`. Use `esp.startPortal()`, `esp.stopPortal()` and `esp.settingsReset()` instead; calling `esp.portal().start()` skipped the wait for a running update.
- The setters on `esp.portal()` and `esp.ui()` that check nothing (`setTimeout()`, `setRestartOnTimeout()`, `setOpenAfterFailingFor()`, `setCaptivePortal()`, `setMinSignal()`, `setTheme()`, `setCss()`) return the object, so calls can be chained.
- Picking an open network in the Provisioning Portal shows the network screen (with the address option) before connecting, instead of connecting at once.

### Fixed

- A Saved Network refused for its static address now reports `static-ip-missing` or `subnet-invalid`, not `password-invalid`.
- An update check, download or upload on a device short of memory now fails with `LowMemory` at once, instead of after the TLS handshake: the 4 KB read buffer is allocated before anything is opened (#62).
- A TLS handshake that runs out of memory now fails with `LowMemory` instead of `ServerUnreachable`, which pointed at the network or the server. The update log adds the free heap and the largest free block measured when the connection failed (#63).

## [0.10.0] - 2026-12-03

The Owner can install firmware from a file in the Management Interface, with the same checks as an update from a server.

### Added

- Installing firmware from a file (#50, #51, #52, ADR 0010).
  - `esp.updates().allowUpload()` (off by default, before `begin()`) and `setUploadPort(port)` (8080 by default, 1024–65535). Upload works with or without `setServer()`.
  - `POST /api/updates/upload` in the Management Interface takes the Manifest's fields and checks them before any image byte arrives: the `manifestSignature` for the device's channel (or `allowUnsigned()`), a newer version or an agreed downgrade, `minimumVersion`, the install condition, the slot size, free heap and a second OTA slot. It answers `{"port":…,"token":"…"}`, a one-time token valid for 60 s and only for the browser that asked; refusals answer the error code, or `not-newer`.
  - New state `UpdateState::Receiving`, new history method `UpdateMethod::Upload` (`"upload"`). An upload raises `onUpdateStarted`, `onUpdateProgress`, `onUpdateCompleted` or `onUpdateFailed` like a download, then installs, restarts and waits for confirmation the same way. A failed upload leaves the running firmware alone and puts back an update the server offered.
  - `GET /api/updates` and `DeviceStatus.update` report `upload`; `HttpRequest` has the client's `remoteIp`; `UpdateDriver` has `receive()`.
  - The ESP32 receives the image on the upload port in the update task, so `loop()` keeps running: `POST /upload?token=<token>` with the image as the body and `Content-Length` set to its size, from the same address as the first request. Anything else on that port is closed without an answer. It streams the image into the other OTA slot and hashes it as a download does, answers 200 once every byte is written, and lets the Management Interface's page (`http://<host>` on port 80) read the answer across ports, preflight included.
  - The Management Interface's *Updates* tab has *Install from file* when uploads are allowed, also on a device without an Update Server (then the tab shows only that). The Owner picks the `.bin` and its `.json` Manifest, both at once; the page checks the pair (size, Manifest fields), shows the version, notes and a downgrade warning, and sends the image while showing its progress. Refusals show in the sheet; the last install is listed as *from a file*.
- The README's *Installing from a file* explains `allowUpload()`, what the Owner does, the checks, the upload port and why it must be reachable from the browser (not through a reverse proxy). `docs/update-security.md` adds what an upload checks and what someone with the management password can install. `examples/Updates` allows uploads (#53).

### Fixed

- A firmware download no longer holds up `loop()` while the other slot is erased: the ESP32 erases each sector just before writing it, instead of the whole image at the start, which stalled both cores for about 0.7 s on the rig's ESP32-S3 (#53).

## [0.9.0] - 2026-12-02

The install condition guards every install, also one the Owner starts.

### Changed

- `setInstallCondition()` now guards every install, not only automatic ones. `install()` and the Owner's *Install update* in the Management Interface are refused while the condition returns false: `install()` returns false, `onUpdateFailed` gets the new `UpdateErrorCode::Blocked` (`"blocked"`), the refusal is logged and the update stays available, so it can be installed once the condition allows. Before, an install by hand skipped the condition. Automatic installs still wait quietly. A refusal isn't an install attempt, so `lastResult()` and the stored history keep the last real one. If your sketch relied on installing by hand past its condition, remove the condition first (`setInstallCondition(nullptr)`).

### Added

- `setInstallCondition([](std::string& reason) { ... })`: a condition that can say why it refuses, such as "heating is on" (at most 64 characters). `UpdateError::reason` carries it, the log records it, `POST /api/updates/install` answers `{"error":"blocked","reason":"…"}`, `GET /api/updates` reports it in `lastError.reason`, and the *Updates* tab shows it. `setInstallCondition(nullptr)` removes a condition.

### Fixed

- `POST /api/updates/install` says why a refusal happened also when the same refusal happened before; it answered `busy` the second time.

## [0.8.0] - 2026-12-01

Tools and documentation for running firmware updates over the years; no change on the device.

### Added

- `docs/update-security.md`: what the signature and HTTPS each protect on a firmware update, the device's checks in order, keeping, losing and rotating the Signing Key (a bridge release to a new address), what the device's HTTPS checks and doesn't (no dates, no revocation), and how certificate expiry, intermediate changes and root changes (Let's Encrypt's ISRG Root X1 until 2030 and its Generation Y roots) affect devices, with `setRootCa()` as a way to choose the roots yourself.
- `sign-firmware.py` writes a note on the certificate roots built into each image it signs, `<channel>.roots.txt` next to the Manifest: every root in the firmware's certificate bundle with when it expires and when root programs stop trusting it for HTTPS, and a summary of the ones that are removed, past that date or ending within 3 years (and whether its dates are over a year old). With `--server URL` it fetches the Update Server's certificate chain and stops signing when it ends at a root the firmware lacks, checked the way the device checks it; `--root-ca FILE` for sketches that use `setRootCa()`. `sign-firmware.py roots` prints the note without signing. The dates come from `scripts/root-cas.json`, made by `scripts/update-root-cas.py` from the CCADB and Mozilla's root lifecycle schedule.

### Changed

- The README and `docs/update-server.md` point to the released Update Server, [esp-manager-server](https://github.com/richarddeweerd/esp-manager-server) 0.1.0 (`ghcr.io/richarddeweerd/esp-manager-server`).

## [0.7.0] - 2026-11-29

Signed Manifests and downgrades.

### Changed

- Signed Manifests (#48): the signature now covers what the device decides on. `manifestSignature` signs a fixed text built from the Manifest's `version`, `size`, `sha256`, `minimumVersion`, `downgradeFrom`, `notes` and the device's own Update Channel, and the device checks it right after fetching the Manifest, before it downloads anything. An old signed image relabelled as a newer version, or a Manifest signed for another channel, is refused with `SignatureInvalid`. With a Public Key set, a Manifest without `manifestSignature` (written by the 0.6.0 script) is refused with `Unsigned`: sign your Manifests again. The image's own `signature` is no longer checked; the signed `sha256` pins the image.
- `scripts/sign-firmware.py sign` (#48) takes `--channel` (default `stable`, which also names the file it writes) and writes `manifestSignature`, plus the old `signature` for devices on 0.6.0 unless `--no-legacy-signature`. `scripts/sign-firmware.py statement` prints the bytes a Manifest's signature covers.

### Added

- Downgrades (#48): `esp.updates().allowDowngrade()` lets a Manifest offer an older version, when its signed `downgradeFrom` names the installed version exactly (`sign-firmware.py sign --downgrade-from 1.1.0,1.1.1`, at most 8 versions, each newer than `--version`). `UpdateInfo`, `available()`, `lastResult()`, `esp.status().update` and `GET /api/updates` report `downgrade`, and the history record keeps it (a new key, `downgrade`, in `espmgr-ota`).
- The Management Interface's *Updates* tab shows a downgrade as *Downgrade to x.y.z*, warns that settings saved by the newer firmware may not be understood by the older one, and labels the button *Install downgrade* (#49).
- `docs/update-server.md` (#49): setting up an Update Server with ordinary web servers, behind a reverse proxy or with your own certificate authority; preparing, publishing and promoting releases; and the contract for writing your own server: the layout, every Manifest field, the Signed Statement byte by byte, and how to check a Manifest with `openssl` or Python. The README links it, and the ready-made server in development, [esp-manager-server](https://github.com/richarddeweerd/esp-manager-server).
- `test_hw_ota` (#48) refuses a relabelled Manifest and one signed for another channel before downloading, with the real ECDSA check, and an image that doesn't match the signed SHA-256 after downloading.

## [0.6.0] - 2026-11-28

Firmware updates.

### Added

- Firmware updates, core (#44): `esp.updates()` checks the Update Server's Manifest (`setServer()` + `setChannel()`, `stable` by default, fetching `<server><channel>.json`), compares versions by SemVer against `esp.setFirmwareVersion()`, and installs a newer image after checking its size, SHA-256 and ECDSA P-256 signature (`setPublicKey()`; without one installs are refused unless `allowUnsigned()`). `setRootCa()`, `addHeader()`, `setAutoCheck()` (off), `setCheckInterval()` (24 hours), `setInstallPolicy(Notify|Install)`, `setInstallCondition()`, `setRestartAfterInstall()`, `confirmManually()`/`markValid()`, `check()`, `install()`, `state()`, `available()`, `progress()`, `lastResult()`. New firmware is confirmed once it connects or has run for 10 minutes; a rolled-back update is reported. Events `onUpdateAvailable`, `onUpdateStarted`, `onUpdateProgress`, `onUpdateCompleted`, `onUpdateFailed`; `esp.status().update` and `GET /api/status` report it. The whole part is created by the first `esp.updates()` call, so sketches without updates don't carry it.
- Firmware updates on the ESP32 (#45): HTTPS through `esp_http_client` with the platform's certificate bundle (or only `setRootCa()`), at most 3 redirects and only to `https://`; the image streams into the other OTA slot while its SHA-256 is computed; ECDSA P-256 signatures checked with mbedtls; the bootloader rolls back firmware that isn't confirmed. A sketch with updates is about 200 KB larger than one without, so it needs bigger app slots than the default partition table gives: `board_build.partitions = min_spiffs.csv` (two 1.9 MB slots).
- Firmware updates in the Management Interface (#46): an *Updates* tab once a server is set, with the installed and available version, release notes, *Check for updates*, *Install update*, progress through downloading, verifying, installing and restarting, and the last update. `GET /api/updates`, `POST /api/updates/check` and `/install`. `esp.updates().ownerCanEdit()` adds an "Updates" Section to the Settings (automatic checks, interval in hours, install policy, channel), shown in the Management Interface after `editableInManagement()`.
- `scripts/sign-firmware.py` (#47): `new-key` makes a Signing Key and prints its Public Key; `sign` signs a firmware image and writes its Manifest. It needs only Python 3 and `openssl`.
- `examples/Updates` (#47): daily checks against your own Update Server, installed by the Owner from the Management Interface, with the progress printed. The README has a firmware updates guide. `scripts/build-examples.sh` builds sketches that ask for `min_spiffs.csv` with new `<board>-ota` environments.
- An on-device test of firmware updates (#47), `test_hw_ota`: on the test rig the board refuses a badly signed image, installs a new version over HTTPS, confirms it, and is rolled back by the bootloader from one that doesn't confirm. `scripts/run-hw-tests.py` serves the updates, signed with the test-only keys in `test/keys/`.

## [0.5.0] - 2026-11-12

Network Time.

### Added

- Network Time (#41): `esp.ntp()` syncs the clock from NTP servers once the station is connected. Off until `enable()`; three servers (`pool.ntp.org`, `time.google.com`, `time.cloudflare.com` by default, `setServer()`, `addFallbackServer()`, `useDhcpServer()`), a POSIX time zone (`setTimezone()`, `UTC0` by default, applied at once), `setSyncInterval()` (1 hour by default), `sync()`, `synchronised()` and `lastSync()`. `esp.onTimeSynced()` and `esp.onTimeSyncFailed()` (no answer within 30 s); `esp.status().time` and `GET /api/status` report it. It never blocks `process()` and never touches the Wi-Fi connection.
- The Owner's time zone (#42): `esp.ntp().ownerCanEdit()` adds a "Time" Section to the Settings, with a list of named zones (the phone's own preselected) and a *Daylight saving time* checkbox for zones that have it; `ownerCanEditServers()` adds two NTP server fields, and `editableInManagement()` shows the Section in the Management Interface. The Owner's zone overrides `setTimezone()` until a Settings Reset.
- The Management Interface's Status tab shows a *Time* group with *Synchronise now* (`POST /api/time/sync`) while Network Time is on, and "Recent events" in local time once the clock is synchronised.
- `examples/NetworkTime` (#43): Network Time with the Owner's time zone, printing the local time every minute. The README has a Network Time guide, and the hardware test syncs through the test rig.

## [0.4.0] - 2026-11-12

A new example for the device's name and the Provisioning Portal's password.

### Added

- `examples/DeviceName`: a name prefix for the device and a password for the Provisioning Portal.

## [0.3.0] - 2026-11-11

Branding for the web pages.

### Added
- Branding (EP15): `esp.ui()` sets a title (`setTitle()`), a logo (`setLogo()`, SVG, PNG, JPEG or WebP), a theme (`setTheme()`, light, dark or following the phone) and a CSS string (`setCss()`) for both web pages, at any time. Both sites serve them at `GET /api/ui`, `GET /custom.css` and `GET /logo` (#38).
- Both web pages show the Branding: the title as their heading, with the built-in one below it, the logo in the header and as the tab icon, the theme, and the Developer's CSS after their own. Their dark colours now hang off `data-theme="dark"` on `<html>`, which the Developer's CSS can use too (#39).
- A new example, `Branding`, and a guide to the title, logo, theme and the supported custom properties in the README (#40).

## [0.2.0] - 2026-11-10

Settings for the Owner to fill in, and diagnostics.

### Added
- Settings (EP06): `esp.settings()` declares text, password, number, checkbox and select Settings, in Sections, each with validation (`.required()`, `.maxLength()`, `.range()`, `.option()`, `.validate()`). Values are stored in NVS only when they differ from the default. `esp.onSettingChanged()` reports changes, `esp.settings().complete()` says whether required ones are filled in, and `esp.settingsReset()` now returns them to their defaults. The Provisioning Portal shows them during first setup, one screen per Section, and from its list of Saved Networks afterwards, through `GET /api/settings`, `POST /api/settings` and `POST /api/settings/check`. Settings marked `.editableInManagement()` appear in a *Settings* tab in the Management Interface, whose Device tab also has a Settings Reset, `POST /api/settings-reset`. A new example, `Settings`, and a guide in the README (#29, #30, #31, #32).
- Log handler: `esp.setLogHandler(fn)` sends the library's log lines to the sketch instead of `Serial`, as an `espmgr::LogEntry` with the level, time, tag, message and finished line; `nullptr` goes back to `Serial`. It doesn't change the level, which `esp.setLogLevel()` still sets (#33).
- Device status: the DNS server and why the device last started (power-on, reset button or USB, software restart, crash, watchdog, brownout or deep sleep), in `esp.status()` (`dns`, `resetReason`) and on the status pages (#34).
- Connection History: `esp.connectionHistory().entries()` lists the most recent connection events, oldest first: started, connected (SSID, signal, channel), connect failed (SSID, reason) and disconnected (reason), each with the time since start-up. 20 are kept by default, `setCapacity()` before `begin()` changes it (0 to 50). It's kept in RAM, so a restart clears it (#35).
- The Management Interface's Status tab lists the Connection History as *Recent events*, newest first, from `GET /api/history`. The Provisioning Portal doesn't serve it (#36).
- A new example, `Diagnostics`, and a guide to the log handler, the status and the Connection History in the README (#37).

## [0.1.0] - 2026-11-01

The first release: connecting, setup from a phone and an optional management page, for ESP32, ESP32-S3 and ESP32-C3 on Arduino-ESP32 core 3.x.

### Added
- `EspManager` with `begin()`, which returns at once, and `process()`, which does all the work from `loop()` without blocking.
- Connecting: `process()` connects to the Saved Networks and reconnects after a lost connection. Each attempt scans and joins the first Saved Network in range (or tries the first one, in case it's hidden), and gives up after 20 s. `esp.state()` is `Idle`, `Connecting`, `Connected` or `Waiting`; `esp.lastFailure()` and `espmgr::toString(FailureReason)` say why the last attempt failed (#7, #8).
- Retrying with exponential backoff, 1 s up to 5 min with random variation; `esp.setRetryDelays()` changes the limits (#8).
- `esp.waitForConnection(timeoutMs)`: an opt-in wait that keeps calling `process()` (#9).
- Saved Networks in NVS through `esp.networks()`: up to 5 by default (`setMaxNetworks()`, 1 to 20), tried in the Owner's order. `save()` puts a new SSID on top and updates a known one in its place, and refuses a new one when the list is full; `remove()`, `move()`, `count()`, `contains()`, `full()` and `list()`. DHCP, or a static address per network. Networks are validated before they're saved (#6, #7, #18, #21).
- Hostname `esp-<last 6 hex digits of the MAC>` by default; `esp.setHostname()`, `esp.setNamePrefix()` and `esp.hostname()` (#10).
- Provisioning Portal: an access point with a setup page, opened by itself when there's no Saved Network, or with `esp.startPortal()`; `esp.stopPortal()` and `esp.portalState()`. The page lists the networks in range from a scan, offers "Other network…" for a hidden one, and tests a network before saving it, with "Save anyway" for one that's out of range. It warns that the phone may drop off for a moment while the device tests, and picks up the result when the phone is back. With Saved Networks it opens on their list, where the Owner reorders or removes them. Settings on `esp.portal()`: SSID, WPA2 password, inactivity timeout, reopening, opening after failing to connect, the captive portal and the minimum signal (#11–#15, #21).
- Captive portal: phones that join the access point open the setup page by themselves (#13).
- Management Interface, off by default: `esp.management().enable()` turns on a page on the device's address in the Owner's network, behind HTTP Digest authentication, with Wi-Fi (move, remove and add Saved Networks), Status and Device (restart and resets) tabs. The Provisioning Portal asks the Owner for its password; only a hash is stored. `setUser()`, `setRealm()` and `setPassword()` (#17, #19, #21).
- Device status: `esp.status()` and `esp.setFirmwareVersion()`, shown in the Provisioning Portal and the Management Interface (#16).
- Resets and restart: `esp.networkReset()`, `esp.settingsReset()` (nothing to reset until Settings exist), `esp.factoryReset()` and `esp.restart()` (#19).
- Scanning for sketches: `esp.startScan()`, `esp.scanComplete()` and `esp.scanResults()`, with the same cleaned-up list as the setup page (#14).
- Events: `onConnected`, `onDisconnected`, `onConnectFailed`, `onConnectionStateChanged`, `onPortalStarted`, `onPortalStopped` and `onProvisioningCompleted`, each taking any number of listeners, which are only called from inside `process()` (#5).
- Logging to `Serial`, off by default: `esp.setLogLevel()` with `Error`, `Warn`, `Info`, `Debug` or `Verbose`. Passwords are never logged (#4).
- Examples: `Basic`, and `Button`, which opens the Provisioning Portal on a short press of the BOOT button and starts a Network Reset or Factory Reset when it's held (#20).
- Hardware interfaces (`WifiDriver`, `Storage`, `Clock`, `HttpServer`, `LogSink`, `System`) with ESP32 implementations, fakes and host unit tests, plus on-device tests and the scripts to build and run them (#3, #28).

[Unreleased]: https://github.com/richarddeweerd/esp-manager/compare/v1.2.0...HEAD
[1.2.0]: https://github.com/richarddeweerd/esp-manager/compare/v1.1.0...v1.2.0
[1.1.0]: https://github.com/richarddeweerd/esp-manager/compare/v1.0.0...v1.1.0
[1.0.0]: https://github.com/richarddeweerd/esp-manager/compare/v0.11.0...v1.0.0
[0.11.0]: https://github.com/richarddeweerd/esp-manager/compare/v0.10.0...v0.11.0
[0.10.0]: https://github.com/richarddeweerd/esp-manager/compare/v0.9.0...v0.10.0
[0.9.0]: https://github.com/richarddeweerd/esp-manager/compare/v0.8.0...v0.9.0
[0.8.0]: https://github.com/richarddeweerd/esp-manager/compare/v0.7.0...v0.8.0
[0.7.0]: https://github.com/richarddeweerd/esp-manager/compare/v0.6.0...v0.7.0
[0.6.0]: https://github.com/richarddeweerd/esp-manager/compare/v0.5.0...v0.6.0
[0.5.0]: https://github.com/richarddeweerd/esp-manager/compare/v0.4.0...v0.5.0
[0.4.0]: https://github.com/richarddeweerd/esp-manager/compare/v0.3.0...v0.4.0
[0.3.0]: https://github.com/richarddeweerd/esp-manager/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/richarddeweerd/esp-manager/compare/v0.1.0...v0.2.0
[0.1.0]: https://github.com/richarddeweerd/esp-manager/releases/tag/v0.1.0
