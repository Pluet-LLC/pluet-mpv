#!/usr/bin/env bash
# Holes in the sound and timestamp jumps (patch 0341): the functions of
# player/audio.c compiled VERBATIM from the patched tree, fed frame by frame,
# and that the video decoder's fallback at the end of the stream sends the new
# decoder the end too (patch 0338, receive_frame() of vd_lavc.c). Pass an
# already-patched mpv tree for offline use; otherwise fetch and patch the
# pinned source.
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
python3 "$E" region "$source_dir/player/audio.c" "$workdir/audio_gap.inc" --start 'audio gaps'
python3 "$E" symbol "$source_dir/video/decode/vd_lavc.c" "$workdir/receive_frame.inc" --fn receive_frame --return int
cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers \
    -I"$workdir" -o "$workdir/test" "$root/scripts/test_audio_gap.c" -lm
"$workdir/test"
