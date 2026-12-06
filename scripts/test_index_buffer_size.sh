#!/usr/bin/env bash
# FFmpeg 0322: the AVIO buffer sizing at the end of a MOV/MP4 open over a
# network (ff_configure_buffers_for_index) gives the same buffer size and
# short seek threshold as n8.0.1 on generated indexes of every shape, with
# allocation failures, under ASan and UBSan. The walk is cut from the patched
# seek.c and av_rescale_rnd() from the same tree, so the harness compiles what
# ships.
#
#   test_index_buffer_size.sh [patched FFmpeg tree] [index.txt]
#
# With an index dump (see test_index_buffer_size.c) it also times the walk
# against n8.0.1's on that file, built with -O2. Without a tree it fetches and
# patches the pinned source.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
index="${2:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg apple "$source_dir")
fi

python3 "$root/scripts/extract.py" range "$source_dir/libavformat/seek.c" "$workdir/index_walk.inc" \
    --first '/* ---- How far apart in the file the streams of an index lie' \
    --last 'void ff_configure_buffers_for_index(AVFormatContext *s, int64_t time_tolerance)'
python3 "$root/scripts/extract.py" range "$source_dir/libavutil/mathematics.c" "$workdir/rescale.inc" \
    --first 'int64_t av_rescale_rnd(int64_t a, int64_t b, int64_t c, enum AVRounding rnd)' \
    --last 'int64_t av_rescale(int64_t a, int64_t b, int64_t c)'

cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -Wno-sign-compare \
    -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined \
    -I"$workdir" -o "$workdir/test" "$root/scripts/test_index_buffer_size.c"
"$workdir/test"

if [[ -n "$index" ]]; then
    cc -O2 -std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -Wno-sign-compare \
        -I"$workdir" -o "$workdir/bench" "$root/scripts/test_index_buffer_size.c"
    "$workdir/bench" "$index"
fi
