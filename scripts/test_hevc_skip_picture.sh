#!/usr/bin/env bash
# The HEVC picture that repeats a reference picture, which a VideoToolbox
# session is given in the place of one it refused (FFmpeg patch 0311):
# hevc_skip_picture.h compiled from the patched tree, and 20,000 random
# pictures of it read back by a parser and an arithmetic decoder of the test's
# own. Pass an already patched FFmpeg tree for offline use.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg apple "$source_dir")
fi

cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I"$source_dir/libavcodec" -o "$workdir/test" "$root/scripts/test_hevc_skip_picture.c"
"$workdir/test"
