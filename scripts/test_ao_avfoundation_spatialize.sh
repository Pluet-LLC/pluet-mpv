#!/usr/bin/env bash
# Structural and compile test for
# patches/mpv/pool/0421-avfoundation-the-layouts-the-system-may-spatialize.patch.
#
# Spatialization itself needs AirPods or an iPhone's speakers and cannot run
# in CI. These checks defend the contract: unless the option is set nothing is
# asked of the system (no property is written at all), the option maps each choice to the right
# AVAudioSpatializationFormats, both the PCM renderer and the passthrough
# AVPlayer item take it, and (on a Mac with Xcode) the mapping compiles
# against the iOS, tvOS and macOS SDKs.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
patch_file="$root/patches/mpv/pool/0421-avfoundation-the-layouts-the-system-may-spatialize.patch"

workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

python3 "$root/scripts/extract.py" hunks "$patch_file" "$workdir/hunks.json"
python3 - "$workdir/hunks.json" <<'PY'
import json
import re
import sys

hunks = json.load(open(sys.argv[1], encoding="utf-8"))
added = "\n".join(line for hunk in hunks for line in hunk["added"])
failures = []

# 1. The option and its choices, the system's own default first: zeroed,
# nothing is written, so nothing changes unless a host asks.
enum = re.search(r"enum \{\s*AVF_SPATIALIZE_DEFAULT,\s*AVF_SPATIALIZE_MULTICHANNEL,\s*AVF_SPATIALIZE_ALL,\s*AVF_SPATIALIZE_NONE,\s*\};", added)
if not enum:
    failures.append("AVF_SPATIALIZE_* enum missing or DEFAULT is not the zero value")
for expected in (
    "int opt_spatialize;",
    '{"spatialize", OPT_CHOICE(opt_spatialize,',
    '{"default", AVF_SPATIALIZE_DEFAULT},',
    '{"multichannel", AVF_SPATIALIZE_MULTICHANNEL},',
    '{"all", AVF_SPATIALIZE_ALL},',
    '{"none", AVF_SPATIALIZE_NONE})},',
):
    if expected not in added:
        failures.append(f"missing option line: {expected}")
if ".opt_spatialize" in added:
    failures.append("the default must stay the zero value (nothing set), not be set in priv_defaults")

# 2. Each choice maps to its format.
mapping = {
    "AVF_SPATIALIZE_ALL": "AVAudioSpatializationFormatMonoStereoAndMultichannel",
    "AVF_SPATIALIZE_NONE": "AVAudioSpatializationFormatNone",
}
for case, fmt in mapping.items():
    if not re.search(rf"case {case}:\s*return {fmt};", added):
        failures.append(f"{case} does not return {fmt}")
if not re.search(r"default:\s*return AVAudioSpatializationFormatMultichannel;", added):
    failures.append("the default is not AVAudioSpatializationFormatMultichannel")

# 3. Both sinks take it: the PCM renderer and the passthrough item.
if "p->renderer.allowedAudioSpatializationFormats =" not in added:
    failures.append("the PCM renderer is not given the formats")
if "p->item.allowedAudioSpatializationFormats = avf_spatialization_formats(p->opt_spatialize);" not in added:
    failures.append("the passthrough AVPlayer item is not given the formats")

# Neither is written unless the option was set: each write stands under it.
if len(re.findall(r"if \(p->opt_spatialize != AVF_SPATIALIZE_DEFAULT\)", added)) != 2:
    failures.append("a property is written without the option set")
if len(re.findall(r"allowedAudioSpatializationFormats\s*=", added)) != 2:
    failures.append("the formats are written somewhere else too")

# 4. Behind the SDK feature guard and availability check every use.
if added.count("#if HAVE_MACOS_12_FEATURES") < 3:
    failures.append("a use of the formats is outside HAVE_MACOS_12_FEATURES")
if added.count("@available(macOS 12.0, iOS 15.0, tvOS 15.0, *)") < 2:
    failures.append("a use of the formats is outside its availability check")

for failure in failures:
    print(f"FAIL: {failure}", file=sys.stderr)
sys.exit(1 if failures else 0)
PY

# 5. The mapping compiles against each Apple SDK there is (a Mac with Xcode).
if command -v xcrun >/dev/null 2>&1; then
    {
        echo '#import <AVFoundation/AVFoundation.h>'
        echo '#define HAVE_MACOS_12_FEATURES 1'
        python3 - "$patch_file" <<'PY'
import re, sys
text = open(sys.argv[1], encoding="utf-8").read()
added = [l[1:] for l in text.splitlines() if l.startswith("+") and not l.startswith("+++")]
body = "\n".join(added)
enum = re.search(r"enum \{\s*AVF_SPATIALIZE_DEFAULT,.*?\};", body, re.S).group(0)
helper = re.search(r"API_AVAILABLE\(macos\(12\.0\), ios\(15\.0\), tvos\(15\.0\)\)\nstatic AVAudioSpatializationFormats.*?\n\}", body, re.S).group(0)
print(enum)
print(helper)
print("""
void probe(AVSampleBufferAudioRenderer *renderer, AVPlayerItem *item, int choice) {
    if (@available(macOS 12.0, iOS 15.0, tvOS 15.0, *)) {
        renderer.allowedAudioSpatializationFormats = avf_spatialization_formats(choice);
        item.allowedAudioSpatializationFormats = avf_spatialization_formats(choice);
    }
}""")
PY
    } > "$workdir/probe.m"
    for sdk in appletvos iphoneos macosx; do
        if xcrun --sdk "$sdk" --show-sdk-path >/dev/null 2>&1; then
            case "$sdk" in
                appletvos) target=arm64-apple-tvos15.0 ;;
                iphoneos) target=arm64-apple-ios15.0 ;;
                macosx) target=arm64-apple-macos11.0 ;;
            esac
            xcrun --sdk "$sdk" clang -fobjc-arc -fsyntax-only -Werror=unguarded-availability \
                -target "$target" "$workdir/probe.m"
            echo "compiles for $sdk"
        fi
    done
fi

echo "all spatialize option invariants hold"
