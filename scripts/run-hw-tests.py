#!/usr/bin/env python3
"""Flash an on-device test image to a board, run it and report the Unity results.

Usage:
    scripts/run-hw-tests.py --port /dev/esp-s3 --firmware firmware/esp32-s3/test_hw_platform.bin \
        [--junit report.xml] [--name esp32-s3] [--no-flash]

Build the image with scripts/build-hw-tests.sh. The test network is read from the environment
variables ESPMGR_TEST_SSID and ESPMGR_TEST_PASSWORD and sent to the board over the serial port;
without them the tests that need a network are ignored. The password is never printed.

For the tests that move between two networks, ESPMGR_TEST_SSID_B names a second network with the
same password, and ESPMGR_TEST_SWITCH is a command that, given "a" or "b", makes the access point
broadcast the first or the second name (the rig's own script). Without both they are ignored.
The access point is switched back to the first name when the run ends.

For a test that updates itself (test_hw_ota), scripts/build-hw-tests.sh leaves its app image in
app/<test>.bin next to the flash image. The script then serves signed Manifests and that image
over HTTPS on port 8443, with the test-only keys in test/keys/, and tells each boot which version
it is. The board must reach this host as 10.42.0.1, the address in the test certificate. In its
fourth boot the board asks the script to upload a signed 4.0.0 through the Management Interface,
as the Owner's browser would (the test sets the management password this script uses).

With ESPMGR_UPDATE_SERVER set to an esp-manager-server binary (or a folder holding
esp-manager-server-linux-<arch>), the releases go through a real Update Server instead: the script
runs it in proxy mode behind that HTTPS port, adds a product per boot, uploads each signed
release with an API key, and the board fetches them from https://10.42.0.1:8443/boot<n>/. The
deliberately broken Manifests of the first boot are still served from files, since the server
refuses them; the script checks that it does.

Needs esptool (5.x) and pyserial. Exits non-zero when a test fails or the run does not finish.
"""

import argparse
import gzip
import hashlib
import json
import os
import socket
import struct
import re
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import xml.etree.ElementTree as ET

import http.client
import platform
import secrets
import shlex
import shutil
import ssl
import tempfile
import threading
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

import serial

BAUD = 115200
RESULT = re.compile(r"^(?P<file>[^:]+):(?P<line>\d+):(?P<name>\w+):(?P<status>PASS|FAIL|IGNORE)(?::\s?(?P<message>.*))?$")
DNS_ATTEMPTS = 3
SUMMARY = re.compile(r"^(?P<tests>\d+) Tests (?P<failures>\d+) Failures (?P<ignored>\d+) Ignored")

# Must match test/test_hw_espmanager/test_main.cpp. A password for the rig's board only.
MANAGEMENT_USER = "admin"
MANAGEMENT_PASSWORD = "rig-management"


ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KEYS = os.path.join(ROOT, "test", "keys")
SIGN = os.path.join(ROOT, "scripts", "sign-firmware.py")
UPDATE_PORT = 8443
UPDATE_ADDRESS = "10.42.0.1"
UPDATE_TIMEOUT = 900


class QuietHandler(SimpleHTTPRequestHandler):
    # Set on a subclass when esp-manager-server answers what isn't served from files.
    backend_port = None
    # Served from files under /boot<n>/ even with esp-manager-server, which refuses them.
    FILES = {"relabelled.json", "elsewhere.json", "tampered.json", "firmware.bin"}

    def log_message(self, format, *args):
        print(f"==> Update server: {format % args}", flush=True)

    def do_GET(self):
        self.route()

    def do_HEAD(self):
        self.route()

    def route(self):
        if self.backend_port is None:
            return SimpleHTTPRequestHandler.do_GET(self) if self.command == "GET" else \
                SimpleHTTPRequestHandler.do_HEAD(self)
        parts = self.path.split("?")[0].split("/")
        if len(parts) == 3 and parts[2] in self.FILES:
            self.path = "/" + parts[2]
            return SimpleHTTPRequestHandler.do_GET(self) if self.command == "GET" else \
                SimpleHTTPRequestHandler.do_HEAD(self)
        self.proxy()

    def proxy(self):
        """Passes the request to esp-manager-server, as a TLS reverse proxy would."""
        headers = {name: value for name, value in self.headers.items()
                   if name.lower() in ("authorization", "range", "if-none-match", "user-agent")}
        headers["X-Forwarded-For"] = self.client_address[0]
        conn = http.client.HTTPConnection("127.0.0.1", self.backend_port, timeout=30)
        try:
            conn.request(self.command, self.path, headers=headers)
            response = conn.getresponse()
            self.send_response(response.status)
            for name, value in response.getheaders():
                if name.lower() not in ("connection", "transfer-encoding", "date", "server"):
                    self.send_header(name, value)
            self.end_headers()
            if self.command == "GET":
                shutil.copyfileobj(response, self.wfile)
        finally:
            conn.close()


class EspManagerServer:
    """esp-manager-server on this host, in proxy mode behind UpdateServer's HTTPS."""

    def __init__(self, binary, folder):
        self.binary = self.find(binary)
        self.data = os.path.join(folder, "server-data")
        self.process = None
        self.port = None
        self.public_key = os.path.join(folder, "public.pem")

    @staticmethod
    def find(path):
        if os.path.isdir(path):
            arch = {"aarch64": "arm64", "arm64": "arm64", "x86_64": "amd64", "amd64": "amd64",
                    "armv7l": "arm"}.get(platform.machine().lower(), platform.machine())
            path = os.path.join(path, f"esp-manager-server-linux-{arch}")
        if not os.access(path, os.X_OK):
            raise RuntimeError(f"ESPMGR_UPDATE_SERVER: {path} isn't an executable")
        return path

    def env(self, **extra):
        env = {"PATH": os.environ.get("PATH", ""), "DATA_DIR": self.data}
        env.update(extra)
        return env

    def start(self):
        os.makedirs(self.data, mode=0o700)
        subprocess.run(["openssl", "ec", "-in", os.path.join(KEYS, "test-signing-key.pem"),
                        "-pubout", "-out", self.public_key], check=True,
                       stderr=subprocess.DEVNULL)
        password = os.path.join(self.data, "admin-password")
        with open(password, "w", encoding="utf-8") as file:
            file.write(secrets.token_hex(16))
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            self.port = probe.getsockname()[1]
        log = open(os.path.join(self.data, "server.log"), "w", encoding="utf-8")
        self.process = subprocess.Popen(
            [self.binary, "serve"], stdout=log, stderr=subprocess.STDOUT,
            env=self.env(PUBLIC_URL=f"https://{UPDATE_ADDRESS}:{UPDATE_PORT}", TLS_MODE="proxy",
                         HTTP_ADDR=f"127.0.0.1:{self.port}", TRUSTED_PROXIES="127.0.0.1",
                         ADMIN_USER="rig",
                         ADMIN_PASSWORD_FILE=password))
        deadline = time.monotonic() + 15
        while True:
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{self.port}/healthz", timeout=2):
                    break
            except OSError:
                if self.process.poll() is not None or time.monotonic() > deadline:
                    raise RuntimeError("esp-manager-server didn't start:\n" + self.log())
                time.sleep(0.2)
        version = subprocess.run([self.binary, "version"], capture_output=True, text=True).stdout
        print(f"==> {version.strip()} runs on 127.0.0.1:{self.port}", flush=True)
        return self.port

    def log(self):
        try:
            with open(os.path.join(self.data, "server.log"), encoding="utf-8") as file:
                return file.read()
        except OSError:
            return ""

    def manage(self, *args):
        result = subprocess.run([self.binary, *args], capture_output=True, text=True, env=self.env())
        if result.returncode != 0:
            raise RuntimeError(f"esp-manager-server {args[0]}: {result.stderr.strip()}")
        return result.stdout.strip()

    def add_product(self, name):
        """Adds a product with the test signing key's Public Key; returns an upload key."""
        self.manage("add-product", name, self.public_key)
        return self.manage("add-key", name, "rig")

    def upload(self, product, key, channel, manifest, image=None):
        """Uploads a release as CI would; returns the HTTP status and the JSON answer."""
        boundary = secrets.token_hex(16)
        body = b""
        fields = [("channel", None, channel.encode())]
        with open(manifest, "rb") as file:
            fields.append(("manifest", "manifest.json", file.read()))
        if image:
            with open(image, "rb") as file:
                fields.append(("image", "firmware.bin", file.read()))
        for name, filename, data in fields:
            disposition = f'form-data; name="{name}"' + (f'; filename="{filename}"' if filename else "")
            body += (f"--{boundary}\r\nContent-Disposition: {disposition}\r\n\r\n").encode() + data + b"\r\n"
        body += f"--{boundary}--\r\n".encode()
        request = urllib.request.Request(
            f"http://127.0.0.1:{self.port}/api/v1/products/{product}/releases", data=body,
            headers={"Content-Type": f"multipart/form-data; boundary={boundary}",
                     "Authorization": f"Bearer {key}"})
        try:
            with urllib.request.urlopen(request, timeout=30) as response:
                return response.status, json.load(response)
        except urllib.error.HTTPError as error:
            return error.code, json.load(error)

    def stop(self):
        if self.process is not None and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=15)
            except subprocess.TimeoutExpired:
                self.process.kill()


class UpdateServer:
    """The host side of test/test_hw_ota: serves the Manifests and the test's own app image as
    the update, and tells each boot which version it runs (see the test for the four boots)."""

    # The version each boot runs, and the version stable.json offers it. The fifth runs the 4.0.0
    # the fourth was sent by upload.
    BOOTS = {1: ("1.0.0", "2.0.0"), 2: ("2.0.0", "3.0.0"), 3: ("3.0.0", "3.0.0"),
             4: ("2.0.0", "2.0.0"), 5: ("4.0.0", "4.0.0")}
    UPLOADED = "4.0.0"
    OTHER = {"app0": "app1", "app1": "app0"}

    def __init__(self, image, server_binary=None):
        self.image = image
        self.folder = tempfile.mkdtemp(prefix="espmgr-ota-")
        self.boot = 0
        self.first_slot = None
        self.server = None
        self.backend = EspManagerServer(server_binary, self.folder) if server_binary else None

    def start(self):
        firmware = os.path.join(self.folder, "firmware.bin")
        shutil.copy(self.image, firmware)
        # Signed for 2.0.0 and relabelled as 9.0.0: refused at the check, before downloading.
        self.sign(firmware, "2.0.0", "relabelled.json", channel="relabelled",
                  change={"version": "9.0.0"})
        # A good Manifest for "stable", served as another channel's.
        self.sign(firmware, "9.0.0", "elsewhere.json", channel="stable")
        # Signed over an image of the same size with one byte changed, pointing at the real
        # one: downloaded, then refused for its SHA-256.
        other = os.path.join(self.folder, "other.bin")
        with open(firmware, "rb") as file:
            image = bytearray(file.read())
        image[len(image) // 2] ^= 0xff
        with open(other, "wb") as file:
            file.write(image)
        self.sign(other, "9.0.0", "tampered.json", channel="tampered")
        # What the fourth boot is sent from a file, and the same relabelled.
        self.sign(firmware, self.UPLOADED, "upload.json")
        self.sign(firmware, self.UPLOADED, "upload-relabelled.json", change={"version": "5.0.0"})

        handler_class = QuietHandler
        if self.backend is not None:
            handler_class = type("ProxyingHandler", (QuietHandler,), {"backend_port": self.backend.start()})
            self.check_refusals(firmware, other)

        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(os.path.join(KEYS, "test-server-cert.pem"),
                                os.path.join(KEYS, "test-server-key.pem"))
        handler = lambda *args, **kwargs: handler_class(*args, directory=self.folder, **kwargs)
        self.server = ThreadingHTTPServer(("0.0.0.0", UPDATE_PORT), handler)
        self.server.socket = context.wrap_socket(self.server.socket, server_side=True)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        print(f"==> Serving updates on port {UPDATE_PORT} from {self.folder}", flush=True)

    def check_refusals(self, firmware, other):
        """The Manifests the first boot refuses never get onto a real Update Server either."""
        key = self.backend.add_product("refusals")
        for name, channel, image, code in [
                ("relabelled.json", "relabelled", firmware, "signature-invalid"),
                ("elsewhere.json", "elsewhere", firmware, "signature-invalid")]:
            status, answer = self.backend.upload("refusals", key, channel,
                                                 os.path.join(self.folder, name), image)
            if answer.get("error") != code:
                raise RuntimeError(f"esp-manager-server answered {status} {answer} to {name}, "
                                   f"not {code}")
            print(f"==> esp-manager-server refuses {name}: {code}", flush=True)

    def sign(self, image, version, name, channel="stable", change=None):
        """Signs `image` for `channel` as `name`; `change` then edits fields after signing."""
        out = os.path.join(self.folder, name)
        subprocess.run([sys.executable, SIGN, "sign", "--key",
                        os.path.join(KEYS, "test-signing-key.pem"), "--version", version,
                        "--channel", channel, "--url", "firmware.bin",
                        "--notes", f"Test release {version}", "--out", out, image], check=True)
        if change:
            with open(out, encoding="utf-8") as file:
                manifest = json.load(file)
            manifest.update(change)
            with open(out, "w", encoding="utf-8") as file:
                json.dump(manifest, file)

    def next_boot(self, slot):
        """The answer to "ESPMGR-HW OTA <slot>": "<boot> <version> <server> <expected slot>"."""
        if self.server is None:
            self.start()
        self.boot += 1
        if self.boot == 1:
            self.first_slot = slot
            expected = "-"
        elif self.boot in (3, 5):
            expected = self.first_slot
        else:
            expected = self.OTHER.get(self.first_slot, "?")
        running, offered = self.BOOTS.get(self.boot, self.BOOTS[5])
        firmware = os.path.join(self.folder, "firmware.bin")
        self.sign(firmware, offered, "stable.json")
        if self.backend is None:
            return f"{self.boot} {running} https://{UPDATE_ADDRESS}:{UPDATE_PORT}/ {expected}"
        # A product per boot: each offers one version, and the fourth an older one than the
        # second, which the server rightly refuses on the same channel.
        product = f"boot{self.boot}"
        key = self.backend.add_product(product)
        status, answer = self.backend.upload(product, key, "stable",
                                             os.path.join(self.folder, "stable.json"), firmware)
        if status != 201:
            raise RuntimeError(f"esp-manager-server refused {offered} for {product}: {answer}")
        print(f"==> Uploaded {offered} to esp-manager-server as {product}/stable", flush=True)
        return f"{self.boot} {running} https://{UPDATE_ADDRESS}:{UPDATE_PORT}/{product}/ {expected}"

    def upload_fields(self, name):
        with open(os.path.join(self.folder, name), encoding="utf-8") as file:
            manifest = json.load(file)
        return {key: str(manifest[key]) for key in
                ("version", "size", "sha256", "manifestSignature", "notes", "minimumVersion",
                 "downgradeFrom") if key in manifest}

    def upload_token(self, ip):
        """The host side of the fourth boot's upload, up to the image: a relabelled Manifest is
        refused, the real one gets a port and token, and a wrong token, and the right token from
        another of this host's addresses, get no answer. Returns (answer for the board, port,
        token): "READY <port>", or "FAIL <what failed>"."""
        url = f"http://{ip}"
        try:
            # Any refusal from the Management Interface gives the challenge.
            status, _, _, challenge = digest_request(url, "GET", "/api/status",
                                                     MANAGEMENT_PASSWORD, 1)
            if status != 200:
                return f"FAIL /api/status answered {status}", None, None
            status, _, body, _ = digest_request(url, "POST", "/api/updates/upload",
                                                MANAGEMENT_PASSWORD, 2, challenge,
                                                self.upload_fields("upload-relabelled.json"))
            if status != 409 or json.loads(body or b"{}").get("error") != "signature-invalid":
                return f"FAIL a relabelled Manifest got {status} {body!r}", None, None
            print("==> Upload of a relabelled Manifest refused: signature-invalid", flush=True)

            fields = self.upload_fields("upload.json")
            status, _, body, _ = digest_request(url, "POST", "/api/updates/upload",
                                                MANAGEMENT_PASSWORD, 3, challenge, fields)
            if status != 200:
                return f"FAIL the upload request got {status} {body!r}", None, None
            answer = json.loads(body)
            port, token = int(answer["port"]), answer["token"]
            if not re.fullmatch(r"[0-9a-f]{32}", token):
                return "FAIL the token isn't 32 hex digits", None, None
            print(f"==> Upload port {port}, token received", flush=True)

            # A wrong token: the connection is closed without an answer.
            wrong = "0" * 32 if token != "0" * 32 else "1" * 32
            reply = upload_head_only(ip, port, wrong, fields["size"])
            if reply:
                return f"FAIL a wrong token got an answer: {reply!r}", None, None
            print("==> A wrong token got no answer", flush=True)

            # The right token from another client: this host's address on its other network.
            # The board answers it through its gateway, which is this host.
            other = other_address(ip)
            if other is None:
                return "FAIL this host has no second address to send from", None, None
            reply = upload_head_only(ip, port, token, fields["size"], source=other)
            if reply:
                return f"FAIL another client got an answer: {reply!r}", None, None
            print(f"==> The right token from {other} got no answer", flush=True)
            return f"READY {port}", port, token
        except (OSError, RuntimeError, ValueError, KeyError, urllib.error.URLError) as error:
            return f"FAIL request failed: {error}", None, None

    def upload_send(self, ip, port, token):
        """Sends the image the way curl does, waiting for 100 Continue. Returns "ok" or what
        failed."""
        with open(os.path.join(self.folder, "firmware.bin"), "rb") as file:
            image = file.read()
        try:
            with socket.create_connection((ip, port), timeout=30) as sock:
                sock.sendall(f"POST /upload?token={token} HTTP/1.1\r\nHost: {ip}:{port}\r\n"
                             f"Content-Type: application/octet-stream\r\n"
                             f"Content-Length: {len(image)}\r\nExpect: 100-continue\r\n\r\n"
                             .encode())
                head = read_head(sock)
                if not head.startswith(b"HTTP/1.1 100"):
                    return f"expected 100 Continue, got {head[:40]!r}"
                start = time.monotonic()
                sock.sendall(image)
                head = read_head(sock)
                elapsed = time.monotonic() - start
            if not head.startswith(b"HTTP/1.1 200"):
                return f"the upload got {head.splitlines()[0] if head else b'no answer'!r}"
            print(f"==> Uploaded {len(image)} bytes in {elapsed:.1f} s", flush=True)
            return "ok"
        except OSError as error:
            return f"the upload failed: {error}"

    def stop(self):
        if self.server is not None:
            self.server.shutdown()
            self.server.server_close()
        if self.backend is not None:
            self.backend.stop()
            log = self.backend.log()
            if log:
                print("==> esp-manager-server's log:\n" + log, flush=True)
        shutil.rmtree(self.folder, ignore_errors=True)


def flash(port, firmware, attempts=3, wait_s=15):
    """Writes the image. A USB-Serial/JTAG port (S3, C3) is missing while the board restarts, so
    wait for it to appear, and try again when esptool loses it, before giving up."""
    print(f"==> Flashing {firmware} to {port}", flush=True)
    for attempt in range(1, attempts + 1):
        deadline = time.monotonic() + wait_s
        while not os.path.exists(port) and time.monotonic() < deadline:
            time.sleep(0.2)
        result = subprocess.run(
            [sys.executable, "-m", "esptool", "--port", port, "--baud", "460800",
             "write-flash", "0x0", firmware],
        )
        if result.returncode == 0:
            return
        if attempt < attempts:
            print(f"==> Flashing failed (attempt {attempt} of {attempts}), trying again", flush=True)
    raise subprocess.CalledProcessError(result.returncode, result.args)


def open_port(port, timeout_s=15):
    """Opens the port without touching DTR/RTS, which would reset the board or put it into
    download mode. A USB-Serial/JTAG port disappears for a moment after a reset, so retry."""
    deadline = time.monotonic() + timeout_s
    while True:
        conn = serial.Serial()
        conn.port = port
        conn.baudrate = BAUD
        conn.timeout = 0.2
        conn.dtr = False
        conn.rts = False
        try:
            conn.open()
            return conn
        except serial.SerialException:
            if time.monotonic() > deadline:
                raise
            time.sleep(0.5)


def reset(conn):
    conn.dtr = False
    conn.rts = True
    time.sleep(0.1)
    conn.rts = False


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


def http_checks(ip):
    """Runs the host side of test_http_server_answers_the_host. Returns "ok" or what failed."""
    base = f"http://{ip}"
    try:
        with urllib.request.urlopen(f"{base}/hw?name=rig", timeout=5) as response:
            body = response.read().decode()
            if response.status != 200 or body != "name=rig":
                return f"/hw answered {response.status} {body!r}"
            if response.headers.get("X-Espmgr") != "rig":
                return "/hw lacks the header set with sendHeader()"

        with urllib.request.urlopen(f"{base}/page", timeout=5) as response:
            encoding = response.headers.get("Content-Encoding", "")
            if response.status != 200 or encoding != "gzip":
                return f"/page answered {response.status} with Content-Encoding {encoding!r}"
            page = gzip.decompress(response.read()).decode()
            if not page.startswith("<!doctype html>") or "const STRINGS = {" not in page:
                return "/page is not the generated portal page"

        no_redirect = urllib.request.build_opener(NoRedirect)
        try:
            no_redirect.open(f"{base}/nowhere", timeout=5)
            return "/nowhere was not redirected"
        except urllib.error.HTTPError as error:
            location = error.headers.get("Location", "")
            if error.code != 302 or not location.endswith("/hw"):
                return f"/nowhere answered {error.code} to {location!r}"
    except (OSError, urllib.error.URLError) as error:
        return f"request failed: {error}"
    return "ok"


def dns_lookup(server, name, timeout_s=5):
    """Asks `server` for the A record of `name` and returns the first address, or None."""
    query = struct.pack(">HHHHHH", 0x4553, 0x0100, 1, 0, 0, 0)
    query += b"".join(bytes([len(part)]) + part.encode() for part in name.split(".")) + b"\0"
    query += struct.pack(">HH", 1, 1)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.settimeout(timeout_s)
        sock.sendto(query, (server, 53))
        answer, _ = sock.recvfrom(512)
    if len(answer) < 12 or struct.unpack(">H", answer[6:8])[0] == 0:
        return None
    # The last record's data, which for a single A answer is its four address bytes.
    return socket.inet_ntoa(answer[-4:])


def portal_checks(ip):
    """Runs the host side of test_portal_refuses_requests_from_the_test_network: the
    Provisioning Portal only answers on its own access point, and its captive DNS server
    answers every name with the access point's address. Returns "ok" or what failed."""
    # One UDP packet can get lost, so ask again as a phone's resolver would, and say so.
    for attempt in range(1, DNS_ATTEMPTS + 1):
        try:
            address = dns_lookup(ip, "connectivitycheck.gstatic.com", timeout_s=3)
            print(f"==> DNS attempt {attempt}: answered", flush=True)
            break
        except OSError as error:
            print(f"==> DNS attempt {attempt}: {error}", flush=True)
            if attempt == DNS_ATTEMPTS:
                return f"DNS query failed {DNS_ATTEMPTS} times: {error}"
    if address != "192.168.4.1":
        return f"DNS answered {address}, not 192.168.4.1"
    for path in ("/", "/hotspot-detect.html"):
        try:
            with urllib.request.urlopen(f"http://{ip}{path}", timeout=5) as response:
                return f"{path} answered {response.status} on the test network"
        except urllib.error.HTTPError as error:
            if error.code != 403:
                return f"{path} answered {error.code}, not 403"
        except (OSError, urllib.error.URLError) as error:
            return f"{path} failed: {error}"
    return "ok"


def md5(text):
    return hashlib.md5(text.encode()).hexdigest()


def digest_fields(header):
    """The fields of a WWW-Authenticate: Digest header."""
    return dict(re.findall(r'(\w+)="?([^",]*)"?', header.split(" ", 1)[1]))


def upload_head_only(ip, port, token, size, source=None):
    """Sends an upload's request line and headers, but no image, and returns what the device
    answers before it closes the connection (b"" for nothing)."""
    with socket.create_connection((ip, port), timeout=15,
                                  source_address=(source, 0) if source else None) as sock:
        sock.sendall(f"POST /upload?token={token} HTTP/1.1\r\nHost: {ip}:{port}\r\n"
                     f"Content-Length: {size}\r\n\r\n".encode())
        try:
            return sock.recv(64)
        except ConnectionResetError:
            return b""


def other_address(ip):
    """This host's address on the network of its default route, when that isn't the one it
    reaches `ip` from: a second client for the board. None when there's no such address."""
    def local_towards(target):
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            try:
                probe.connect((target, 9))
                return probe.getsockname()[0]
            except OSError:
                return None
    own = local_towards(ip)
    other = local_towards("192.0.2.1")
    return other if other and other != own else None


def read_head(sock):
    """Reads an HTTP answer's status line and headers (and whatever follows in the same
    packets); b"" when the connection closes first."""
    data = b""
    while b"\r\n\r\n" not in data:
        chunk = sock.recv(1024)
        if not chunk:
            return data
        data += chunk
    return data


def digest_get(url, path, password, count, challenge=None):
    """GET `path` with Digest credentials; see digest_request()."""
    return digest_request(url, "GET", path, password, count, challenge)


def digest_request(url, method, path, password, count, challenge=None, fields=None):
    """`method` `path` with Digest credentials (qop=auth), POSTing `fields` as a form with the
    Management Interface's X-Requested-With. Asks for a challenge first unless one is given.
    Returns (status, headers, body, challenge)."""
    if challenge is None:
        try:
            urllib.request.urlopen(url + path, timeout=5)
            raise RuntimeError(f"{path} answered without credentials")
        except urllib.error.HTTPError as error:
            if error.code != 401:
                raise RuntimeError(f"{path} without credentials answered {error.code}, not 401")
            challenge = digest_fields(error.headers.get("WWW-Authenticate", ""))
    nc = f"{count:08x}"
    cnonce = "72696721"
    ha1 = md5(f"{MANAGEMENT_USER}:{challenge['realm']}:{password}")
    ha2 = md5(f"{method}:{path}")
    response = md5(f"{ha1}:{challenge['nonce']}:{nc}:{cnonce}:auth:{ha2}")
    header = (f'Digest username="{MANAGEMENT_USER}", realm="{challenge["realm"]}", '
              f'nonce="{challenge["nonce"]}", uri="{path}", algorithm=MD5, qop=auth, nc={nc}, '
              f'cnonce="{cnonce}", response="{response}"')
    headers = {"Authorization": header}
    data = None
    if fields is not None:
        data = urllib.parse.urlencode(fields).encode()
        headers["X-Requested-With"] = "EspManager"
        headers["Content-Type"] = "application/x-www-form-urlencoded"
    request = urllib.request.Request(url + path, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(request, timeout=10) as answer:
            return answer.status, answer.headers, answer.read(), challenge
    except urllib.error.HTTPError as error:
        return error.code, error.headers, error.read(), challenge


def management_checks(ip, hostname, ssid, password):
    """Runs the host side of test_management_interface_logs_the_host_in: the Management
    Interface asks for Digest credentials, refuses a wrong password and a replayed request, and
    serves the status, the page and the Branding the test set to the right one. Then it saves the
    test network again with the static address 10.42.0.5 (#54), which the board checks next, after
    an invalid subnet mask is refused. Returns "ok" or what failed."""
    url = f"http://{ip}"
    try:
        status, _, _, challenge = digest_get(url, "/api/status", "wrong password", 1)
        if challenge.get("qop") != "auth" or challenge.get("realm") != hostname:
            return f"unexpected challenge {challenge}"
        if status != 401:
            return f"a wrong password got {status}, not 401"

        status, _, body, challenge = digest_get(url, "/api/status", MANAGEMENT_PASSWORD, 1)
        if status != 200:
            return f"the right password got {status} for /api/status"
        data = json.loads(body)
        if data.get("hostname") != hostname or data.get("ip") != ip or \
                data.get("connection") != "Connected":
            return f"/api/status answered {data}"

        status, _, _, _ = digest_get(url, "/api/status", MANAGEMENT_PASSWORD, 1, challenge)
        if status != 401:
            return f"a replayed request got {status}, not 401"

        status, headers, body, _ = digest_get(url, "/", MANAGEMENT_PASSWORD, 2, challenge)
        if status != 200 or headers.get("Content-Encoding") != "gzip":
            return f"/ answered {status} with Content-Encoding {headers.get('Content-Encoding')!r}"
        if '"manageTitle"' not in gzip.decompress(body).decode():
            return "/ is not the Management Interface page"

        # The Branding test_hw_espmanager sets in setup().
        expected = {
            "/api/ui": ("application/json",
                        b'{"title":"EspManager rig","logo":true,"theme":"dark"}'),
            "/custom.css": ("text/css", b":root { --accent: #0f766e; }"),
            "/logo": ("image/svg+xml", None),
        }
        for count, (path, (kind, content)) in enumerate(expected.items(), start=3):
            status, headers, body, _ = digest_get(url, path, MANAGEMENT_PASSWORD, count,
                                                  challenge)
            if status != 200 or headers.get("Content-Type") != kind or \
                    headers.get("Cache-Control") != "no-cache":
                return (f"{path} answered {status}, {headers.get('Content-Type')!r}, "
                        f"Cache-Control {headers.get('Cache-Control')!r}")
            if content is not None and body != content:
                return f"{path} answered {body!r}"
            if content is None and not body.startswith(b"<svg"):
                return f"{path} is not the logo"

        # Static addressing from the web (US13.2.1, US13.2.2). Below the access point's DHCP range.
        fields = {"ssid": ssid, "password": password, "addressing": "static", "ip": "10.42.0.5",
                  "gateway": "10.42.0.1", "subnet": "255.255.0.255", "dns1": "10.42.0.1",
                  "dns2": ""}
        status, _, body, _ = digest_request(url, "POST", "/api/networks/add", MANAGEMENT_PASSWORD,
                                            6, challenge, fields)
        if status != 400 or json.loads(body).get("error") != "subnet-invalid":
            return f"an invalid subnet mask got {status} {body!r}"
        fields["subnet"] = "255.255.255.0"
        status, _, body, _ = digest_request(url, "POST", "/api/networks/add", MANAGEMENT_PASSWORD,
                                            7, challenge, fields)
        if status != 200 or '"ip":"10.42.0.5"' not in body.decode():
            return f"saving a static address got {status} {body!r}"
    except (OSError, RuntimeError, ValueError, urllib.error.URLError) as error:
        return f"request failed: {error}"
    return "ok"


class Switcher:
    """Runs ESPMGR_TEST_SWITCH and remembers whether the access point must be switched back."""

    def __init__(self, command):
        self.command = shlex.split(command) if command else []
        self.on_b = False

    def switch(self, which):
        if which not in ("a", "b"):
            return f"unknown network {which!r}"
        try:
            subprocess.run(self.command + [which], check=True, timeout=60,
                           stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        except subprocess.CalledProcessError as error:
            return f"switch {which} failed: {error.stderr.strip() or error.returncode}"
        except (OSError, subprocess.TimeoutExpired) as error:
            return f"switch {which} failed: {error}"
        self.on_b = which == "b"
        return "ok"

    def restore(self):
        if self.on_b:
            print(f"==> Switching the access point back: {self.switch('a')}", flush=True)


def run(conn, ssid, password, ssid_b, switcher, updates, timeout_s):
    """Talks to the board until Unity prints its summary. Returns (results, summary)."""
    results = []
    summary = None
    answered = False
    reset_sent = False
    upload = None
    start = time.monotonic()
    buffer = b""
    while time.monotonic() - start < timeout_s:
        # No sign of life: the board may have started before the port was open.
        if not answered and not reset_sent and time.monotonic() - start > 8:
            print("==> No answer, resetting the board", flush=True)
            reset(conn)
            reset_sent = True

        try:
            buffer += conn.read(conn.in_waiting or 1)
        except (serial.SerialException, OSError):
            # A native USB port disappears for a moment when the board restarts.
            print("==> The port went away, opening it again", flush=True)
            conn.close()
            conn = open_port(conn.port)
            continue
        while b"\n" in buffer:
            raw, buffer = buffer.split(b"\n", 1)
            line = raw.decode(errors="replace").rstrip("\r")
            print(line, flush=True)

            if line == "ESPMGR-HW READY" and not answered:
                if ssid and ssid_b:
                    conn.write(f"WIFI\t{ssid}\t{password}\t{ssid_b}\n".encode())
                    print(f"==> Sent test networks {ssid} and {ssid_b}", flush=True)
                elif ssid:
                    conn.write(f"WIFI\t{ssid}\t{password}\n".encode())
                    print(f"==> Sent test network {ssid}", flush=True)
                else:
                    conn.write(b"NOWIFI\n")
                    print("==> No test network set; network tests will be ignored", flush=True)
                answered = True
            elif line == "ESPMGR-HW RESTARTED":
                conn.write(b"RESTART OK\n")
            elif line.startswith("ESPMGR-HW HTTP "):
                outcome = http_checks(line.split(" ", 2)[2])
                print(f"==> HTTP checks: {outcome}", flush=True)
                conn.write(f"HTTP DONE {outcome}\n".encode())
            elif line.startswith("ESPMGR-HW PORTAL "):
                outcome = portal_checks(line.split(" ", 2)[2])
                print(f"==> Portal checks: {outcome}", flush=True)
                conn.write(f"PORTAL DONE {outcome}\n".encode())
            elif line.startswith("ESPMGR-HW MGMT "):
                _, _, ip, hostname = line.split(" ", 3)
                outcome = management_checks(ip, hostname, ssid, password)
                print(f"==> Management Interface checks: {outcome}", flush=True)
                conn.write(f"MGMT DONE {outcome}\n".encode())
            elif line.startswith("ESPMGR-HW SWITCH "):
                which = line.split(" ", 2)[2]
                outcome = switcher.switch(which) if switcher.command else "no switch command"
                print(f"==> Switched the access point to {which}: {outcome}", flush=True)
                conn.write(f"SWITCH DONE {outcome}\n".encode())
            elif line.startswith("ESPMGR-HW OTA "):
                if updates is None:
                    answer = "OTA NONE"
                else:
                    answer = "OTA " + updates.next_boot(line.split(" ", 2)[2])
                print(f"==> {answer}", flush=True)
                conn.write(f"{answer}\n".encode())
            elif line.startswith("ESPMGR-HW UPLOAD "):
                ip_or_send = line.split(" ", 2)[2]
                if updates is None:
                    answer = "UPLOAD FAIL no update server"
                elif ip_or_send == "SEND":
                    answer = "UPLOAD DONE " + (updates.upload_send(*upload) if upload else
                                               "no token")
                else:
                    reply, port, token = updates.upload_token(ip_or_send)
                    upload = (ip_or_send, port, token) if port else None
                    answer = "UPLOAD " + reply
                print(f"==> {answer}", flush=True)
                conn.write(f"{answer}\n".encode())
            elif (match := RESULT.match(line)):
                results.append(match.groupdict())
            elif (match := SUMMARY.match(line)):
                summary = {k: int(v) for k, v in match.groupdict().items()}
                return results, summary
    return results, summary


def write_junit(path, name, results, summary, elapsed):
    suite = ET.Element("testsuite", name=name, time=f"{elapsed:.1f}", tests=str(len(results)),
                       failures=str(sum(r["status"] == "FAIL" for r in results)),
                       skipped=str(sum(r["status"] == "IGNORE" for r in results)))
    for result in results:
        case = ET.SubElement(suite, "testcase", name=result["name"], classname=name,
                             file=result["file"], line=result["line"])
        if result["status"] == "FAIL":
            ET.SubElement(case, "failure", message=result["message"] or "failed")
        elif result["status"] == "IGNORE":
            ET.SubElement(case, "skipped", message=result["message"] or "ignored")
    if summary is None:
        case = ET.SubElement(suite, "testcase", name="run_finished", classname=name)
        ET.SubElement(case, "failure", message="the board did not finish the test run")
    ET.ElementTree(suite).write(path, encoding="unicode", xml_declaration=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", required=True)
    parser.add_argument("--firmware", help="flash image to write at offset 0")
    parser.add_argument("--no-flash", action="store_true", help="run what is already on the board")
    parser.add_argument("--junit", help="write a JUnit XML report here")
    parser.add_argument("--name", default="hw", help="test suite name in the report")
    parser.add_argument("--timeout", type=int, default=300, help="seconds for the whole run")
    args = parser.parse_args()

    if not args.no_flash:
        if not args.firmware:
            parser.error("--firmware is required unless --no-flash is given")
        flash(args.port, args.firmware)

    ssid = os.environ.get("ESPMGR_TEST_SSID", "")
    password = os.environ.get("ESPMGR_TEST_PASSWORD", "")
    switcher = Switcher(os.environ.get("ESPMGR_TEST_SWITCH", ""))
    ssid_b = os.environ.get("ESPMGR_TEST_SSID_B", "") if ssid and switcher.command else ""

    updates = None
    timeout = args.timeout
    if args.firmware:
        app = os.path.join(os.path.dirname(args.firmware), "app", os.path.basename(args.firmware))
        if os.path.exists(app):
            updates = UpdateServer(app, os.environ.get("ESPMGR_UPDATE_SERVER", ""))
            timeout = max(timeout, UPDATE_TIMEOUT)

    start = time.monotonic()
    try:
        with open_port(args.port) as conn:
            if args.no_flash:
                reset(conn)
            results, summary = run(conn, ssid, password, ssid_b, switcher, updates, timeout)
    finally:
        switcher.restore()
        if updates is not None:
            updates.stop()
    elapsed = time.monotonic() - start

    if args.junit:
        write_junit(args.junit, args.name, results, summary, elapsed)

    if summary is None:
        print(f"==> The board did not finish within {timeout} s", flush=True)
        return 1
    # A test that restarts the board reports earlier boots' results before the last summary.
    failures = sum(r["status"] == "FAIL" for r in results)
    print(f"==> {len(results)} results, {failures} failures; the last boot's summary: "
          f"{summary['tests']} tests, {summary['failures']} failures, "
          f"{summary['ignored']} ignored", flush=True)
    return 1 if failures or summary["failures"] else 0


if __name__ == "__main__":
    sys.exit(main())
