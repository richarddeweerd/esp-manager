# Firmware update security: signing, HTTPS and keeping them working

This guide is for the Developer. It explains the two protections around firmware updates, what each one checks and what it doesn't, and what you need to do over a product's lifetime so devices in the field keep updating: looking after the Signing Key, and following the certificates the device's HTTPS depends on.

How to set up updates is in the [README](../README.md#firmware-updates), and how to run an Update Server is in [Setting up an Update Server](update-server.md). This guide describes EspManager 0.7.0 and later, built with Arduino-ESP32 3.3 (the version this library is tested with).

Contents:

- [Two layers](#two-layers)
- [Signing](#signing)
- [The Signing Key over the years](#the-signing-key-over-the-years)
- [HTTPS on the device](#https-on-the-device)
- [Certificates over the years](#certificates-over-the-years)
- [The roots note with each release](#the-roots-note-with-each-release)
- [What an attacker can do](#what-an-attacker-can-do)
- [Checklist](#checklist)

## Two layers

An update is protected twice, and the two do different jobs:

- **The signature** decides *what* a device installs. Every Manifest is signed with your Signing Key, which stays where you build firmware and never goes on the device or the server. The device checks it with the Public Key built into the firmware. Nothing else can make a device install an image: not the server, not the network, not a valid certificate.
- **HTTPS** decides *who the device talks to*. It keeps the Manifest and the image private on the way, keeps a device token (`addHeader()`) secret, and stops someone on the network from answering in the server's place.

Because of the signature, HTTPS failing is not a way to get firmware onto a device. What HTTPS failing does allow is mostly holding back updates and reading what the device fetches. The rest of this guide comes back to that split often: **the signature protects the device, HTTPS protects the update channel.**

## Signing

### What is signed

`scripts/sign-firmware.py sign` writes a Manifest with a `manifestSignature`: ECDSA P-256 over the SHA-256 of the *Signed Statement*, a fixed text that holds

- the version, the image's size and SHA-256,
- the **channel** the Manifest is for,
- `minimumVersion` and `downgradeFrom`, when given,
- the release notes.

The exact bytes are in [The Signed Statement](update-server.md#the-signed-statement). The image `url` is not signed: the image is pinned by its SHA-256 instead, so the server may serve it from anywhere.

Since the channel is signed, a Manifest made for `beta` is refused on `stable`. Since the version is signed, an old build can't be relabelled as a new one. Since the notes are signed, what the Owner reads in the Management Interface is what you wrote.

### What the device checks, in order

1. The Manifest is fetched over HTTPS (see [below](#https-on-the-device)) and must be at most 4 KB and read correctly (`ManifestInvalid`).
2. **The signature**, before anything in the Manifest is used: none gives `Unsigned`, a wrong one `SignatureInvalid`. Nothing is downloaded.
3. The version: newer than the installed one (or a signed downgrade that names the installed version, when the sketch calls `allowDowngrade()`), and the installed one at least `minimumVersion` (`TooOld`).
4. Room for the image, enough memory, two OTA slots.
5. The image is downloaded straight into the other slot while its SHA-256 is computed. Its size and SHA-256 must be the signed ones (`SizeMismatch`, `HashMismatch`), or the slot is never booted.
6. After the restart the new firmware is *pending* until it connects to a Saved Network or has run for 10 minutes (or your sketch calls `markValid()` after `confirmManually()`). A restart before that rolls back.

**Installing from a file** (`allowUpload()`) goes through the same steps, without the first: the Owner's browser sends the Manifest's fields to the Management Interface, which checks 2 to 4 (and the install condition) before it opens the upload port. Step 5 then hashes the image as it arrives over the local network instead of from the server, and step 6 is the same. The upload itself is plain HTTP, like the rest of the Management Interface, so HTTPS protects nothing there; the signature still decides what is installed. Someone on the local network who has the management password can install any release you signed for the device's channel (a newer one, or a downgrade you signed for its version), and nothing else. The upload port only accepts the browser that asked for the token, once, within 60 seconds.

Without `setPublicKey()`, every install is refused, unless the sketch calls `allowUnsigned()`, which is for the bench only and logs a warning at `begin()`.

Devices on 0.6.0 checked a different signature, over the image alone. `sign-firmware.py` still writes it by default; leave it out (`--no-legacy-signature`) once no such devices are left. EspManager 0.7.0 and later ignore it.

## The Signing Key over the years

The Signing Key is a plain ECDSA P-256 key. It has **no expiry date** and nothing on the device ever checks one. It stays valid until you stop using it, which makes looking after it the main job.

### Keeping it

- Keep it **off the repository**, out of build logs, and off the Update Server. A CI system that signs releases holds it as a protected secret, available only to protected tags or branches (the [esp-manager-server examples](https://github.com/richarddeweerd/esp-manager-server/tree/main/examples) show GitLab and GitHub).
- Keep **two offline copies**, for example an encrypted USB stick and a password manager. Read the next section first: losing the key is worse than it sounds.
- Note which Public Key each product uses. `sign-firmware.py new-key` prints it; `openssl ec -in signing-key.pem -pubout` prints it again later.

### Losing it

A device accepts exactly one Public Key, the one in its running firmware. **If the Signing Key is lost, those devices can never be updated over the air again**: there's no way to make a Manifest they accept, and no way to give them a new key except over the air. What's left is flashing them by cable.

### Changing it (rotation)

A key is changed with a **bridge release**, signed with the old key, that carries the new Public Key. Each device installs the bridge with the key it has, and from then on checks releases with the new one.

1. Make the new key: `sign-firmware.py new-key new-signing-key.pem > new-public-key.pem`.
2. Build a release with the new Public Key in `setPublicKey()`, and a **new update address** in `setServer()`. With [esp-manager-server](https://github.com/richarddeweerd/esp-manager-server), that's a new product created with the new Public Key, since a product's key can't be changed. With a plain web server, a new folder.
3. Sign that release with the **old** key and publish it at the **old** address.
4. Publish later releases at the new address, signed with the new key.
5. Leave the bridge in place at the old address for as long as devices may still come online on older firmware. A device that has been off for two years installs the bridge first, then finds the newer releases at the new address. Removing the bridge strands such a device.

The new address is what makes this safe. A device on the new key never asks the old address again, and a device on the old key never sees a Manifest it can't check.

### If the key is stolen

Someone with the Signing Key can sign anything, but they still need to deliver it: through your Update Server, or by answering in its place, which also needs HTTPS to fail (see [What an attacker can do](#what-an-attacker-can-do)). Rotate at once, with a new key and a new address, and publish the bridge. Devices that installed the bridge are safe again. Until a device does, it trusts the stolen key, so make the bridge the current release on every channel and keep the server's HTTPS in good order.

## HTTPS on the device

### What is checked

- **The certificate chain** must lead to a trusted root:
  - by default, a root in the **certificate bundle** that Arduino-ESP32 builds into the firmware, which is Mozilla's list of public CAs at the time that Arduino-ESP32 version was made;
  - with `setRootCa(pem)`, only the certificate(s) in that PEM text, and none of the public ones.
- **The host name**: the name or IP address in `setServer()` (and in the image URL) must be in the certificate's *Subject Alternative Name*.
- **Every redirect** goes to `https://` again, at most 3 times.

### What isn't checked

- **Dates.** Arduino-ESP32 builds mbedTLS without date checks (`MBEDTLS_HAVE_TIME_DATE` is off for the ESP32, ESP32-S3 and ESP32-C3 in Arduino-ESP32 3.3), so neither a certificate's *not before* nor its *not after* matters to the device. This is deliberate: a device often doesn't know the time when it checks for updates, and with date checks one that lost its clock would refuse every certificate. It holds with or without Network Time.
- **Revocation.** There's no OCSP or CRL check. A revoked certificate works on the device until it's replaced on the server.

So the device's trust rests on the CA and the host name, not on time. That shapes everything in the next section.

### When it fails

A certificate the device doesn't accept fails the check with **`ServerUnreachable`**, the same as a server that's down: the TLS handshake is where the device first talks to the server. To tell them apart, turn on the core's error log (`-DCORE_DEBUG_LEVEL=1` or higher in `build_flags`): ESP-IDF then logs the TLS error on `Serial`, such as a failure to verify the server's certificate.

## Certificates over the years

Four things change over a product's life. Only one of them can cut devices off, and that one needs planning.

### The server's certificate expires: no effect on devices

Since dates aren't checked, an expired certificate doesn't stop updates. Renew it anyway: browsers refuse it, and so do your own tools. esp-manager-server in `acme` mode renews its own, as do Caddy, Traefik and certbot.

Lifetimes are getting shorter. Let's Encrypt's default goes from 90 to 64 days on 10 February 2027 and to 45 days on 16 February 2028 ([Let's Encrypt](https://letsencrypt.org/upcoming-features/)), and the industry limit becomes 47 days from March 2029. That makes no difference to devices. It only makes automatic renewal a must: check that yours renews by itself, and don't renew on a fixed calendar.

### The intermediate changes: no effect on devices

Let's Encrypt picks one of several intermediates for each certificate, and replaces them every few years. The device only needs the chain to lead to a root it trusts, so this doesn't matter, **as long as the server sends the whole chain** (the full-chain file, not just the certificate). ACME clients do that by default.

### A root in the device's bundle expires: no effect on devices

The bundle holds each root's name and public key, not its dates, and dates aren't checked anyway. A root that has passed its *not after* still works on the device.

### The root changes: this one needs planning

The bundle is fixed when the firmware is built. **A device trusts the roots in the bundle of the firmware it runs**, from the Arduino-ESP32 version that firmware was built with. Two things can then go wrong:

- **The server moves to a root that an old firmware's bundle doesn't have.** Devices still running that old firmware can't reach the server, so they can't install the firmware that would fix it. They're stranded until someone flashes them by cable.
- **A new Arduino-ESP32 drops a root that the server's chain still ends at.** Firmware built with it can't reach the server. That firmware connects to Wi-Fi, so it's confirmed as working, and it never sees another update.

The roots Let's Encrypt uses, as of November 2026 ([Chains of Trust](https://letsencrypt.org/certificates/)):

| Root | Key | Trusted by root programs until | Notes |
|---|---|---|---|
| ISRG Root X1 | RSA 4096 | 4 June 2030 | In Arduino-ESP32 3.3's bundle. The end of the default chains. |
| ISRG Root X2 | ECDSA P-384 | 4 September 2035 | In Arduino-ESP32 3.3's bundle. Cross-signed by X1. |
| Root YR, Root YE | RSA 4096, ECDSA P-384 | not yet trusted | The "Generation Y" roots of 2025, cross-signed by X1 and X2. Not in Arduino-ESP32 3.3's bundle. |

Today, certificates come from Generation Y intermediates, but the default chain still ends at ISRG Root X1 through the cross-signs, which is why devices built with Arduino-ESP32 3.3 accept them. The 2030 date for X1 is when browsers' root programs stop trusting it (Mozilla removes roots whose keys are older than 15 years). After it, an Arduino-ESP32 built from Mozilla's list won't have X1. **Somewhere around 2030, then, both risks above become real for Let's Encrypt**: new Arduino-ESP32 versions will expect chains to end at a Generation Y root, while firmware built today only knows X1 and X2. Other public CAs go through the same cycle on their own schedules.

How to stay ahead of it:

1. **Release at least once a year, built with the current Arduino-ESP32.** Every release carries the bundle of the Arduino-ESP32 it was built with, so a rebuild with the old toolchain changes nothing: upgrade it first. A year, not longer, because the window can be short: a new root has to reach Mozilla's list, then ESP-IDF, then Arduino-ESP32, then your firmware, then your devices, all before the CA stops serving chains to the old root, and devices themselves take months to follow (an Owner with the `Notify` policy installs when they get to it, a device that's off doesn't check). A yearly release leaves at least one chance inside that window; every two years can miss it. What counts is what devices *run*, not what you published: devices that stopped updating show it in `lastResult()` and on their Management Interface's *Updates* tab, and esp-manager-server's download counts show how much of the fleet picks up each release.
2. **Check every release against the real chain.** Sign with `--server` (see [below](#the-roots-note-with-each-release)), which refuses an image that couldn't reach your Update Server. When you upgrade Arduino-ESP32 or your CA announces a change, also flash a board with the new build and let it check the server: a wrong root shows up at once as `ServerUnreachable`.
3. **Follow your CA's announcements.** For Let's Encrypt, the [API announcements](https://community.letsencrypt.org/c/api-announcements/18) category, and the dates on the [Chains of Trust](https://letsencrypt.org/certificates/) page.
4. **When a root change is coming, release before it.** Once an Arduino-ESP32 version ships the new root, release firmware built with it while the old chain still works. Devices install it over the old chain and are ready for the new one.
5. **When the roots note warns about your server's root**, plan the move then, not at the next yearly release.
6. **Or take the roots into your own hands**, with `setRootCa()`, below: an Update Server on its own hostname with a certificate from your own CA, valid for 20 years or more, takes public roots out of the picture. Worth the work for devices you can't count on updating.

### Choosing the roots yourself with `setRootCa()`

`setRootCa(pem)` replaces the bundle with your own list, so a new Arduino-ESP32 can't drop a root you rely on. The PEM text may hold several certificates one after the other, and the device trusts each of them. Two ways to use it:

- **Your own CA** ([Option C](update-server.md#option-c-your-own-certificate-authority) in the server guide). Its lifetime is entirely yours: since the device doesn't check dates, a CA made today keeps working on devices for as long as you keep its key. Keep the CA key offline. To move to a new CA, ship firmware whose `setRootCa()` holds **both** the old and the new CA, wait until the fleet has it, then switch the server's certificate to the new CA. Browsers don't trust your CA, so give devices their own host name with this certificate (`updates-devices.example.com`), and keep a public certificate for the admin interface.
- **Specific public roots**, such as ISRG Root X1 and Root YR together (download them from your CA's site). Firmware then accepts both the current and the next Let's Encrypt chain, whatever the bundle of a later Arduino-ESP32 holds. You take over the bundle's job: if your CA adds or retires a root, you update the list in a release, before it's needed.

Whichever way, test the new list on a device against the real server before releasing it: a release whose list doesn't match the server strands every device that installs it.

## The roots note with each release

`sign-firmware.py sign` finds the certificate bundle in the image it signs and writes a note on it next to the Manifest, `<channel>.roots.txt`. Keep it with the release: it records which roots the devices running that release trust, for as long as they run it.

```text
1.4.0 on channel stable

Certificate roots built into firmware-1.4.0.bin: 150.
Dates from root-cas.json of 2026-11-30 (CCADB and Mozilla's root lifecycle schedule); 149 of 150 roots found in it.
...
Update Server https://updates.example.com/thermostat/: its chain ends at ISRG Root X1, which is in this firmware. The root expires 2035-06-04; root programs trust it for HTTPS until 2030-06-04 (Mozilla's root lifecycle schedule, from the certificate's start).

26 roots are no longer in Mozilla's list; this firmware still trusts them, newer Arduino-ESP32 versions don't.
Root programs stop trusting these for HTTPS within 3 years:
  2027-04-15  USERTrust ECC Certification Authority
  ...

Every root, by the date root programs stop trusting it for HTTPS:
  HTTPS trust ends  expires     Mozilla   root
  2027-04-15        2038-01-18  included  USERTrust ECC Certification Authority
  ...
```

For each root it gives two dates:

- **expires**: the certificate's *not after*. The device ignores it, so it's for reference.
- **HTTPS trust ends**: when Mozilla stops (or stopped) trusting the root for websites. This is the date that counts: after it, certificate authorities stop issuing chains that end at the root, and the next Arduino-ESP32 drops it. Mozilla's distrust date where it set one, otherwise its root lifecycle schedule: 15 years after the root's key was made, with the certificate's start standing in for that date.

The summary lists roots already removed from Mozilla's list, roots past their date, and roots ending within 3 years. It also says when `root-cas.json` is more than a year old, since dates set after it was made are missing. What to do with it: if the root your Update Server's chain ends at is in that list, plan the move described [above](#the-root-changes-this-one-needs-planning) now, while devices can still be updated.

Options:

- `--server URL` (the address in `setServer()`) fetches the server's certificate chain with `openssl` and follows it the way the device does, checking the signature with the root's key. If it doesn't end at a root in the image, nothing is signed: devices that installed it could never update again. The note then names the server's root and its dates.
- `--root-ca FILE` is for sketches that call `setRootCa()`: give the same PEM, and the note and the check use those roots instead of the bundle. Your own CA's expiry comes from its certificate.
- `sign-firmware.py roots [--server URL] [--root-ca FILE] firmware.bin` prints the note without signing, for an image already in the field.

The dates come from `scripts/root-cas.json`, which `scripts/update-root-cas.py` makes from the [CCADB](https://www.ccadb.org/resources)'s public reports; each EspManager release ships a fresh one. Copy it along with `sign-firmware.py` (a CI job that downloads the script downloads both), or point to a copy with `--roots-data`. Without it the note lists the roots without dates.

## What an attacker can do

| Someone has… | They can | They can't |
|---|---|---|
| Your network (between device and server) | Block updates; see that the device asks, and when | Read the Manifest or image, or send anything the device accepts |
| The server's TLS key, or a certificate for its name from a CA the device trusts | Answer in the server's place: hold back updates, offer releases you signed for that channel earlier, read the device token | Install anything you didn't sign for that channel |
| Your Update Server (or its admin account) | Hold back updates, serve an older signed release of the channel, delete releases | Install anything you didn't sign; esp-manager-server also never holds the Signing Key |
| The Management Interface's password, on the device's network | Install from a file any release you signed for the device's channel that it would accept from the server | Install anything you didn't sign for that channel |
| Your Signing Key, plus one of the above | Install anything on devices that trust that key | Reach devices that installed a bridge to a new key at a new address |

An older signed release is no downgrade risk: a device never installs a version older than it runs, except a signed downgrade that names its exact version, and only when the sketch allows downgrades.

## Checklist

Once per product:

- [ ] Signing Key made, kept off the repository and the server, with two offline copies.
- [ ] Public Key in the firmware with `setPublicKey()`; no `allowUnsigned()` in releases.
- [ ] Update Server with automatic certificate renewal, sending the full chain.

For each release:

- [ ] Built with a current Arduino-ESP32, and signed with `--server` so the image is checked against the real Update Server.
- [ ] The roots note (`<channel>.roots.txt`) kept with the release, and its summary read: is the server's root ending soon?

Every year at least:

- [ ] A release built with the current Arduino-ESP32, and installed by the fleet, not only published.

Every few months:

- [ ] Look for devices that stopped updating.
- [ ] Read your CA's announcements for root or chain changes, and release ahead of them.

Around 2029, for Let's Encrypt:

- [ ] Check which roots the current Arduino-ESP32 ships, and which root Let's Encrypt's default chain ends at, and get the fleet onto firmware that trusts what will be used after ISRG Root X1 (June 2030).
