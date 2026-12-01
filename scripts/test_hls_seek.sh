#!/usr/bin/env bash
# Build the patched FFmpeg's hls and mov demuxers for the host (a minimal
# configure: no codecs, no asm, no programs) and seek in playlists the test
# writes itself (patch 0305): whose durations are a rounding error too long,
# and whose audio is in a playlist of its own and starts before the video.
# Every seek has to land on the last keyframe at or before its target.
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
source_dir="$(cd "$source_dir" && pwd)"

build="$workdir/build"
mkdir -p "$build" "$workdir/media"
(cd "$build" && "$source_dir/configure" --disable-everything --disable-programs --disable-doc \
    --disable-autodetect --disable-asm --disable-avdevice --disable-avfilter \
    --disable-swscale --disable-swresample --disable-network \
    --enable-protocol=file --enable-demuxer=hls,mov --enable-muxer=mp4 >"$workdir/configure.log" 2>&1) \
    || { cat "$workdir/configure.log"; exit 1; }
make -C "$build" -j4 libavformat/libavformat.a libavcodec/libavcodec.a \
    libavutil/libavutil.a >"$workdir/make.log" 2>&1 || { tail -50 "$workdir/make.log"; exit 1; }

cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare \
    -I"$build" -I"$source_dir" -o "$workdir/test" "$root/scripts/test_hls_seek.c" \
    "$build/libavformat/libavformat.a" "$build/libavcodec/libavcodec.a" "$build/libavutil/libavutil.a" \
    -lm -lpthread
"$workdir/test" "$workdir/media"
