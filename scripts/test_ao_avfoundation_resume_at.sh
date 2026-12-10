#!/usr/bin/env bash
# A resume of the compressed (AVPlayer) sink set for a time
# (patches/mpv/pool/0365-avfoundation-a-passthrough-resume-set-for-a-time.patch):
# avp_resume(), avp_check_resume() and avp_clock_position_ns() compiled
# VERBATIM. Without --ao-avfoundation-compressed-resume-ahead, and for an item
# that is not playing yet, the rate is set as it always was; with it, for a
# host time that far ahead at the item's own time, mpv's clock counts down to
# it, and the rate is set plainly if the playhead has not moved soon after.
# macOS only. Pass an already-patched mpv tree for offline use.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi
E="$root/scripts/extract.py"
ao="$source_dir/audio/out/ao_avfoundation.m"
python3 "$E" symbol "$ao" "$workdir/resume_at.inc" --fn avp_resume --return void
python3 "$E" symbol "$ao" "$workdir/resume_at.inc" --append --fn avp_check_resume --return void
python3 "$E" symbol "$ao" "$workdir/resume_at.inc" --append --fn avp_clock_position_ns --return int64_t
xcrun --sdk macosx clang -x objective-c -std=gnu11 -fno-objc-arc -Wall -Wno-unused-parameter -Wno-sign-compare \
    -I"$workdir" "$root/scripts/test_ao_avfoundation_resume_at.m" \
    -framework AVFoundation -framework CoreMedia -framework Foundation -o "$workdir/test"
"$workdir/test"
