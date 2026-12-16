#!/usr/bin/env bash
# Build the patched FFmpeg's hls and mov demuxers for the host (a minimal
# configure: no decoders, no asm, no programs) and play and seek in the
# playlist of a server that starts an encoder for each segment it has not made
# (Emby), whose fragments start a clock at 0 that only its initialization
# section places (patch 0320). The test is that server, behind io_open.
# Pass an already patched FFmpeg tree for offline use. SANITIZE=address (or
# another -fsanitize value) builds FFmpeg and the test with that sanitizer.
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
san=()
if [[ -n "${SANITIZE:-}" ]]; then
    san=(--extra-cflags="-fsanitize=$SANITIZE -fno-omit-frame-pointer" --extra-ldflags="-fsanitize=$SANITIZE")
fi
(cd "$build" && "$source_dir/configure" ${san[@]+"${san[@]}"} --disable-everything --disable-programs --disable-doc \
    --disable-autodetect --disable-asm --disable-avdevice --disable-avfilter \
    --disable-swscale --disable-swresample --disable-network \
    --enable-parser=h264 --enable-protocol=file --enable-demuxer=hls,mov --enable-muxer=mp4 >"$workdir/configure.log" 2>&1) \
    || { cat "$workdir/configure.log"; exit 1; }
make -C "$build" -j4 libavformat/libavformat.a libavcodec/libavcodec.a \
    libavutil/libavutil.a >"$workdir/make.log" 2>&1 || { tail -50 "$workdir/make.log"; exit 1; }

cc -O1 -g ${SANITIZE:+-fsanitize=$SANITIZE} -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare \
    -I"$build" -I"$source_dir" -o "$workdir/test" "$root/scripts/test_hls_encoder_runs.c" \
    "$build/libavformat/libavformat.a" "$build/libavcodec/libavcodec.a" "$build/libavutil/libavutil.a" \
    -lm -lpthread
"$workdir/test"
