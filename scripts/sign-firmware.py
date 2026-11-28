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

  scripts/sign-firmware.py statement [--channel NAME] <manifest.json>
      Prints the Signed Statement of a Manifest for a channel: the exact bytes manifestSignature
      signs.

manifestSignature is ECDSA P-256 over the SHA-256 of the Signed Statement, a fixed text built
from the version, size, SHA-256, channel, minimumVersion, downgradeFrom and notes, DER-encoded
and base64, as the device checks it before downloading. The legacy signature covers only the
image's SHA-256. Signing uses the openssl command, so no Python packages are needed.
"""

import argparse
import base64
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile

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
    signing.set_defaults(run=sign)

    show = commands.add_parser("statement", help="print the Signed Statement of a Manifest")
    show.add_argument("manifest")
    show.add_argument("--channel", default="stable")
    show.set_defaults(run=print_statement)

    args = parser.parse_args()
    args.run(args)


if __name__ == "__main__":
    main()
