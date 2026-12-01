#!/usr/bin/env bash
# Build the patched FFmpeg's hls demuxer for the host (a minimal configure: no
# codecs, no asm, no programs) and open playlists some of whose requests fail
# (patch 0310): with seg_max_retry a segment is asked for again after a pause,
# less often if the server says it doesn't have it, and a read that's
# interrupted ends at once. Pass an already patched FFmpeg tree for offline use.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg apple "$source_dir")
fi
source_dir="$(cd "$source_dir" && pwd)"

build="$workdir/build"
mkdir -p "$build"
(cd "$build" && "$source_dir/configure" --disable-everything --disable-programs --disable-doc \
    --disable-autodetect --disable-asm --disable-avdevice --disable-avfilter \
    --disable-swscale --disable-swresample --disable-network \
    --enable-protocol=file --enable-demuxer=hls,aac >"$workdir/configure.log" 2>&1) \
    || { cat "$workdir/configure.log"; exit 1; }
make -C "$build" -j4 libavformat/libavformat.a libavcodec/libavcodec.a \
    libavutil/libavutil.a >"$workdir/make.log" 2>&1 || { tail -50 "$workdir/make.log"; exit 1; }

cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare \
    -I"$build" -I"$source_dir" -o "$workdir/test" "$root/scripts/test_hls_retry.c" \
    "$build/libavformat/libavformat.a" "$build/libavcodec/libavcodec.a" "$build/libavutil/libavutil.a" \
    -lm -lpthread
"$workdir/test"
