#!/usr/bin/env python3
"""Tests for sign-firmware.py's certificate root note and update-root-cas.py.

  python3 scripts/test_sign_firmware.py

testdata/esp-idf-5.5-crt-bundle.bin is the certificate bundle cut from an Arduino-ESP32 3.3.12
image (ESP-IDF 5.5): the names and public keys of its 150 roots, nothing secret.
"""

import datetime
import importlib.util
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
KEYS = os.path.join(HERE, "..", "test", "keys")


def load(name, file):
    spec = importlib.util.spec_from_file_location(name, os.path.join(HERE, file))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


signer = load("sign_firmware", "sign-firmware.py")
updater = load("update_root_cas", "update-root-cas.py")


def cert(file):
    with open(os.path.join(KEYS, file), encoding="ascii") as f:
        return signer.certificate(signer.pem_certificates(f.read())[0])


def der(tag, content):
    assert len(content) < 128
    return bytes([tag, len(content)]) + content


def fake_entries(count):
    """count made-up (name, key) pairs: real DER names (CN "root name NN"), keys that look like
    DER."""
    out = []
    for i in range(count):
        cn = der(0x30, der(0x06, bytes.fromhex("550403")) + der(0x0C, b"root name %02d" % i))
        name = der(0x30, der(0x31, cn))
        key = bytes([0x30, 40]) + bytes([i]) * 40
        out.append((name, key))
    return out


def old_bundle(entries):
    """The format before ESP-IDF 5.5: big-endian count and lengths."""
    out = struct.pack(">H", len(entries))
    for name, key in entries:
        out += struct.pack(">HH", len(name), len(key)) + name + key
    return out


def new_bundle(entries):
    """ESP-IDF 5.5: offsets table, little-endian lengths."""
    body, offsets = b"", []
    table = 4 * len(entries)
    for name, key in entries:
        offsets.append(table + len(body))
        body += struct.pack("<HH", len(name), len(key)) + name + key
    return struct.pack(f"<{len(entries)}I", *offsets) + body


def image_with(bundle, before=4000, after=3000):
    """A made-up image: noise around the bundle, the bundle 4-byte aligned like the linker does."""
    noise = bytes((i * 37 + 11) % 251 for i in range(before))
    return noise + bundle + bytes((i * 91 + 7) % 241 for i in range(after))


class BundleTest(unittest.TestCase):
    def test_reads_the_real_esp_idf_5_5_bundle(self):
        with open(os.path.join(HERE, "testdata", "esp-idf-5.5-crt-bundle.bin"), "rb") as f:
            bundle = f.read()
        entries = signer.find_bundle(image_with(bundle))
        self.assertEqual(len(entries), 150)
        names = {signer.common_name(name) for name, _ in entries}
        self.assertIn("ISRG Root X1", names)
        self.assertIn("ISRG Root X2", names)
        self.assertNotIn("DST Root CA X3", names)

    def test_reads_both_formats(self):
        entries = fake_entries(40)
        self.assertEqual(signer.find_bundle(image_with(new_bundle(entries))), entries)
        self.assertEqual(signer.find_bundle(image_with(old_bundle(entries), before=4001)), entries)

    def test_no_bundle(self):
        self.assertIsNone(signer.find_bundle(image_with(b"")))


class ChainTest(unittest.TestCase):
    def test_the_chain_must_end_at_a_root_the_firmware_has(self):
        ca, server = cert("test-ca.pem"), cert("test-server-cert.pem")
        others = fake_entries(30)
        top, root = signer.chain_anchor([server], others + [(ca["subject"], ca["spki"])])
        self.assertIs(top, server)
        self.assertEqual(root, (ca["subject"], ca["spki"]))
        # Without the CA: no anchor.
        self.assertIsNone(signer.chain_anchor([server], others)[1])
        # A root with the CA's name but another key doesn't vouch for it.
        wrong = (ca["subject"], others[0][1][:2] + bytes(40))
        self.assertIsNone(signer.chain_anchor([server], others + [wrong])[1])

    def test_the_chain_is_followed_through_what_the_server_sends(self):
        ca, server = cert("test-ca.pem"), cert("test-server-cert.pem")
        # The server also sends its CA (self-signed): the CA vouches for itself.
        top, root = signer.chain_anchor([server, ca], [(ca["subject"], ca["spki"])])
        self.assertIs(top, ca)
        self.assertIsNotNone(root)


class NoteTest(unittest.TestCase):
    def test_note(self):
        entries = fake_entries(5)
        ids = [signer.root_id(n, k) for n, k in entries]
        data = {
            "generated": "2026-11-30",
            "roots": {
                ids[0]: {"name": "Old Root", "notAfter": "2030-01-01", "mozilla": "removed"},
                ids[1]: {"name": "Passed Root", "notAfter": "2031-01-01", "mozilla": "included",
                         "tlsEnd": "2026-04-15", "tlsEndBasis": "x"},
                ids[2]: {"name": "Soon Root", "notAfter": "2035-06-04", "mozilla": "included",
                         "tlsEnd": "2028-04-15", "tlsEndBasis": "x"},
                ids[3]: {"name": "Later Root", "notAfter": "2045-01-01", "mozilla": "included",
                         "tlsEnd": "2040-01-01", "tlsEndBasis": "x"},
            },
        }
        note = signer.roots_note("fw.bin", entries, data, today=datetime.date(2026, 11, 30))
        summary = signer.summary(note)
        self.assertIn("Certificate roots built into fw.bin: 5.", summary)
        self.assertIn("4 of 5 roots found", summary)
        self.assertIn("1 roots are no longer in Mozilla's list", summary)
        self.assertIn("past the date Mozilla stops trusting them for HTTPS: Passed Root.", summary)
        self.assertIn("2028-04-15  Soon Root", summary)
        self.assertNotIn("Later Root", summary)
        # The full list, by the date HTTPS trust ends; roots without one (removed, unknown) last.
        rows = note.splitlines()[-5:]
        order = [row.split(None, 3)[3] for row in rows]
        self.assertEqual(order, ["Passed Root", "Soon Root", "Later Root", "Old Root", "root name 04"])
        self.assertEqual(rows[2].split()[:3], ["2040-01-01", "2045-01-01", "included"])
        self.assertEqual(rows[4].split()[:3], ["-", "-", "unknown"])

    def test_old_data(self):
        data = {"generated": "2024-06-01", "roots": {}}
        note = signer.roots_note("fw.bin", fake_entries(1), data, today=datetime.date(2026, 11, 30))
        self.assertIn("root-cas.json is 2 year(s) old", signer.summary(note))
        data["generated"] = "2026-01-01"
        note = signer.roots_note("fw.bin", fake_entries(1), data, today=datetime.date(2026, 11, 30))
        self.assertNotIn("old:", note)

    def test_without_data(self):
        note = signer.roots_note("fw.bin", fake_entries(3), None)
        self.assertIn("No root-cas.json", note)


class SignTest(unittest.TestCase):
    def test_sign_writes_the_note_next_to_the_manifest(self):
        script = os.path.join(HERE, "sign-firmware.py")
        key = os.path.join(KEYS, "test-signing-key.pem")
        with open(os.path.join(HERE, "testdata", "esp-idf-5.5-crt-bundle.bin"), "rb") as f:
            image = image_with(f.read())
        with tempfile.TemporaryDirectory() as folder:
            fw = os.path.join(folder, "fw.bin")
            with open(fw, "wb") as f:
                f.write(image)
            data = os.path.join(folder, "roots.json")
            with open(data, "w") as f:
                json.dump({"generated": "2026-11-30", "roots": {}}, f)
            run = subprocess.run(
                [sys.executable, script, "sign", "--key", key, "--version", "1.2.3", "--channel", "beta",
                 "--roots-data", data, fw],
                capture_output=True, text=True,
            )
            self.assertEqual(run.returncode, 0, run.stderr)
            with open(os.path.join(folder, "beta.roots.txt"), encoding="utf-8") as f:
                note = f.read()
            self.assertTrue(note.startswith("1.2.3 on channel beta\n"))
            self.assertIn("Certificate roots built into fw.bin: 150.", note)
            self.assertIn("ISRG Root X1", note)
            self.assertIn("beta.roots.txt", run.stderr)

            # No bundle: the Manifest is still written, without a note.
            with open(fw, "wb") as f:
                f.write(image_with(b""))
            os.remove(os.path.join(folder, "beta.roots.txt"))
            run = subprocess.run(
                [sys.executable, script, "sign", "--key", key, "--version", "1.2.4", "--channel", "beta", fw],
                capture_output=True, text=True,
            )
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("No certificate bundle", run.stderr)
            self.assertFalse(os.path.exists(os.path.join(folder, "beta.roots.txt")))


class UpdateRootCasTest(unittest.TestCase):
    def test_schedule(self):
        d = datetime.date
        self.assertEqual(updater.scheduled_end(d(2000, 1, 1)), d(2025, 4, 15))
        self.assertEqual(updater.scheduled_end(d(2006, 6, 1)), d(2026, 4, 15))
        self.assertEqual(updater.scheduled_end(d(2009, 12, 31)), d(2027, 4, 15))
        self.assertEqual(updater.scheduled_end(d(2011, 1, 1)), d(2028, 4, 15))
        self.assertEqual(updater.scheduled_end(d(2014, 4, 14)), d(2029, 4, 15))
        # ISRG Root X1: 15 years after.
        self.assertEqual(updater.scheduled_end(d(2015, 6, 4)), d(2030, 6, 4))
        self.assertEqual(updater.scheduled_end(d(2016, 2, 29)), d(2031, 2, 28))

    def test_ccadb_dates(self):
        self.assertEqual(updater.ccadb_date("2026.08.06"), "2026-08-06")
        self.assertEqual(updater.ccadb_date("8/6/2026"), "2026-08-06")
        self.assertIsNone(updater.ccadb_date(" "))

    def test_listed_removals(self):
        wiki = (
            "| 2012- April 14, 2014\n| April 15, 2029\n"
            "== 2027 Websites Trust Bit Removals ==\n"
            "Mozilla will remove the websites trust bit for following Root CAs on April 15, 2027:\n"
            "| COMODO ECC\n| " + "A" * 64 + "\n"
            "== Other ==\n| " + "B" * 64 + "\n"
        )
        self.assertEqual(updater.listed_removals(wiki), {"A" * 64: datetime.date(2027, 4, 15)})


if __name__ == "__main__":
    unittest.main()
