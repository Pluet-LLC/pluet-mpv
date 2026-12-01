#!/usr/bin/env bash
# The compressed (AVPlayer) sink opened shortly before the end of the stream
# (patch 0355): avp_serve_requests() and avp_schedule_start() compiled VERBATIM.
# A request at the end of what there is ends once the stream did and the player
# does not play yet, and no other time; a start with nothing left is left to the
# player. macOS only. Pass an already-patched mpv tree for offline use.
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
python3 "$E" symbol "$ao" "$workdir/short_end.inc" --fn avp_serve_requests --return void
python3 "$E" symbol "$ao" "$workdir/short_end.inc" --append --fn avp_schedule_start --return bool
python3 "$E" symbol "$ao" "$workdir/short_end.inc" --append --fn avp_check_end --return void
xcrun --sdk macosx clang -x objective-c -std=gnu11 -fno-objc-arc -Wall -Wno-unused-parameter -Wno-sign-compare \
    -I"$workdir" "$root/scripts/test_ao_avfoundation_short_end.m" \
    -framework AVFoundation -framework CoreMedia -framework Foundation -o "$workdir/test"
"$workdir/test"
