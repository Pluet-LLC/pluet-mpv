#!/usr/bin/env bash
# The H.264 picture that repeats a reference picture (FFmpeg patch 0315):
# h264_skip_picture.h read back with a slice parser and an arithmetic decoder
# written from the specification, for random parameter sets. Pass an already
# patched FFmpeg tree for offline use.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg apple "$source_dir")
fi
cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -fsanitize=address,undefined \
    -I"$source_dir/libavcodec" -o "$workdir/test" "$root/scripts/test_h264_skip_picture.c"
"$workdir/test"
