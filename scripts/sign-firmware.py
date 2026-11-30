#!/usr/bin/env python3
"""Sign firmware for EspManager's firmware updates and write its Manifest.

Usage:
  scripts/sign-firmware.py new-key <signing-key.pem>
      Makes a new ECDSA P-256 Signing Key and prints its Public Key, the PEM text for
      esp.updates().setPublicKey(). Keep the Signing Key secret and out of the repository.

  scripts/sign-firmware.py sign --key <signing-key.pem> --version <x.y.z> [options] <firmware.bin>
      Signs the image for one Update Channel and writes its Manifest for the Update Server:
        --channel NAME          the Update Channel (default: stable); a Manifest signed for one
                                channel is refused on any other
        --out FILE              where to write the Manifest (default: <channel>.json next to
                                the image)
        --url URL               the image's URL, absolute or relative to the Manifest
                                (default: the image's file name)
        --notes TEXT            release notes, plain text, at most 1024 bytes
        --notes-file FILE       release notes read from a file
        --minimum-version X     devices older than this refuse the update (TooOld)
        --downgrade-from X,Y    makes this a downgrade: devices running exactly X or Y (newer
                                than --version) that call allowDowngrade() go back to --version
        --no-legacy-signature   leaves out the image signature that devices on EspManager 0.6.0
                                check; use it once no such devices are left

        --server URL            the Update Server the firmware uses (setServer()); signing
                                stops if the server's certificate chain ends at a root that
                                isn't in the firmware's certificate bundle
        --root-ca FILE          the PEM the sketch gives setRootCa(), when it does: the device
                                then trusts only those roots, not the bundle

      It also writes a note on the certificate roots built into the firmware, as
      <manifest>.roots.txt next to the Manifest: when each root expires and when root programs
      stop trusting it for HTTPS (see docs/update-security.md).

  scripts/sign-firmware.py roots [--server URL] [--root-ca FILE] <firmware.bin>
      Prints that note for an image, without signing it.

  scripts/sign-firmware.py statement [--channel NAME] <manifest.json>
      Prints the Signed Statement of a Manifest for a channel: the exact bytes manifestSignature
      signs.

The root dates come from root-cas.json next to this script (scripts/update-root-cas.py makes
it from the CCADB); --roots-data names another copy.

manifestSignature is ECDSA P-256 over the SHA-256 of the Signed Statement, a fixed text built
from the version, size, SHA-256, channel, minimumVersion, downgradeFrom and notes, DER-encoded
and base64, as the device checks it before downloading. The legacy signature covers only the
image's SHA-256. Signing uses the openssl command, so no Python packages are needed.
"""

import argparse
import base64
import datetime
import hashlib
import json
import os
import re
import socket
import struct
import subprocess
import sys
import tempfile
import urllib.parse

MAX_NOTES = 1024
MAX_MANIFEST = 4096
MAX_DOWNGRADE_FROM = 8
CHANNEL = re.compile(r"^[A-Za-z0-9_-]{1,32}$")
# SemVer 2.0, as the device parses it.
SEMVER = re.compile(
    r"^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)"
    r"(?:-((?:0|[1-9]\d*|\d*[A-Za-z-][0-9A-Za-z-]*)(?:\.(?:0|[1-9]\d*|\d*[A-Za-z-][0-9A-Za-z-]*))*))?"
    r"(?:\+([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?$"
)


def semver_key(version):
    """A sort key with SemVer 2.0 precedence; build metadata doesn't count."""
    core, _, pre = version.split("+")[0].partition("-")
    numbers = tuple(int(part) for part in core.split("."))
    if not pre:
        return numbers, (1,)
    # Numeric identifiers sort below alphanumeric ones, and a release above its pre-releases.
    parts = tuple((0, int(p), "") if p.isdigit() else (1, 0, p) for p in pre.split("."))
    return numbers, (0, parts)


def is_newer(a, b):
    return semver_key(a) > semver_key(b)


def statement(manifest, channel):
    """The Signed Statement: the bytes manifestSignature signs (espmgr-manifest-v1)."""
    notes = manifest.get("notes", "").encode()
    text = (
        "espmgr-manifest-v1\n"
        f"version:{manifest['version']}\n"
        f"size:{manifest['size']}\n"
        f"sha256:{manifest['sha256'].lower()}\n"
        f"channel:{channel}\n"
        f"minimumVersion:{manifest.get('minimumVersion', '')}\n"
        f"downgradeFrom:{manifest.get('downgradeFrom', '')}\n"
        f"notes:{len(notes)}\n"
    ).encode()
    return text + notes + b"\n"


def fail(message):
    print(f"sign-firmware: {message}", file=sys.stderr)
    sys.exit(1)


def openssl(*args, data=None):
    try:
        result = subprocess.run(["openssl", *args], input=data, capture_output=True, check=False)
    except FileNotFoundError:
        fail("the openssl command is needed")
    if result.returncode != 0:
        fail(f"openssl {args[0]} failed: {result.stderr.decode(errors='replace').strip()}")
    return result.stdout


def public_key(key_file):
    return openssl("ec", "-in", key_file, "-pubout").decode()


def new_key(args):
    if os.path.exists(args.key_file):
        fail(f"{args.key_file} already exists")
    pem = openssl("ecparam", "-name", "prime256v1", "-genkey", "-noout")
    descriptor = os.open(args.key_file, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(descriptor, "wb") as file:
        file.write(pem)
    print(f"Signing Key written to {args.key_file}. Keep it secret.", file=sys.stderr)
    print("Public Key, for esp.updates().setPublicKey():", file=sys.stderr)
    print(public_key(args.key_file), end="")


def sign_data(key, data, folder, name):
    """ECDSA P-256 over the SHA-256 of `data`, DER; checked against the Public Key, as the
    device will."""
    data_file = os.path.join(folder, f"{name}.bin")
    signature_file = os.path.join(folder, f"{name}.der")
    public_file = os.path.join(folder, "public.pem")
    with open(data_file, "wb") as file:
        file.write(data)
    signature = openssl("dgst", "-sha256", "-sign", key, data_file)
    with open(public_file, "w", encoding="ascii") as file:
        file.write(public_key(key))
    with open(signature_file, "wb") as file:
        file.write(signature)
    openssl("dgst", "-sha256", "-verify", public_file, "-signature", signature_file, data_file)
    return base64.b64encode(signature).decode()


def sign(args):
    if not SEMVER.match(args.version):
        fail(f"{args.version!r} is not a SemVer version, such as 1.2.0")
    if args.minimum_version and not SEMVER.match(args.minimum_version):
        fail(f"{args.minimum_version!r} is not a SemVer version")
    if not CHANNEL.match(args.channel):
        fail(f"{args.channel!r} is not an Update Channel: use 1 to 32 letters, digits, - or _")
    downgrade_from = []
    for part in args.downgrade_from or []:
        downgrade_from += [version.strip() for version in part.split(",") if version.strip()]
    for version in downgrade_from:
        if not SEMVER.match(version):
            fail(f"--downgrade-from {version!r} is not a SemVer version")
        if not is_newer(version, args.version):
            fail(f"--downgrade-from {version} is not newer than --version {args.version}")
    if len(downgrade_from) > MAX_DOWNGRADE_FROM:
        fail(f"--downgrade-from names more than {MAX_DOWNGRADE_FROM} versions")
    if len(set(downgrade_from)) != len(downgrade_from):
        fail("--downgrade-from names a version twice")
    notes = args.notes or ""
    if args.notes_file:
        with open(args.notes_file, encoding="utf-8") as file:
            notes = file.read().strip()
    if len(notes.encode()) > MAX_NOTES:
        fail(f"the notes are longer than {MAX_NOTES} bytes")

    with open(args.image, "rb") as file:
        image = file.read()
    if not image:
        fail(f"{args.image} is empty")
    digest = hashlib.sha256(image).hexdigest()
    # Before signing: a release that can't reach its own Update Server is never right.
    note, _ = check_roots(image, os.path.basename(args.image), args.server, args.roots_data, args.root_ca)

    manifest = {
        "version": args.version,
        "url": args.url or os.path.basename(args.image),
        "size": len(image),
        "sha256": digest,
    }
    if args.minimum_version:
        manifest["minimumVersion"] = args.minimum_version
    if downgrade_from:
        manifest["downgradeFrom"] = ",".join(downgrade_from)
    if notes:
        manifest["notes"] = notes

    with tempfile.TemporaryDirectory() as folder:
        manifest["manifestSignature"] = sign_data(
            args.key, statement(manifest, args.channel), folder, "statement"
        )
        # Devices on 0.6.0 check this one. A downgrade never carries it, so they never act on
        # one they can't judge.
        if not args.no_legacy_signature and not downgrade_from:
            manifest["signature"] = sign_data(args.key, image, folder, "image")

    text = json.dumps(manifest, indent=2, ensure_ascii=False) + "\n"
    if len(text.encode()) > MAX_MANIFEST:
        fail(f"the Manifest is longer than {MAX_MANIFEST} bytes")

    out = args.out or os.path.join(
        os.path.dirname(os.path.abspath(args.image)), f"{args.channel}.json"
    )
    with open(out, "w", encoding="utf-8") as file:
        file.write(text)
    kind = f"downgrade from {', '.join(downgrade_from)} to" if downgrade_from else "Manifest for"
    print(
        f"{kind} {args.version} ({len(image)} bytes, channel {args.channel}) written to {out}",
        file=sys.stderr,
    )
    if note is None:
        print("No certificate bundle found in the image, so no note on its roots.", file=sys.stderr)
        return
    note_file = os.path.splitext(out)[0] + ".roots.txt"
    with open(note_file, "w", encoding="utf-8") as file:
        file.write(f"{args.version} on channel {args.channel}\n\n{note}")
    print(f"\n{summary(note)}Every root and its dates: {note_file}", file=sys.stderr)


# Certificate roots ----------------------------------------------------------------------------
#
# Arduino-ESP32 builds Mozilla's list of root certificates into every image, as ESP-IDF's
# certificate bundle: each root's subject name and public key (DER), without dates. The device
# trusts a server when its certificate chain ends at one of them; dates are never checked. The
# code below finds the bundle in an image, looks its roots up in root-cas.json for their dates,
# and checks a server's real chain against it, the way the device does.

ROOTS_DATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "root-cas.json")
# How far ahead the summary warns about roots that stop being trusted.
ROOTS_WARN_YEARS = 3
ROOTS_DATA_OLD_DAYS = 365


def der_item(data, pos):
    """The DER element at pos: (tag, start of contents, end)."""
    tag = data[pos]
    length = data[pos + 1]
    pos += 2
    if length & 0x80:
        count = length & 0x7F
        if count == 0 or count > 4:
            raise ValueError("unsupported DER length")
        length = int.from_bytes(data[pos : pos + count], "big")
        pos += count
    end = pos + length
    if end > len(data):
        raise ValueError("DER element runs past the end")
    return tag, pos, end


def der_children(data, start, end):
    """The elements inside a constructed DER element: (tag, element start, contents, end)."""
    out = []
    pos = start
    while pos < end:
        tag, contents, item_end = der_item(data, pos)
        out.append((tag, pos, contents, item_end))
        pos = item_end
    return out


def der_time(data, tag, start, end):
    text = data[start:end].decode("ascii")
    if tag == 0x17:  # UTCTime, YYMMDDHHMMSSZ
        year = int(text[:2])
        text = ("19" if year >= 50 else "20") + text
    return datetime.date(int(text[:4]), int(text[4:6]), int(text[6:8]))


def key_id(spki):
    """The usual Subject Key Identifier: SHA-1 of the public key's bits."""
    _, contents, end = der_item(spki, 0)
    children = der_children(spki, contents, end)
    _, _, bits, bits_end = children[1]
    return hashlib.sha1(spki[bits + 1 : bits_end]).digest()


def certificate(der):
    """The parts of an X.509 certificate this script needs."""
    _, contents, end = der_item(der, 0)
    top = der_children(der, contents, end)
    _, tbs_start, tbs, tbs_end = top[0]
    algorithm = der_children(der, top[1][2], top[1][3])[0]
    signature = top[2]
    fields = der_children(der, tbs, tbs_end)
    if fields[0][0] == 0xA0:  # explicit version
        fields = fields[1:]
    issuer, validity, subject, spki = fields[2], fields[3], fields[4], fields[5]
    times = der_children(der, validity[2], validity[3])
    cert = {
        "issuer": der[issuer[1] : issuer[3]],
        "subject": der[subject[1] : subject[3]],
        "spki": der[spki[1] : spki[3]],
        "not_before": der_time(der, times[0][0], times[0][2], times[0][3]),
        "not_after": der_time(der, times[1][0], times[1][2], times[1][3]),
        "aki": None,
        "sha256": hashlib.sha256(der).hexdigest().upper(),
        "tbs": der[tbs_start:tbs_end],
        "signature_algorithm": der[algorithm[2] : algorithm[3]],
        "signature": der[signature[2] + 1 : signature[3]],
    }
    for tag, _, start, item_end in fields[6:]:
        if tag != 0xA3:
            continue
        _, seq, seq_end = der_item(der, start)
        for _, _, ext, ext_end in der_children(der, seq, seq_end):
            parts = der_children(der, ext, ext_end)
            oid = der[parts[0][2] : parts[0][3]]
            if oid == bytes.fromhex("551d23"):  # authorityKeyIdentifier
                value = parts[-1]
                _, aki_seq, aki_end = der_item(der, value[2])
                for aki_tag, _, aki_start, aki_item_end in der_children(der, aki_seq, aki_end):
                    if aki_tag == 0x80:
                        cert["aki"] = der[aki_start:aki_item_end]
    cert["name"] = common_name(cert["subject"])
    return cert


def name_attributes(name):
    """A DER name's attributes as {OID bytes: value}."""
    _, contents, end = der_item(name, 0)
    out = {}
    for _, _, rdn, rdn_end in der_children(name, contents, end):
        for _, _, attr, attr_end in der_children(name, rdn, rdn_end):
            parts = der_children(name, attr, attr_end)
            oid = name[parts[0][2] : parts[0][3]]
            out.setdefault(oid, name[parts[1][2] : parts[1][3]].decode("utf-8", errors="replace"))
    return out


CN, OU, O = bytes.fromhex("550403"), bytes.fromhex("55040b"), bytes.fromhex("55040a")


def common_name(name):
    """A readable name for a DER name: its CN, with the OU when the CN is only the company
    (several GlobalSign roots are just "GlobalSign")."""
    try:
        attrs = name_attributes(name)
    except (ValueError, IndexError):
        return "(unreadable name)"
    cn = attrs.get(CN) or attrs.get(OU) or attrs.get(O) or "?"
    if attrs.get(OU) and attrs.get(OU) != cn and (cn == attrs.get(O) or len(cn) < 12):
        return f"{cn} ({attrs[OU]})"
    return cn


def pem_certificates(text):
    return [
        base64.b64decode("".join(block.split()))
        for block in re.findall(r"-----BEGIN CERTIFICATE-----(.*?)-----END CERTIFICATE-----", text, re.S)
    ]


def root_id(name, key):
    """How root-cas.json (and the CCADB's "Subject + SPKI SHA256") names a root."""
    return hashlib.sha256(name + key).hexdigest().upper()


def bundle_entries_at(data, pos, count, little_endian):
    """Reads count entries (name length, key length, name, key) from pos, or None."""
    order = "<HH" if little_endian else ">HH"
    entries = []
    for _ in range(count):
        if pos + 4 > len(data):
            return None, pos
        name_len, key_len = struct.unpack_from(order, data, pos)
        start = pos + 4
        if not (8 <= name_len <= 1024 and 32 <= key_len <= 2048):
            return None, pos
        if data[start] != 0x30 or start + name_len >= len(data) or data[start + name_len] != 0x30:
            return None, pos
        entries.append((data[start : start + name_len], data[start + name_len : start + name_len + key_len]))
        pos = start + name_len + key_len
    return entries, pos


def find_bundle(image):
    """The certificate bundle in a firmware image, as a list of (subject DER, key DER), or None.

    ESP-IDF 5.5 and later (Arduino-ESP32 3.3): a table of little-endian 32-bit offsets, one per
    root, counted from the table's start, then the roots, each with little-endian 16-bit name
    and key lengths. Earlier versions: a big-endian 16-bit count, then the roots with big-endian
    lengths."""
    best = None
    # Offset table: the first offset is the table's own size.
    for pos in range(0, len(image) - 8, 4):
        first = struct.unpack_from("<I", image, pos)[0]
        if first % 4 or not 16 <= first // 4 <= 1000:
            continue
        count = first // 4
        if pos + first + 4 > len(image):
            continue
        offsets = struct.unpack_from(f"<{count}I", image, pos)
        if any(b <= a for a, b in zip(offsets, offsets[1:])):
            continue
        entries, _ = bundle_entries_at(image, pos + first, count, True)
        if entries and all(
            offsets[i + 1] - offsets[i] == 4 + len(entries[i][0]) + len(entries[i][1]) for i in range(count - 1)
        ):
            if best is None or len(entries) > len(best):
                best = entries
    if best:
        return best
    # Count, then the roots.
    for pos in range(0, len(image) - 8):
        count = struct.unpack_from(">H", image, pos)[0]
        if not 16 <= count <= 1000 or image[pos + 6] != 0x30:
            continue
        entries, _ = bundle_entries_at(image, pos + 2, count, False)
        if entries and (best is None or len(entries) > len(best)):
            best = entries
    return best


def load_roots_data(path):
    try:
        with open(path, encoding="utf-8") as file:
            return json.load(file)
    except FileNotFoundError:
        return None


def server_chain(url):
    """The certificates an HTTPS server sends, leaf first, fetched with openssl s_client."""
    parts = urllib.parse.urlsplit(url)
    if parts.scheme != "https" or not parts.hostname:
        fail(f"--server {url!r} is not an https:// URL")
    host, port = parts.hostname, parts.port or 443
    try:
        socket.inet_pton(socket.AF_INET6 if ":" in host else socket.AF_INET, host)
        sni = []
    except OSError:
        sni = ["-servername", host]
    connect = f"[{host}]:{port}" if ":" in host else f"{host}:{port}"
    try:
        result = subprocess.run(
            ["openssl", "s_client", "-connect", connect, *sni, "-showcerts"],
            input=b"", capture_output=True, timeout=30, check=False,
        )
    except FileNotFoundError:
        fail("the openssl command is needed")
    except subprocess.TimeoutExpired:
        fail(f"no answer from {connect} within 30 s")
    chain = pem_certificates(result.stdout.decode(errors="replace"))
    if not chain:
        fail(f"{connect} sent no certificates: {result.stderr.decode(errors='replace').strip()[:300]}")
    return [certificate(der) for der in chain]


# Signature algorithms of certificates, and the hash openssl verifies them with.
SIGNATURE_HASHES = {
    bytes.fromhex("2a8648ce3d040302"): "sha256",  # ecdsa-with-SHA256
    bytes.fromhex("2a8648ce3d040303"): "sha384",
    bytes.fromhex("2a8648ce3d040304"): "sha512",
    bytes.fromhex("2a864886f70d01010b"): "sha256",  # sha256WithRSAEncryption
    bytes.fromhex("2a864886f70d01010c"): "sha384",
    bytes.fromhex("2a864886f70d01010d"): "sha512",
    bytes.fromhex("2a864886f70d010105"): "sha1",
}


def signed_by(cert, key):
    """Whether key (SubjectPublicKeyInfo DER) made the certificate's signature, checked with
    openssl as the device checks it with mbedTLS."""
    digest = SIGNATURE_HASHES.get(cert["signature_algorithm"])
    if digest is None:
        return False
    pem = "-----BEGIN PUBLIC KEY-----\n" + base64.encodebytes(key).decode() + "-----END PUBLIC KEY-----\n"
    with tempfile.TemporaryDirectory() as folder:
        files = {"key.pem": pem.encode(), "tbs.der": cert["tbs"], "sig.der": cert["signature"]}
        for name, content in files.items():
            with open(os.path.join(folder, name), "wb") as file:
                file.write(content)
        result = subprocess.run(
            ["openssl", "dgst", f"-{digest}", "-verify", os.path.join(folder, "key.pem"),
             "-signature", os.path.join(folder, "sig.der"), os.path.join(folder, "tbs.der")],
            capture_output=True, check=False,
        )
    return result.returncode == 0


def chain_anchor(chain, entries):
    """Where the device's check of this chain ends: (the top certificate the server sends, the
    bundle root that vouches for it or None). Like ESP-IDF's bundle check, the chain is followed
    from the leaf through the certificates the server sends, and the issuer of the last one must
    be a root in the bundle, with the key that signed it."""
    top = chain[0]
    seen = {id(top)}
    while top["issuer"] != top["subject"]:
        parent = next((c for c in chain if c["subject"] == top["issuer"] and id(c) not in seen), None)
        if parent is None:
            break
        seen.add(id(parent))
        top = parent
    for name, key in entries:
        if name != top["issuer"]:
            continue
        if top["aki"] is not None and top["aki"] != key_id(key):
            continue
        if signed_by(top, key):
            return top, (name, key)
    return top, None


def describe_root(root_id_hex, name, data):
    info = (data or {}).get("roots", {}).get(root_id_hex)
    if info is None:
        return {"name": common_name(name), "known": False}
    return dict(info, known=True)


def trust_end(info):
    """When root programs stop trusting the root for HTTPS, and why, or (None, None)."""
    if info.get("tlsEnd"):
        return info["tlsEnd"], info.get("tlsEndBasis", "")
    return None, None


def roots_note(image_name, entries, data, server=None, anchor=None, today=None):
    """The note on the firmware's certificate roots: a summary, and every root by date."""
    today = today or datetime.date.today()
    lines = []
    roots = []
    for name, key in entries:
        info = describe_root(root_id(name, key), name, data)
        roots.append(info)
    known = [r for r in roots if r["known"]]
    lines.append(f"Certificate roots built into {image_name}: {len(roots)}.")
    if data is None:
        lines.append(
            "No root-cas.json next to sign-firmware.py, so no dates: fetch it from the same EspManager "
            "release as this script, or pass --roots-data."
        )
    else:
        lines.append(
            f"Dates from root-cas.json of {data.get('generated', '?')} (CCADB and Mozilla's root lifecycle "
            f"schedule); {len(known)} of {len(roots)} roots found in it."
        )
        try:
            age = (today - datetime.date.fromisoformat(data.get("generated", ""))).days
        except ValueError:
            age = None
        if age is not None and age > ROOTS_DATA_OLD_DAYS:
            lines.append(
                f"root-cas.json is {age // 365} year(s) old: dates set since then are missing. Use the "
                "one from a newer EspManager, or run update-root-cas.py."
            )
    lines.append(
        "The device doesn't check dates: these say when certificate authorities will move their "
        "chains away from a root, after which firmware that only trusts the old root can't reach "
        "a server that moved."
    )
    lines.append("")
    if server:
        top, root = anchor
        if root is None:
            lines.append(
                f"Update Server {server}: its chain ends at {common_name(top['issuer'])}, which is NOT "
                "in this firmware's bundle. Devices running it can't reach the server."
            )
        else:
            info = describe_root(root_id(*root), root[0], data)
            end, basis = trust_end(info)
            text = f"Update Server {server}: its chain ends at {info['name']}, which is in this firmware."
            if info.get("notAfter"):
                text += f" The root expires {info['notAfter']}"
                text += f"; root programs trust it for HTTPS until {end} ({basis})." if end else "."
            lines.append(text)
        lines.append("")
    if data is not None:
        horizon = today.replace(year=today.year + ROOTS_WARN_YEARS)
        removed = [r for r in known if r.get("mozilla") == "removed"]
        dated = sorted(
            (r for r in known if r.get("mozilla") == "included" and trust_end(r)[0]),
            key=lambda r: trust_end(r)[0],
        )
        passed = [r for r in dated if datetime.date.fromisoformat(trust_end(r)[0]) < today]
        soon = [r for r in dated if today <= datetime.date.fromisoformat(trust_end(r)[0]) <= horizon]
        if removed:
            lines.append(
                f"{len(removed)} roots are no longer in Mozilla's list; this firmware still trusts them, "
                "newer Arduino-ESP32 versions don't."
            )
        if passed:
            lines.append(
                f"{len(passed)} roots are past the date Mozilla stops trusting them for HTTPS: "
                + ", ".join(r["name"] for r in passed) + "."
            )
        if soon:
            lines.append(f"Root programs stop trusting these for HTTPS within {ROOTS_WARN_YEARS} years:")
            for r in soon:
                lines.append(f"  {trust_end(r)[0]}  {r['name']}")
        lines.append("")
    lines.append("Every root, by the date root programs stop trusting it for HTTPS:")
    lines.append(f"  {'HTTPS trust ends':16}  {'expires':10}  {'Mozilla':8}  root")

    def order(r):
        end = trust_end(r)[0] if r["known"] else None
        return (end or "9999", r.get("notAfter") or "9999", r["name"])

    for r in sorted(roots, key=order):
        end = trust_end(r)[0] if r["known"] else None
        status = r.get("mozilla", "unknown") if r["known"] else "unknown"
        lines.append(f"  {end or '-':16}  {r.get('notAfter') or '-':10}  {status:8}  {r['name']}")
    return "\n".join(lines) + "\n"


def check_roots(image, image_name, server, data_path, root_ca=None):
    """Finds the roots the firmware trusts and makes the note; stops when the server is
    unreachable. With root_ca (the PEM the sketch gives setRootCa()), those are the roots."""
    data = load_roots_data(data_path)
    if root_ca:
        with open(root_ca, encoding="ascii") as file:
            certs = [certificate(der) for der in pem_certificates(file.read())]
        if not certs:
            fail(f"--root-ca {root_ca} holds no certificate")
        entries = [(c["subject"], c["spki"]) for c in certs]
        image_name = f"{image_name} (setRootCa() with {os.path.basename(root_ca)})"
        # The certificates themselves give the expiry of roots the data doesn't know, such as
        # an own CA.
        data = dict(data or {"generated": "-"}, roots=dict((data or {}).get("roots", {})))
        for c in certs:
            data["roots"].setdefault(
                root_id(c["subject"], c["spki"]),
                {"name": c["name"], "notAfter": c["not_after"].isoformat(), "mozilla": "own"},
            )
    else:
        entries = find_bundle(image)
    if entries is None:
        return None, None
    anchor = None
    if server:
        anchor = chain_anchor(server_chain(server), entries)
    note = roots_note(image_name, entries, data, server, anchor)
    if server and anchor[1] is None:
        print(note, file=sys.stderr, end="")
        fail(f"devices running {image_name} couldn't reach {server}; not signed")
    return note, entries


def summary(note):
    """The note up to the full list, for the terminal."""
    return note.split("Every root, by the date")[0].rstrip() + "\n"


def print_roots(args):
    with open(args.image, "rb") as file:
        image = file.read()
    note, _ = check_roots(image, os.path.basename(args.image), args.server, args.roots_data, args.root_ca)
    if note is None:
        fail(f"{args.image} has no certificate bundle (built without HTTPS, or not an ESP32 image)")
    sys.stdout.write(note)


def print_statement(args):
    with open(args.manifest, encoding="utf-8") as file:
        manifest = json.load(file)
    for field in ("version", "size", "sha256"):
        if field not in manifest:
            fail(f"the Manifest has no {field}")
    sys.stdout.buffer.write(statement(manifest, args.channel))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)

    make = commands.add_parser("new-key", help="make a new Signing Key")
    make.add_argument("key_file")
    make.set_defaults(run=new_key)

    signing = commands.add_parser("sign", help="sign an image and write its Manifest")
    signing.add_argument("image")
    signing.add_argument("--key", required=True)
    signing.add_argument("--version", required=True)
    signing.add_argument("--out")
    signing.add_argument("--url")
    notes = signing.add_mutually_exclusive_group()
    notes.add_argument("--notes")
    notes.add_argument("--notes-file")
    signing.add_argument("--minimum-version")
    signing.add_argument("--channel", default="stable")
    signing.add_argument("--downgrade-from", action="append")
    signing.add_argument("--no-legacy-signature", action="store_true")
    signing.add_argument("--server")
    signing.add_argument("--roots-data", default=ROOTS_DATA)
    signing.add_argument("--root-ca")
    signing.set_defaults(run=sign)

    roots = commands.add_parser("roots", help="describe the certificate roots built into an image")
    roots.add_argument("image")
    roots.add_argument("--server")
    roots.add_argument("--roots-data", default=ROOTS_DATA)
    roots.add_argument("--root-ca")
    roots.set_defaults(run=print_roots)

    show = commands.add_parser("statement", help="print the Signed Statement of a Manifest")
    show.add_argument("manifest")
    show.add_argument("--channel", default="stable")
    show.set_defaults(run=print_statement)

    args = parser.parse_args()
    args.run(args)


if __name__ == "__main__":
    main()
