#!/usr/bin/env python3
"""Check every Package.swift binary target against the asset it names.

SwiftPM refuses a binary target whose zip does not hash to the checksum in
Package.swift, and it only finds out on a clean cache. This script asks the
same question before a pin is pushed: for each `.binaryTarget(url:,
checksum:)` it compares the checksum with the SHA-256 of the published asset.

By default the SHA-256 comes from the GitHub release's asset record (its
`digest`), one API request per release; an asset without a digest is
downloaded and hashed. `--download` downloads and hashes every asset, which
is what SwiftPM itself does. No credentials are needed; GITHUB_TOKEN, when
set, is sent to the API only (for its rate limit), never to downloads.

    python3 scripts/check_package_checksums.py [--download] [Package.swift]

Exit status 0 when every target matches, 1 otherwise.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import sys
import urllib.error
import urllib.request
from pathlib import Path

TARGET = re.compile(
    r"\.binaryTarget\(\s*name:\s*\"(?P<name>[^\"]+)\"\s*,\s*"
    r"url:\s*\"(?P<url>[^\"]+)\"\s*,\s*checksum:\s*\"(?P<checksum>[0-9a-f]{64})\"",
)
RELEASE_URL = re.compile(
    r"^https://github\.com/(?P<repo>[^/]+/[^/]+)/releases/download/(?P<tag>[^/]+)/(?P<asset>[^/]+)$"
)


def targets(text: str) -> list[tuple[str, str, str]]:
    return [(m["name"], m["url"], m["checksum"]) for m in TARGET.finditer(text)]


def fetch(url: str, api: bool = False) -> bytes:
    request = urllib.request.Request(url, headers={"User-Agent": "package-checksum-check"})
    if api:
        request.add_header("Accept", "application/vnd.github+json")
        token = os.environ.get("GITHUB_TOKEN")
        if token:
            request.add_header("Authorization", f"Bearer {token}")
    with urllib.request.urlopen(request, timeout=300) as response:
        return response.read()


def download_sha256(url: str) -> str:
    return hashlib.sha256(fetch(url)).hexdigest()


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("package", nargs="?", default="Package.swift")
    parser.add_argument("--download", action="store_true", help="hash every asset's bytes")
    args = parser.parse_args(argv)

    found = targets(Path(args.package).read_text(encoding="utf-8"))
    if not found:
        print(f"FAIL: no url/checksum binary targets in {args.package}")
        return 1

    releases: dict[tuple[str, str], dict[str, str | None]] = {}
    failures = 0
    for name, url, checksum in found:
        actual = None
        match = RELEASE_URL.match(url)
        if match and not args.download:
            key = (match["repo"], match["tag"])
            if key not in releases:
                api = f"https://api.github.com/repos/{key[0]}/releases/tags/{key[1]}"
                try:
                    release = json.loads(fetch(api, api=True))
                    releases[key] = {a["name"]: a.get("digest") for a in release.get("assets", [])}
                except urllib.error.URLError as error:
                    print(f"note: {api}: {error}; hashing downloads instead")
                    releases[key] = {}
            digest = releases[key].get(match["asset"])
            if digest and digest.startswith("sha256:"):
                actual = digest.removeprefix("sha256:")
        try:
            if actual is None:
                actual = download_sha256(url)
        except urllib.error.URLError as error:
            print(f"FAIL {name}: {url}: {error}")
            failures += 1
            continue
        if actual == checksum:
            print(f"ok   {name}")
        else:
            print(f"FAIL {name}: Package.swift {checksum} != asset {actual}\n     {url}")
            failures += 1

    if failures:
        print(f"{failures} of {len(found)} binary targets do not match their published assets")
        return 1
    print(f"all {len(found)} binary targets match their published assets")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
