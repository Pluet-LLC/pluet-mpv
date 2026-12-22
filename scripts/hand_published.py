#!/usr/bin/env python3
"""The Apple libraries keys.py doesn't publish: are they the pinned ones?

keys.py keys and publishes what every push builds (libass, FFmpeg, libmpv).
OpenSSL, libplacebo, FreeType, libdvdread, libdvdnav, libzvbi and dav1d are
uploaded by hand, once per version, and Package.swift links what was
uploaded; the rest are the archives of other people's releases. A version (or
a patch) moved in versions.json alone would pass every other check while the
apps went on linking the old library: a security update that never ships.

hand-published.json holds, for each library uploaded by hand, the inputs it
was built from (its resolved pin and its patches, as keys.py reads them).

  hand_published.py check             Package.swift links what versions.json pins
  hand_published.py record <library>  after its upload, with Package.swift
                                      naming the new assets
"""

import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import keys  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
RECORD = "hand-published.json"
LIBRARIES = {
    "openssl": ("Libcrypto", "Libssl"),
    "libplacebo": ("Libplacebo",),
    "libfreetype": ("Libfreetype",),
    "libdvdread": ("Libdvdread",),
    "libdvdnav": ("Libdvdnav",),
    "libzvbi": ("Libzvbi",),
    "libdav1d": ("Libdav1d",),
}
# Frameworks taken from the release their thin archive is pinned at.
RELEASES = {
    "libunibreak": "Libunibreak", "libfribidi": "Libfribidi", "libharfbuzz": "Libharfbuzz",
    "libbluray": "Libbluray", "libuavs3d": "Libuavs3d", "libdovi": "Libdovi", "vulkan": "MoltenVK",
    "libshaderc": "Libshaderc_combined", "lcms2": "lcms2", "libuchardet": "Libuchardet", "libluajit": "Libluajit",
}


def linked(root):
    text = (root / "Package.swift").read_text()
    found = re.findall(r'name: "([^"]+)",\s*url: "([^"]+)",\s*checksum: "([0-9a-f]{64})"', text)
    return {name: {"url": url, "checksum": checksum} for name, url, checksum in found}


def inputs(root, library):
    pins = keys.resolved_pins(keys.load_versions(root), library, "apple")
    lines = keys._pin_lines(pins)
    lines += [f"patch={name}:{digest}" for name, digest in keys.patch_entries(root, library, "apple")]
    return lines


def problems(root):
    record = json.loads((root / RECORD).read_text())
    frameworks = linked(root)
    out = []
    for library, names in LIBRARIES.items():
        entry = record.get(library)
        if entry is None:
            out.append(f"{library}: not in {RECORD}")
            continue
        if entry["inputs"] != inputs(root, library):
            out.append(f"{library}: versions.json or its patches changed since the library Package.swift links was "
                       "built; build it, upload it, name it in Package.swift, then hand_published.py record " + library)
        for name in names:
            if entry["frameworks"].get(name) != frameworks.get(name):
                out.append(f"{library}: Package.swift links another {name} than {RECORD} has")
    versions = keys.load_versions(root)
    for library, name in RELEASES.items():
        pin = dict(line.split("=", 1) for line in keys._pin_lines(keys.resolved_pins(versions, library, "apple")))
        if name not in frameworks:
            out.append(f"{library}: Package.swift links no {name}")
        elif frameworks[name]["url"].rsplit("/", 1)[0] != pin["url"].rsplit("/", 1)[0]:
            out.append(f"{library}: Package.swift links {frameworks[name]['url']}, versions.json pins {pin['url']}")
    return out


def main(argv):
    if argv == ["check"]:
        found = problems(ROOT)
        for line in found:
            print(line, file=sys.stderr)
        if not found:
            print("every library Package.swift links and no push builds is the one versions.json pins")
        return bool(found)
    if len(argv) == 2 and argv[0] == "record" and argv[1] in LIBRARIES:
        path = ROOT / RECORD
        record = json.loads(path.read_text()) if path.exists() else {}
        frameworks = linked(ROOT)
        record[argv[1]] = {"inputs": inputs(ROOT, argv[1]),
                           "frameworks": {name: frameworks[name] for name in LIBRARIES[argv[1]]}}
        path.write_text(json.dumps(record, indent=2, sort_keys=True) + "\n")
        return 0
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
