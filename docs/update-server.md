# Setting up an Update Server

This guide is for the Developer. It shows how to serve firmware updates to your devices: what the server has to do, three ways to set one up with ordinary web servers (a hosted HTTPS server, a plain HTTP server behind a reverse proxy that handles HTTPS, and a server with your own certificate authority), how to prepare and publish each new firmware version, and everything you need to [write an Update Server of your own](#writing-your-own-update-server): the Manifest format, the Signed Statement and how to check a signature.

How the device side works (`esp.updates()`, events, confirming, rollback, downgrades) is in the [README](../README.md#firmware-updates) under *Firmware updates*; what the signature and HTTPS protect, and how keys and certificates age, is in [Firmware update security](update-security.md). This guide assumes you've read that, and describes EspManager 0.7.0 and later.

> **A ready-made Update Server**: [esp-manager-server](https://github.com/richarddeweerd/esp-manager-server) is a Docker image, `ghcr.io/richarddeweerd/esp-manager-server`, with HTTPS (Let's Encrypt or behind a reverse proxy), several products and channels, an admin interface with each channel's history, uploads from CI with API keys, and a check of every upload's signature for its channel before devices see it. Its README has a quick start. This guide is for serving updates with any other web server, and for writing a server of your own.

Contents:

- [What the device asks of the server](#what-the-device-asks-of-the-server)
- [Option A: a hosted HTTPS server](#option-a-a-hosted-https-server)
- [Option B: a plain HTTP server behind a reverse proxy](#option-b-a-plain-http-server-behind-a-reverse-proxy)
- [Option C: your own certificate authority](#option-c-your-own-certificate-authority)
- [Checking the server](#checking-the-server)
- [Preparing a new firmware version](#preparing-a-new-firmware-version)
- [Writing your own Update Server](#writing-your-own-update-server)

## What the device asks of the server

The Update Server is a set of static files. The device only ever sends `GET` requests, and nothing on the server needs to run code.

```text
https://updates.example.com/thermostat/       ← setServer(...)
├── stable.json                               ← the Manifest for the "stable" Update Channel
├── beta.json                                 ← another channel, if you use setChannel("beta")
├── firmware-1.1.0.bin                        ← the images the Manifests point to
└── firmware-1.2.0-beta.1.bin
```

The device's requirements:

- **HTTPS only.** `setServer()` refuses anything but an `https://` URL (at most 256 characters), the image URL in the Manifest must be HTTPS too, and a redirect to `http://` fails the update. A plain HTTP server is fine *behind* a reverse proxy that offers HTTPS to the device (option B below).
- **A certificate the device trusts.** By default, that's any certificate from a public certificate authority in the bundle that Arduino-ESP32 ships, such as Let's Encrypt. With `setRootCa(pem)`, it's only certificates signed by that one CA (option C below). The name in `setServer()` must match the certificate, either a DNS name or an IP address in its *Subject Alternative Name*. Certificate dates aren't checked, so the device doesn't need the time for this.
- **A `200` answer.** Any other status fails with `HttpStatus` and its code. Up to 3 redirects are followed, all of them to `https://` URLs.
- **No minimum speed, but no long silences either.** Each read waits at most 15 s. `Content-Type` doesn't matter, and both `Content-Length` and chunked answers work.
- **The Manifest is at most 4 KB.** The image must be no larger than the Manifest's `size` and match it exactly.

The device sends no cookies and no `Accept-Encoding`. It sends nothing else either, apart from the headers you give `addHeader()` (up to 4), which is how you can protect the folder with a token (see [Access control](#access-control)).

Signing is what protects your devices, not the server. Every Manifest is signed with your Signing Key, over its version, the image's size and SHA-256, the Update Channel and the notes, and the device checks that signature against your Public Key before it downloads anything. So someone who changes the files on the server, or who poses as the server, can make an update fail or hold back a newer one, but can't install their own firmware, can't relabel an old build of yours as a new version, and can't serve a beta Manifest as a stable one. The server can be public, unless the images themselves are something you don't want to share.

## Option A: a hosted HTTPS server

If you already have a web host with HTTPS (a VPS, shared hosting, object storage with a custom domain), put the files in a folder there and point `setServer()` at it. Nothing else is needed.

On a server of your own, [Caddy](https://caddyserver.com/) is the shortest way to get there: it gets and renews a Let's Encrypt certificate by itself. The machine needs a public DNS name, and ports 80 and 443 must be reachable from the internet so the certificate can be issued.

```caddyfile
# /etc/caddy/Caddyfile
updates.example.com {
    root * /srv/updates
    file_server
    @manifest path *.json
    header @manifest Cache-Control "no-cache"
}
```

The device then uses `setServer("https://updates.example.com/thermostat/")` with the files in `/srv/updates/thermostat/`.

## Option B: a plain HTTP server behind a reverse proxy

This is the usual setup when a reverse proxy already handles HTTPS for other services, such as nginx, Caddy, Traefik, HAProxy or a NAS's built-in proxy. The proxy terminates TLS and passes the requests on as plain HTTP to a simple file server that only it can reach.

```text
device ──HTTPS──▶ reverse proxy (certificate for updates.example.com) ──HTTP──▶ file server (127.0.0.1:8000)
```

### The file server

Anything that serves static files will do. Bind it to an address only the proxy can reach, not to the internet.

Python, for a quick start (it serves the current folder):

```bash
python3 -m http.server 8000 --bind 127.0.0.1 --directory /srv/updates
```

A small nginx site, for something that runs as a service:

```nginx
# /etc/nginx/conf.d/updates-backend.conf
server {
    listen 127.0.0.1:8000;
    root /srv/updates;
    autoindex off;
    location ~ \.json$ { add_header Cache-Control "no-cache"; }
}
```

### The reverse proxy

nginx terminating TLS:

```nginx
# /etc/nginx/conf.d/updates.conf
server {
    listen 443 ssl;
    server_name updates.example.com;
    ssl_certificate     /etc/letsencrypt/live/updates.example.com/fullchain.pem;
    ssl_certificate_key /etc/letsencrypt/live/updates.example.com/privkey.pem;

    location / {
        proxy_pass http://127.0.0.1:8000;
        proxy_set_header Host $host;
        proxy_read_timeout 60s;
    }
}
```

Caddy as the proxy:

```caddyfile
updates.example.com {
    reverse_proxy 127.0.0.1:8000
}
```

Traefik, with the file server in a container labelled:

```yaml
labels:
  - traefik.http.routers.updates.rule=Host(`updates.example.com`)
  - traefik.http.routers.updates.entrypoints=websecure
  - traefik.http.routers.updates.tls.certresolver=letsencrypt
  - traefik.http.services.updates.loadbalancer.server.port=8000
```

Things to get right behind a proxy:

- **The certificate must be the one the device checks.** It must be on the proxy, not on the file server, and must be one the device trusts: a public one, or one from your own CA with `setRootCa()` (option C).
- **Keep `url` in the Manifest relative**, which is what `sign-firmware.py` writes by default (`"url": "firmware-1.1.0.bin"`). The device resolves it against the HTTPS address it fetched the Manifest from, so it never sees the file server's own address or port. An absolute `url` must be the public `https://` address.
- **No redirects to `http://`.** If the file server answers with a redirect (to add a trailing slash, say) and the proxy passes on an absolute `http://…` `Location`, the update fails. Request the files by their exact names and don't redirect.
- **Don't let the proxy cache the Manifest**, or devices keep seeing the old version after you publish a new one. Send `Cache-Control: no-cache` for `.json` files, from the proxy or from the file server. Images can be cached, since each version has its own file name (see below).
- **Timeouts.** An image is about 1–2 MB and the device reads it at Wi-Fi speed, so the default proxy timeouts are fine. Don't set a read or send timeout below 30 s.
- **Plain HTTP for the device's own requests is never an option.** Redirecting port 80 to 443 on the proxy is fine, but the device always starts with `https://`, so it doesn't need it.

### Access control

Images are signed, so access control is only needed if you don't want others to download them. The device can send a fixed header with every request:

```cpp
esp.updates().addHeader("Authorization", "Bearer 3f9c…");   // copied; never logged or shown
```

The proxy then refuses requests without it. In nginx, inside the `server` block:

```nginx
if ($http_authorization != "Bearer 3f9c…") { return 401; }
```

In Caddy:

```caddyfile
updates.example.com {
    @denied not header Authorization "Bearer 3f9c…"
    respond @denied 401
    reverse_proxy 127.0.0.1:8000
}
```

The token is in every device's firmware, so treat it as a way to keep casual visitors out, not as a real secret. A device that gets a 401 reports `HttpStatus` with code 401.

## Option C: your own certificate authority

For a server on a local network without a public DNS name, such as `https://192.168.1.10/` or `https://updates.lan/`, no public CA will issue a certificate. Make your own CA instead, sign the server's certificate with it, and give the device the CA certificate with `setRootCa()`. This works for option A (the server itself) and for option B (the proxy).

With `openssl`, for a server at `192.168.1.10` and `updates.lan`:

```bash
# The CA, once. Keep ca-key.pem offline; you only need it to sign a new server certificate.
openssl ecparam -name prime256v1 -genkey -noout -out ca-key.pem
openssl req -new -x509 -key ca-key.pem -sha256 -days 7300 -out ca.pem \
    -subj "/CN=My update CA" \
    -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign"

# The server's certificate, for every name and address the device may use in setServer().
openssl ecparam -name prime256v1 -genkey -noout -out server-key.pem
openssl req -new -key server-key.pem -subj "/CN=updates.lan" -out server.csr
printf 'subjectAltName=DNS:updates.lan,IP:192.168.1.10\nextendedKeyUsage=serverAuth\n' > ext.cnf
openssl x509 -req -in server.csr -CA ca.pem -CAkey ca-key.pem -CAcreateserial \
    -days 7300 -sha256 -extfile ext.cnf -out server-cert.pem
rm server.csr ext.cnf ca.srl
```

`server-cert.pem` and `server-key.pem` go on the server or the proxy (`ssl_certificate` / `ssl_certificate_key` in nginx, `tls server-cert.pem server-key.pem` in Caddy). `ca.pem` goes into the sketch:

```cpp
static const char kUpdateCa[] = R"(-----BEGIN CERTIFICATE-----
MIIB…
-----END CERTIFICATE-----
)";

esp.updates().setServer("https://updates.lan/thermostat/");
esp.updates().setRootCa(kUpdateCa);   // not copied: a static string
```

With `setRootCa()`, the device trusts only that CA, not the public ones. The device doesn't check certificate dates, but your browser and `curl` do, hence the long validity above.

Without a proxy, Python can serve HTTPS directly too, which is handy on the bench:

```python
# serve-updates.py: python3 serve-updates.py, from the folder that holds the files
import http.server, ssl

server = http.server.ThreadingHTTPServer(("0.0.0.0", 8443), http.server.SimpleHTTPRequestHandler)
context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.load_cert_chain("server-cert.pem", "server-key.pem")
server.socket = context.wrap_socket(server.socket, server_side=True)
server.serve_forever()
```

The device then uses `setServer("https://192.168.1.10:8443/")`.

## Checking the server

Before pointing devices at it, fetch the Manifest and an image the way the device does:

```bash
curl -fsS https://updates.example.com/thermostat/stable.json
curl -fsS -o /dev/null -w '%{http_code} %{size_download} bytes\n' \
    https://updates.example.com/thermostat/firmware-1.1.0.bin
# With your own CA:     add --cacert ca.pem
# With a token:         add -H 'Authorization: Bearer 3f9c…'
# Redirects:            curl -sI <url> must give 200 directly, or a Location starting with https://
```

On the device, `esp.setLogLevel(espmgr::LogLevel::Info)` logs each check and its result, and the Management Interface's *Updates* tab shows the last result with its error.

## Preparing a new firmware version

### Once per product

1. **Make a Signing Key** and put its Public Key in the sketch:

   ```bash
   scripts/sign-firmware.py new-key signing-key.pem    # prints the Public Key
   ```

   Keep `signing-key.pem` out of your repository and backed up somewhere safe. If you lose it, your devices can't be updated any more except over USB. If someone else gets it, they can sign firmware your devices will install.

2. **Use the partition table with two app slots** (`board_build.partitions = min_spiffs.csv`, or *Minimal SPIFFS* in the Arduino IDE), and flash the first firmware over USB. Changing the partition table erases the flash, so this can't be done by an update.

3. **Keep the version in one place.** The version in the sketch and the one you sign must be the same, or the device keeps offering the same update. With PlatformIO, set it as a build flag:

   ```ini
   [env:esp32dev]
   board_build.partitions = min_spiffs.csv
   build_flags = -DFIRMWARE_VERSION=\"1.1.0\"
   ```

   ```cpp
   esp.setFirmwareVersion(FIRMWARE_VERSION);
   ```

### For each release

1. **Raise the version.** Use [SemVer](https://semver.org/): `1.1.0` after `1.0.3`, `1.2.0-beta.1` for a beta. Devices only install a *newer* version. To undo a bad `1.1.0`, release `1.1.1` built from the old code, or, for devices that call `allowDowngrade()`, publish a [downgrade](../README.md#downgrades) to `1.0.3` with `--downgrade-from 1.1.0`.

2. **Build** with the release version. Use the app image, not the merged image for flashing at 0x0:

   | Tool | Image to use | Not this one |
   |---|---|---|
   | PlatformIO | `.pio/build/<env>/firmware.bin` | `firmware.factory.bin` |
   | Arduino IDE (*Sketch > Export Compiled Binary*) | `<sketch>.ino.bin` | `<sketch>.ino.merged.bin` |

3. **Give the image a versioned name** and sign it. This writes the Manifest next to it:

   ```bash
   cp .pio/build/esp32dev/firmware.bin release/firmware-1.1.0.bin
   scripts/sign-firmware.py sign --key signing-key.pem --version 1.1.0 \
       --notes "Fixes the display timeout." release/firmware-1.1.0.bin
   # writes release/stable.json with "url": "firmware-1.1.0.bin"
   ```

   The Manifest is signed for one Update Channel, `stable` unless you say otherwise. Other options: `--channel beta` for another channel (it writes `beta.json`), `--notes-file CHANGES.txt` for longer notes (at most 1 KB, plain text), `--minimum-version 1.0.0` so older devices report `TooOld` instead of installing, `--url` for an image somewhere else, such as a CDN, and `--out` for another file name.

   Don't edit a signed Manifest by hand except for `url`: any other change breaks its signature, and devices report `SignatureInvalid`. Sign again instead.

   A versioned name means a cached or half-copied image can never be mixed up with another version, and old Manifests keep pointing at the right file.

   **Check the certificate roots.** Each image carries the root certificates of the Arduino-ESP32 it was built with, and devices running it only reach servers whose chain ends at one of them. Signing writes a note on them next to the Manifest, `stable.roots.txt`: every root with its expiry and the date root programs stop trusting it for HTTPS, and a summary of the ones that end soon. With `--server`, it also fetches your Update Server's real certificate chain and stops if devices running the image couldn't reach it:

   ```bash
   scripts/sign-firmware.py sign --key signing-key.pem --version 1.1.0 \
       --server https://updates.example.com/thermostat/ release/firmware-1.1.0.bin
   # Update Server https://updates.example.com/thermostat/: its chain ends at ISRG Root X1,
   # which is in this firmware. The root expires 2035-06-04; root programs trust it for HTTPS
   # until 2030-06-04 (...).
   ```

   If the sketch uses `setRootCa()`, add `--root-ca` with the same PEM file: the device then trusts only those. `scripts/sign-firmware.py roots [--server URL] firmware.bin` prints the note without signing. The dates come from `scripts/root-cas.json`; copy it along when you copy the script.

4. **Publish the image first, then the Manifest.** A device that reads the new Manifest must find its image already there. Copy the Manifest under a temporary name and rename it, so no device ever reads half a file:

   ```bash
   scp release/firmware-1.1.0.bin server:/srv/updates/thermostat/
   scp release/stable.json server:/srv/updates/thermostat/stable.json.new
   ssh server mv /srv/updates/thermostat/stable.json.new /srv/updates/thermostat/stable.json
   ```

5. **Check it** with `curl` (see [Checking the server](#checking-the-server)), then on one device: *Check for updates* on its *Updates* tab, or `esp.updates().check()`. The new firmware starts *pending* and is confirmed once it connects to a Saved Network (or after 10 minutes). If it crashes or restarts before that, the device goes back to the previous version and reports `RolledBack`.

6. **Keep the previous image** on the server for a while, so a device that read the old Manifest just before you switched can still finish its download.

### Beta first, then stable

With two channels, test a release on a few devices before everyone gets it:

```bash
scripts/sign-firmware.py sign --key signing-key.pem --version 1.2.0 --channel beta \
    release/firmware-1.2.0.bin
# publish firmware-1.2.0.bin and beta.json; devices with setChannel("beta") update
# when it's good, sign the same image again for stable and publish stable.json:
scripts/sign-firmware.py sign --key signing-key.pem --version 1.2.0 --channel stable \
    release/firmware-1.2.0.bin
```

Both Manifests point at the same image, so stable devices install exactly the build the beta devices ran. Each is signed for its own channel: copying `beta.json` to `stable.json` doesn't work, stable devices refuse it with `SignatureInvalid`. With `ownerCanEdit()`, the Owner can pick the channel in the device's Settings.

### Devices still on EspManager 0.6.0

Devices on 0.6.0 check only the old `signature` field, over the image, which doesn't cover the version. `sign-firmware.py` writes it as well by default, so one Manifest serves devices on 0.6.0 and on 0.7.0 or later. Once none of your devices run 0.6.0, add `--no-legacy-signature`. A downgrade Manifest never carries the old signature, so 0.6.0 devices install nothing from it.

Devices from 0.7.0 on refuse a Manifest without `manifestSignature` (`Unsigned`). Sign every Manifest made by the 0.6.0 script again before those devices check.

### Checklist

- [ ] The version is raised and is the same in the build and in `sign-firmware.py --version`
- [ ] The Manifest is signed for the channel it's published as (`--channel`), and wasn't edited afterwards except for `url`
- [ ] The image is the app image (`firmware.bin` / `.ino.bin`), built with `min_spiffs.csv`
- [ ] The image has a versioned name, signed with the product's Signing Key
- [ ] Signed with `--server`, and the roots note kept with the release; roots ending soon read
- [ ] The image was uploaded before the Manifest, and the Manifest was replaced by renaming
- [ ] `curl` gets both with `200` over HTTPS, and the Manifest isn't cached
- [ ] One device installed it, restarted, and confirmed it, before the rest of your devices check

## Writing your own Update Server

Everything above works with plain files. If you build a server application instead, with uploads, a web interface or statistics, this section is the contract it must keep. The device side is fixed: it only ever sends `GET <server><channel>.json`, then `GET` on the image the Manifest points to.

### Layout

`esp.updates().setServer(base)` takes a folder URL, and the device appends `<channel>.json`. A server for several products gives each its own folder, and each product its own Signing Key:

```text
https://updates.example.com/thermostat/stable.json     ← setServer("https://updates.example.com/thermostat/")
https://updates.example.com/thermostat/beta.json       ←   + setChannel("beta")
https://updates.example.com/doorbell/stable.json       ← another product, another Signing Key
```

Channel names are 1 to 32 letters, digits, `-` or `_`. Images can live anywhere the Manifest's `url` points, also on another host, as long as it's `https://`.

### The Manifest

A JSON object of at most 4 KB, UTF-8. The device ignores fields it doesn't know, so a server may add its own.

| Field | Type | Required | Signed | Meaning |
|---|---|---|---|---|
| `version` | string | yes | yes | The firmware's version, SemVer 2.0 (`1.2.0`, `1.3.0-beta.1`) |
| `url` | string | yes | no | The image: an absolute `https://` URL, a path from the server's root (`/fw/1.2.0.bin`), or a path relative to the Manifest (`firmware-1.2.0.bin`) |
| `size` | integer | yes | yes | The image's size in bytes, above 0 |
| `sha256` | string | yes | yes | The image's SHA-256, 64 hex digits (lower case in the signature) |
| `minimumVersion` | string | no | yes | Devices older than this report `TooOld` instead of installing |
| `downgradeFrom` | string | no | yes | For a downgrade: the exact versions it replaces, comma-separated without spaces, at most 8, all newer than `version` |
| `notes` | string | no | yes | Release notes, plain text, at most 1024 bytes as UTF-8 |
| `manifestSignature` | string | yes, with a Public Key | — | Base64 DER ECDSA P-256 signature over the SHA-256 of the Signed Statement |
| `signature` | string | no | — | For devices on 0.6.0 only: base64 DER ECDSA P-256 signature over the SHA-256 of the image |

Since the device rebuilds the signed text from the parsed values, a server may re-serialise the JSON (order, spacing, escapes) and may change `url`, for example to point at a CDN. It must not change any signed field, and it can't add a channel: the channel comes from the device.

### The Signed Statement

`manifestSignature` signs this text, built from the Manifest's fields and the Update Channel the Manifest is published for:

```text
espmgr-manifest-v1
version:1.1.0
size:1315232
sha256:4bcaccb89f128135cdceeba7044f00400f1ab2f9c4110d9c4f4a2bbaa0dc4986
channel:stable
minimumVersion:1.0.0
downgradeFrom:
notes:26
Fixes the display timeout.
```

- One field per line, in exactly this order, each line ending in `\n` (no `\r`), UTF-8, nothing trailing.
- An absent optional field is written with an empty value, such as `downgradeFrom:`.
- `size` is a plain decimal number; `sha256` is lower case.
- `notes:` is followed by the length of the notes in bytes (UTF-8), then a line break, the notes exactly as in the Manifest (they may contain line breaks themselves), and a final `\n`. Without notes that's `notes:0`, then an empty line.
- The signature is ECDSA with P-256 over the SHA-256 of these bytes, DER-encoded, in base64.

`scripts/sign-firmware.py statement --channel stable stable.json` prints the statement for a Manifest, byte for byte, which is the easiest way to test your own code against it.

### Checking a Manifest before publishing it

A server that accepts uploads should refuse a Manifest that devices would refuse, so that a mistake shows up at once instead of as failed updates. Keep each product's Public Key on the server (never its Signing Key) and check, for the channel the Manifest will be published as:

1. The JSON parses, is at most 4 KB, and has `version`, `url`, `size` and `sha256`; the versions are SemVer.
2. The uploaded image has exactly `size` bytes and the SHA-256 `sha256`.
3. `manifestSignature` verifies against the product's Public Key over the Signed Statement for that channel.
4. For a downgrade, each `downgradeFrom` version is newer than `version`.

With `openssl`:

```bash
scripts/sign-firmware.py statement --channel stable stable.json > statement.txt
python3 -c 'import base64,json,sys; sys.stdout.buffer.write(base64.b64decode(json.load(open("stable.json"))["manifestSignature"]))' > statement.sig
openssl dgst -sha256 -verify public-key.pem -signature statement.sig statement.txt   # "Verified OK"
```

In Python, with the [`cryptography`](https://cryptography.io/) package:

```python
import base64, hashlib, json
from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

def statement(manifest: dict, channel: str) -> bytes:
    notes = manifest.get("notes", "").encode()
    head = (
        "espmgr-manifest-v1\n"
        f"version:{manifest['version']}\n"
        f"size:{manifest['size']}\n"
        f"sha256:{manifest['sha256'].lower()}\n"
        f"channel:{channel}\n"
        f"minimumVersion:{manifest.get('minimumVersion', '')}\n"
        f"downgradeFrom:{manifest.get('downgradeFrom', '')}\n"
        f"notes:{len(notes)}\n"
    )
    return head.encode() + notes + b"\n"

def check(manifest: dict, image: bytes, channel: str, public_key_pem: bytes) -> bool:
    if len(image) != manifest["size"] or hashlib.sha256(image).hexdigest() != manifest["sha256"].lower():
        return False
    key = serialization.load_pem_public_key(public_key_pem)
    try:
        key.verify(base64.b64decode(manifest["manifestSignature"]),
                   statement(manifest, channel), ec.ECDSA(hashes.SHA256()))
    except (InvalidSignature, KeyError, ValueError):
        return False
    return True
```

### Serving

- **HTTPS only**, with a certificate the device trusts (see [What the device asks of the server](#what-the-device-asks-of-the-server)). Behind a reverse proxy, the proxy does the TLS; take the public address from it, never from your own listening port, when you build absolute URLs.
- **`200` with the body.** Redirects only to `https://`, at most 3. `Content-Length` or chunked both work. No answer may stall for 15 s.
- **`Cache-Control: no-cache` on Manifests**, so a new release is seen at once. Images may be cached forever if each version has its own URL.
- **Swap Manifests atomically.** Store the image first and replace the Manifest in one step (a rename, or a database transaction), so no device reads a Manifest whose image isn't there yet. Keep older images for a while: a device may be downloading one when you publish.
- **Access control is optional.** The device can send up to 4 fixed headers (`addHeader()`), such as `Authorization: Bearer …`. The same token is in every device's firmware, so it keeps casual visitors out, nothing more; answer `401` without it. Never require cookies or anything interactive.
- **Statistics** come from your access log: Manifest fetches per channel and image downloads per version. The device sends no ID of its own unless you add one through `addHeader()`.

### Publishing, promoting and going back

- **Publishing** a release on a channel means serving its Manifest, signed for that channel, as `<channel>.json`.
- **Promoting** a release from `beta` to `stable` needs a Manifest signed for `stable`. The server can't make one without the Signing Key, so the Developer (or their CI) signs the same image again with `--channel stable` and uploads that Manifest. The image can be stored once and shared.
- **Making an earlier release current again** stops new installs of a bad release: devices that haven't installed it yet get the earlier one, which they see as no update or as an ordinary update. Devices that already run the bad release ignore it, because it's older. To bring those back, publish a [downgrade](../README.md#downgrades) Manifest whose `downgradeFrom` names the bad release; it only works on devices that call `allowDowngrade()`.
- **Never keep the Signing Key on a server that serves devices.** Whoever controls that server could then sign anything. Sign where the firmware is built, and upload signed Manifests.
