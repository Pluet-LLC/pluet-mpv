#!/usr/bin/env bash
# Compile how vo_avfoundation says where an uploaded frame's chroma is (patch
# 0350) VERBATIM from the final Apple series and run it against the real
# CoreVideo, so this needs macOS. Pass an already-patched mpv tree for offline
# use; otherwise fetch and patch the pinned source.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"

workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi

python3 "$root/scripts/extract.py" region "$source_dir/video/out/vo_avfoundation.m" \
    "$workdir/avf_chroma_place.inc" --start "avf chroma place" --require "avf_tag_chroma_place"

cc -O2 -std=c11 -Wall -Wextra -Werror -mmacosx-version-min=11.0 -I"$workdir" \
    -framework CoreFoundation -framework CoreVideo \
    -o "$workdir/test" "$root/scripts/test_avf_chroma_place.c"
"$workdir/test"
