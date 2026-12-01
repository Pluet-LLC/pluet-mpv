#!/usr/bin/env bash
# Compile what vo_avfoundation tags an uploaded frame with (patches 0327 to
# 0329: SD and P3 primaries, static HDR10 metadata, the level of a subtitle in
# an HDR frame) VERBATIM from the final Apple series and run it against the
# real CoreVideo, so this needs macOS. Pass an already-patched mpv tree for
# offline use; otherwise fetch and patch the pinned source.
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
python3 "$root/scripts/extract.py" symbol "$vo" "$workdir/a.inc" --fn get_cv_color_primaries
python3 "$root/scripts/extract.py" region "$vo" "$workdir/b.inc" --start "avf hdr10 static" \
    --require "avf_hdr10_mastering"
python3 "$root/scripts/extract.py" region "$vo" "$workdir/c.inc" --start "avf hdr subtitle level" \
    --require "avf_osd_channel"
cat "$workdir"/{a,b,c}.inc > "$workdir/avf_color_tags.inc"

cc -O2 -std=c11 -Wall -Wextra -Werror -mmacosx-version-min=11.0 -I"$workdir" \
    -framework CoreFoundation -framework CoreVideo -framework CoreGraphics \
    -o "$workdir/test" "$root/scripts/test_avf_color_tags.c"
"$workdir/test"
