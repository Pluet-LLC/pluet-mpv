#!/usr/bin/env bash
# An HEVC access unit that was lost (FFmpeg patch 0313): the order the reference
# pictures of the one in its place are written in (hevc_skip_picture.h), and
# when it is put there (replace_missing_refs(), hevc/refs.c, compiled VERBATIM).
# Pass an already patched FFmpeg tree for offline use.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg apple "$source_dir")
fi
python3 "$root/scripts/extract.py" symbol "$source_dir/libavcodec/hevc/refs.c" "$workdir/missing.inc" \
    --fn replace_missing_refs --return void
cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-sign-compare -Wno-unused-function -fsanitize=address,undefined \
    -I"$workdir" -I"$source_dir/libavcodec" -o "$workdir/test" "$root/scripts/test_hevc_missing_ref.c"
"$workdir/test"
