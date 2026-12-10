#!/usr/bin/env bash
# The compressed (AVPlayer) sink's new item for a stalled stream (patch 0372):
# avp_append_es(), avp_mark(), avp_trim_window(), avp_rebuild_item() and
# avp_written_ns() compiled VERBATIM, on a stream of access units of many
# sizes. The window keeps the stream from the playhead on; the new item starts
# with the access unit the playhead had not begun, at offset 0 and time 0;
# every count is moved with it, so the clock mpv is told goes on less than an
# access unit later; a window that no longer has the stream says so and is
# left alone. macOS only. Pass an already-patched mpv tree for offline use.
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
python3 "$E" define "$ao" "$workdir/rebuild_defs.inc" --name AVP_BURST_NS --name SPDIF_FRAMES_PER_BURST
python3 "$E" symbol "$ao" "$workdir/rebuild.inc" --fn avp_append_es --return void
python3 "$E" symbol "$ao" "$workdir/rebuild.inc" --append --fn avp_mark --return int64_t
python3 "$E" symbol "$ao" "$workdir/rebuild.inc" --append --fn avp_written_ns --return int64_t
python3 "$E" symbol "$ao" "$workdir/rebuild.inc" --append --fn avp_trim_window --return void
python3 "$E" symbol "$ao" "$workdir/rebuild.inc" --append --fn avp_rebuild_item --return bool
xcrun --sdk macosx clang -x objective-c -std=gnu11 -fno-objc-arc -Wall -Wno-unused-parameter -Wno-sign-compare \
    -I"$workdir" "$root/scripts/test_ao_avfoundation_rebuild.m" \
    -framework AVFoundation -framework CoreMedia -framework Foundation -o "$workdir/test"
"$workdir/test"
