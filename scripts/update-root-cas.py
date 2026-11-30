#!/usr/bin/env python3
"""Make scripts/root-cas.json: the dates of the root certificates firmware may have built in.

Usage:
  scripts/update-root-cas.py [--out FILE]

sign-firmware.py finds the certificate bundle in a firmware image, which holds each root's
subject name and public key but no dates, and looks the roots up in this file. For each root,
keyed by the SHA-256 of its subject name and public key (DER) as the CCADB's "Subject + SPKI
SHA256" column is:

  name       the root's common name
  owner      the CA operator
  notAfter   when the certificate expires
  mozilla    "included" or "removed" (from Mozilla's root store)
  removedIn  the NSS release that removed it, for removed roots
  tlsEnd     when Mozilla stops (or stopped) trusting it for websites, when known
  tlsEndBasis  where tlsEnd comes from

Sources, all public (https://www.ccadb.org/resources): Mozilla's included and removed root
reports from the CCADB, the CCADB's report of TLS roots across all root programs, and the
removal schedule on https://wiki.mozilla.org/CA/Root_CA_Lifecycles. Run it now and then, and
before a release of EspManager; the file says when it was made.
"""

import argparse
import csv
import datetime
import importlib.util
import io
import json
import os
import re
import sys
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
INCLUDED = "https://ccadb.my.salesforce-sites.com/mozilla/IncludedRootCertificateReportPEMCSV"
REMOVED = "https://ccadb.my.salesforce-sites.com/mozilla/RemovedCACertificateReportPEMCSV"
ALL_TLS = "https://ccadb.my.salesforce-sites.com/ccadb/Report?Name=TLSServerAuthenticationCSV"
LIFECYCLES = "https://wiki.mozilla.org/index.php?title=CA/Root_CA_Lifecycles&action=raw"

# Mozilla's transition schedule for keys made before 15 April 2014: the year the key was made
# (up to and including) and the day the websites trust bit goes. Later keys: 15 years after.
SCHEDULE = [
    (2005, datetime.date(2025, 4, 15)),
    (2007, datetime.date(2026, 4, 15)),
    (2009, datetime.date(2027, 4, 15)),
    (2011, datetime.date(2028, 4, 15)),
    (2014, datetime.date(2029, 4, 15)),
]
CUTOVER = datetime.date(2014, 4, 15)


def load_signer():
    spec = importlib.util.spec_from_file_location("sign_firmware", os.path.join(HERE, "sign-firmware.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def fetch(url):
    request = urllib.request.Request(url, headers={"User-Agent": "EspManager update-root-cas.py"})
    with urllib.request.urlopen(request, timeout=120) as answer:
        return answer.read().decode("utf-8")


def rows(text):
    return list(csv.DictReader(io.StringIO(text, newline="")))


def ccadb_date(text):
    """YYYY.MM.DD or M/D/YYYY to ISO, or None."""
    text = (text or "").strip()
    if not text:
        return None
    if "." in text:
        year, month, day = text.split(".")
    else:
        month, day, year = text.split("/")
    return datetime.date(int(year), int(month), int(day)).isoformat()


def scheduled_end(not_before):
    """Mozilla's schedule, with the certificate's start standing in for the key's creation."""
    if not_before < CUTOVER:
        for last_year, day in SCHEDULE:
            if not_before.year <= last_year:
                return day
    try:
        return not_before.replace(year=not_before.year + 15)
    except ValueError:  # 29 February
        return not_before.replace(year=not_before.year + 15, day=28)


def listed_removals(wiki):
    """Certificate SHA-256 → removal day, from the wiki's per-year removal lists."""
    out = {}
    day = None
    for line in wiki.splitlines():
        found = re.search(r"on (January|February|March|April|May|June|July|August|September|October|"
                          r"November|December) (\d{1,2}), (\d{4})", line)
        if line.startswith("=="):
            day = None
        if found:
            day = datetime.datetime.strptime(" ".join(found.groups()), "%B %d %Y").date()
        for sha in re.findall(r"\b[0-9A-F]{64}\b", line):
            if day:
                out[sha] = day
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", default=os.path.join(HERE, "root-cas.json"))
    args = parser.parse_args()
    signer = load_signer()

    def parsed(pem):
        ders = signer.pem_certificates(pem.replace("'", ""))
        return signer.certificate(ders[0]) if ders else None

    removals = listed_removals(fetch(LIFECYCLES))
    roots = {}

    for row in rows(fetch(INCLUDED)):
        if "Websites" not in row["Trust Bits"]:
            continue
        cert = parsed(row["PEM Info"])
        if cert is None:
            continue
        key = signer.root_id(cert["subject"], cert["spki"])
        entry = {
            "name": cert["name"],
            "owner": row["Owner"].strip(),
            "notAfter": cert["not_after"].isoformat(),
            "mozilla": "included",
        }
        distrust = ccadb_date(row["Distrust for TLS After Date"])
        if distrust:
            entry["tlsEnd"], entry["tlsEndBasis"] = distrust, "Mozilla's distrust date"
        elif cert["sha256"] in removals:
            entry["tlsEnd"] = removals[cert["sha256"]].isoformat()
            entry["tlsEndBasis"] = "Mozilla's root lifecycle removal list"
        else:
            entry["tlsEnd"] = scheduled_end(cert["not_before"]).isoformat()
            entry["tlsEndBasis"] = "Mozilla's root lifecycle schedule, from the certificate's start"
        roots[key] = entry

    for row in rows(fetch(REMOVED)):
        cert = parsed(row["PEM Info"])
        if cert is None:
            continue
        key = signer.root_id(cert["subject"], cert["spki"])
        if key in roots:
            continue
        roots[key] = {
            "name": cert["name"],
            "owner": row["Owner"].strip(),
            "notAfter": cert["not_after"].isoformat(),
            "mozilla": "removed",
            "removedIn": ("NSS " + row["NSS Release When Removed"].strip()).strip(),
        }

    # Roots trusted by other root programs but never (or not since 2014) by Mozilla.
    for row in rows(fetch(ALL_TLS)):
        cert = parsed(row["X.509 Certificate (PEM)"])
        if cert is None or cert["subject"] != cert["issuer"]:
            continue
        key = signer.root_id(cert["subject"], cert["spki"])
        if key in roots:
            continue
        roots[key] = {
            "name": cert["name"],
            "owner": row["CA Owner"].strip(),
            "notAfter": cert["not_after"].isoformat(),
            "mozilla": "other",
        }

    data = {
        "generated": datetime.date.today().isoformat(),
        "sources": [INCLUDED, REMOVED, ALL_TLS, LIFECYCLES],
        "roots": dict(sorted(roots.items())),
    }
    with open(args.out, "w", encoding="utf-8") as file:
        json.dump(data, file, indent=1, ensure_ascii=False, sort_keys=False)
        file.write("\n")
    counts = {}
    for entry in roots.values():
        counts[entry["mozilla"]] = counts.get(entry["mozilla"], 0) + 1
    print(f"{args.out}: {len(roots)} roots {counts}", file=sys.stderr)


if __name__ == "__main__":
    main()
