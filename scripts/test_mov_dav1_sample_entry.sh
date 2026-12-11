#!/usr/bin/env bash
# FFmpeg 0046: MP4's 'dav1' sample entry (AV1 Dolby Vision, profile 10.0)
# read as AV1 by the mov demuxer and written by the mp4 muxer on request;
# 'av01' unchanged. Builds the patched tree's mov demuxer, mp4 muxer and AV1
# parser for the host (no decoders, no asm, no programs). See
# test_mov_dav1_sample_entry.c.
#
#   test_mov_dav1_sample_entry.sh [patched FFmpeg tree]
#
# Without a tree it fetches and patches the pinned source.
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
    --enable-parser=av1 --enable-protocol=file --enable-demuxer=mov --enable-muxer=mp4 \
    >"$workdir/configure.log" 2>&1) || { cat "$workdir/configure.log"; exit 1; }
make -C "$build" -j4 libavformat/libavformat.a libavcodec/libavcodec.a \
    libavutil/libavutil.a >"$workdir/make.log" 2>&1 || { tail -50 "$workdir/make.log"; exit 1; }

cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare \
    -I"$build" -I"$source_dir" -I"$root/scripts" -o "$workdir/test" "$root/scripts/test_mov_dav1_sample_entry.c" \
    "$build/libavformat/libavformat.a" "$build/libavcodec/libavcodec.a" "$build/libavutil/libavutil.a" \
    -lm -lpthread
"$workdir/test" "$workdir/media"
