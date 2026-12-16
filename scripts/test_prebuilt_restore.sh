#!/usr/bin/env bash
# The Apple build driver's restore of published per-platform zips (`make build
# use-prebuilt`, Sources/BuildScripts/XCFrameworkBuild/base.swift): a zip is
# used only when its SHA-256 is the one artifacts.json recorded as it was
# published; a changed zip, or a record with no SHA-256 (from before restores
# were checked), is refused, and the library is compiled instead. Compiled
# VERBATIM from base.swift (BinaryManifest, BuildInputError, BuildInputs and
# the driver's Utility), run against a throwaway manifest and files.
# Downloads and builds nothing.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
E="$root/scripts/extract.py"
base="$root/Sources/BuildScripts/XCFrameworkBuild/base.swift"

cat > "$work/main.swift" <<'SWIFT'
import CryptoKit
import Foundation
enum BaseBuild { static let defaultPath = "/usr/bin:/bin" }
// Stand-ins for the driver's types BinaryManifest and BuildInputs read.
enum PlatformType: String { case macos, tvos, ios }
enum Library: String {
    case FFmpeg
    var canonicalName: String { rawValue }
    var url: String { "" }
    var version: String { "" }
    var commit: String? { nil }
    var sha256: String? { nil }
}
SWIFT
python3 "$E" range "$base" "$work/url.swift" \
    --first 'extension URL {' --last '    static func + (left: URL, right: String) -> URL {'
cat "$work/url.swift" >> "$work/main.swift"
cat >> "$work/main.swift" <<'SWIFT'
    static func + (left: URL, right: [String]) -> URL {
        right.reduce(left) { $0.appendingPathComponent($1) }
    }
}
SWIFT
python3 "$E" range "$base" "$work/utility.swift" \
    --first 'enum Utility {' --last '    /// Every regular file in `directory`, recursively.'
cat "$work/utility.swift" >> "$work/main.swift"
echo '}' >> "$work/main.swift"
python3 "$E" range "$base" "$work/manifest.swift" \
    --first 'final class BinaryManifest {' --last 'class BaseBuild {'
cat "$work/manifest.swift" >> "$work/main.swift"
cat >> "$work/main.swift" <<'SWIFT'
func expectThrow(_ what: String, _ body: () throws -> Void) {
    do {
        try body()
        preconditionFailure("\(what): did not throw")
    } catch {
        precondition(error is BuildInputError, "\(what): threw \(error), not BuildInputError")
    }
}

let work = URL(fileURLWithPath: CommandLine.arguments[1])
let zip = work.appendingPathComponent("FFmpeg-all-0123456789ab-macos.zip")
try Data("the published zip".utf8).write(to: zip)
let digest = try BuildInputs.sha256(of: zip)
let manifestText = """
{"schema": 2, "platforms": {"apple": {"assetBase": "https://example.invalid/legacy", "libraries": {
  "FFmpeg": {"key": "0123456789ab",
    "prebuilt": {
      "macos": {"asset": "FFmpeg-all-0123456789ab-macos.zip", "checksum": "\(digest)",
                "assetBase": "https://example.invalid/binaries-0123456789ab"},
      "tvos": "FFmpeg-all-0123456789ab-tvos.zip",
      "ios": {"asset": "FFmpeg-all-0123456789ab-ios.zip", "assetBase": "https://example.invalid/binaries-0123456789ab"}},
    "frameworks": {"Libavcodec": {"asset": "Libavcodec-0123456789ab.xcframework.zip", "checksum": "\(digest)"}}}}}}}
"""
let manifestURL = work.appendingPathComponent("artifacts.json")
try Data(manifestText.utf8).write(to: manifestURL)
guard let manifest = BinaryManifest(contentsOf: manifestURL), let entry = manifest.entry(for: .FFmpeg) else {
    preconditionFailure("the manifest does not read")
}
let macos = entry.prebuilt[.macos]!, tvos = entry.prebuilt[.tvos]!, ios = entry.prebuilt[.ios]!
precondition(macos.sha256 == digest, "the recorded SHA-256 is read")
precondition(macos.url == "https://example.invalid/binaries-0123456789ab/FFmpeg-all-0123456789ab-macos.zip")
precondition(tvos.sha256 == nil && ios.sha256 == nil, "a record without one has none")
precondition(BinaryManifest.isSHA256(digest) && !BinaryManifest.isSHA256(nil) && !BinaryManifest.isSHA256("ab")
             && !BinaryManifest.isSHA256(digest.uppercased()) && !BinaryManifest.isSHA256(String(repeating: "g", count: 64)))

// The zip as published is taken.
try BinaryManifest.verify(zip, asset: macos)
// One byte changed (a release asset replaced): refused.
try Data("the published zip, changed".utf8).write(to: zip)
expectThrow("a changed zip") { try BinaryManifest.verify(zip, asset: macos) }
// A record with no SHA-256: refused, whatever the zip.
expectThrow("a bare-name record") { try BinaryManifest.verify(zip, asset: tvos) }
expectThrow("a record without a checksum") { try BinaryManifest.verify(zip, asset: ios) }
// A record whose checksum is not a SHA-256: refused.
expectThrow("a malformed checksum") {
    try BinaryManifest.verify(zip, asset: BinaryManifest.Asset(name: "x", url: "u", sha256: "zz"))
}
print("prebuilt restore: a zip is used only with the SHA-256 its manifest records")
SWIFT
xcrun swiftc -swift-version 5 "$work/main.swift" -o "$work/test"
"$work/test" "$work" > "$work/test.log" 2>&1 || { cat "$work/test.log"; exit 1; }
tail -n 1 "$work/test.log"
