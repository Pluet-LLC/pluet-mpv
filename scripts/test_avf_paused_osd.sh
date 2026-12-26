#!/usr/bin/env bash
# Compile vo_avfoundation's hand-over of a paused redraw's subtitles (patch
# 0424, media mode; 0442, host mode) VERBATIM from the final Apple series, with the OSD layer replaced by a
# queue (see test_avf_paused_osd.m). Needs macOS. Pass an already-patched mpv
# tree for offline use; otherwise fetch and patch the pinned source.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"

workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi

vo="$source_dir/video/out/vo_avfoundation.m"
for fn in osd_layer_take_at_once clear_osd_layer flip_paused_osd flip_stopped_osd; do
    python3 "$root/scripts/extract.py" symbol "$vo" "$workdir/avf_paused_osd.inc" --append --fn "$fn"
done

clang -O2 -fno-objc-arc -Wall -Wextra -Werror -Wno-unused-function -I"$workdir" \
    -framework Foundation -framework CoreMedia -framework CoreVideo \
    -o "$workdir/test" "$root/scripts/test_avf_paused_osd.m"
"$workdir/test"
