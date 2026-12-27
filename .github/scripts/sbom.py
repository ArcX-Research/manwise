#!/usr/bin/env python3
"""Write the software bill of materials for a release as SPDX 2.3 JSON.

Usage: sbom.py --repository OWNER/NAME --commit SHA --tag TAG [--created TIME]

Run from the repository root; the document goes to standard output. Manwise
has one dependency that ends up inside the program: the copy of cJSON in
vendor/cjson, which is compiled in. Every vendored file is checked against
vendor/CHECKSUMS.sha256 first, and nothing is written when one differs. At run
time the program also uses the C library of the system it runs on, which is
not part of a release and is not listed.
"""
import argparse
import datetime
import hashlib
import json
import re
import sys
import urllib.parse
from pathlib import Path

CJSON_SOURCE = "git+https://github.com/DaveGamble/cJSON@v%s"
CJSON_PURL = "pkg:github/davegamble/cjson@v%s"
MIT = "Permission is hereby granted, free of charge, to any person obtaining a copy"


def fail(message):
    sys.exit("sbom: " + message)


def macro(path, name):
    found = re.search(r"^#define\s+%s\s+\"?([0-9A-Za-z.+-]+)\"?\s*$" % re.escape(name), path.read_text(), re.MULTILINE)
    if not found:
        fail("%s does not define %s" % (path, name))
    return found.group(1)


def copyright_line(path):
    for line in path.read_text().splitlines():
        if line.startswith("Copyright "):
            return line.strip()
    fail("%s has no copyright line" % path)


def vendored():
    """The vendored files with their digests, after checking each against the recorded one."""
    files = []
    for line in Path("vendor/CHECKSUMS.sha256").read_text().splitlines():
        expected, _, name = line.partition("  ")
        if not re.fullmatch(r"[0-9a-f]{64}", expected) or not name.startswith("vendor/cjson/"):
            fail("unexpected line in vendor/CHECKSUMS.sha256: %r" % line)
        data = Path(name).read_bytes()
        if hashlib.sha256(data).hexdigest() != expected:
            fail("%s does not match vendor/CHECKSUMS.sha256" % name)
        files.append({"name": name, "sha1": hashlib.sha1(data).hexdigest(), "sha256": expected})
    listed = {file["name"] for file in files}
    present = {str(path) for path in Path("vendor").rglob("*") if path.is_file()} - {"vendor/CHECKSUMS.sha256"}
    if listed != present:
        fail("vendor/CHECKSUMS.sha256 lists %s but vendor/ holds %s" % (sorted(listed), sorted(present)))
    return sorted(files, key=lambda file: file["name"])


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--repository", required=True, help="OWNER/NAME on GitHub")
    parser.add_argument("--commit", required=True, help="the commit the release was built from")
    parser.add_argument("--tag", required=True, help="the release tag")
    parser.add_argument("--created", help="creation time, as 2026-01-31T12:00:00Z; the current time when omitted")
    arguments = parser.parse_args()
    created = arguments.created or datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", arguments.repository):
        fail("--repository must be OWNER/NAME")
    if not re.fullmatch(r"[0-9a-f]{40}", arguments.commit):
        fail("--commit must be a full commit hash")
    if not re.fullmatch(r"[A-Za-z0-9._+][A-Za-z0-9._+-]{0,127}", arguments.tag):
        fail("--tag must be 1 to 128 letters, digits, '.', '_', '+' or '-', and not start with '-'")
    if not re.fullmatch(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ", created):
        fail("--created must look like 2026-01-31T12:00:00Z")

    version = macro(Path("src/include/manwise.h"), "MW_VERSION")
    cjson = ".".join(macro(Path("vendor/cjson/cJSON.h"), "CJSON_VERSION_" + part) for part in ("MAJOR", "MINOR", "PATCH"))
    if not Path("LICENSE").read_text().startswith("MIT License"):
        fail("LICENSE is no longer the MIT license; update this script")
    files = vendored()
    for file in files:
        if MIT not in Path(file["name"]).read_text():
            fail("%s no longer carries the MIT license text; update this script" % file["name"])
    home = "https://github.com/" + arguments.repository
    document = {
        "spdxVersion": "SPDX-2.3",
        "dataLicense": "CC0-1.0",
        "SPDXID": "SPDXRef-DOCUMENT",
        "name": "manwise-" + arguments.tag,
        "documentNamespace": "%s/sbom/%s/%s" % (home, urllib.parse.quote(arguments.tag, safe=""), arguments.commit),
        "creationInfo": {"created": created, "creators": ["Tool: manwise-sbom"]},
        "packages": [
            {
                "SPDXID": "SPDXRef-Package-manwise",
                "name": "manwise",
                "versionInfo": version,
                "downloadLocation": "git+%s@%s" % (home, arguments.commit),
                "filesAnalyzed": False,
                "licenseConcluded": "MIT",
                "licenseDeclared": "MIT",
                "copyrightText": copyright_line(Path("LICENSE")),
                "primaryPackagePurpose": "APPLICATION",
                "comment": "Release %s. cJSON is compiled into the program; nothing else is bundled." % arguments.tag,
            },
            {
                "SPDXID": "SPDXRef-Package-cJSON",
                "name": "cJSON",
                "versionInfo": cjson,
                "downloadLocation": CJSON_SOURCE % cjson,
                "filesAnalyzed": True,
                "packageVerificationCode": {"packageVerificationCodeValue": hashlib.sha1(
                    "".join(sorted(file["sha1"] for file in files)).encode()).hexdigest()},
                "licenseConcluded": "MIT",
                "licenseDeclared": "MIT",
                "licenseInfoFromFiles": ["MIT"],
                "copyrightText": copyright_line(Path("vendor/cjson/LICENSE")),
                "primaryPackagePurpose": "SOURCE",
                "externalRefs": [{"referenceCategory": "PACKAGE-MANAGER", "referenceType": "purl",
                                  "referenceLocator": CJSON_PURL % cjson}],
                "hasFiles": ["SPDXRef-File-%d" % index for index in range(len(files))],
            },
        ],
        "files": [
            {
                "SPDXID": "SPDXRef-File-%d" % index,
                "fileName": "./" + file["name"],
                "checksums": [{"algorithm": "SHA1", "checksumValue": file["sha1"]},
                              {"algorithm": "SHA256", "checksumValue": file["sha256"]}],
                "licenseConcluded": "MIT",
                "licenseInfoInFiles": ["MIT"],
                "copyrightText": copyright_line(Path("vendor/cjson/LICENSE")),
            } for index, file in enumerate(files)
        ],
        "relationships": [
            {"spdxElementId": "SPDXRef-DOCUMENT", "relationshipType": "DESCRIBES", "relatedSpdxElement": "SPDXRef-Package-manwise"},
            {"spdxElementId": "SPDXRef-Package-manwise", "relationshipType": "CONTAINS", "relatedSpdxElement": "SPDXRef-Package-cJSON"},
            {"spdxElementId": "SPDXRef-Package-manwise", "relationshipType": "STATIC_LINK", "relatedSpdxElement": "SPDXRef-Package-cJSON"},
        ],
    }
    json.dump(document, sys.stdout, indent=2)
    sys.stdout.write("\n")


if __name__ == "__main__":
    main()
