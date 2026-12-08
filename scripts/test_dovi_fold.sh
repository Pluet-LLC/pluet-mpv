#!/usr/bin/env bash
# FFmpeg 0323's fold of a Dolby Vision full enhancement layer into a profile
# 8.1 luma curve (libavcodec/dovi_fold.c), on synthetic pictures and on
# every profile 7 RPU of libdovi's test assets. See test_dovi_fold.c.
#
# Builds a host libavcodec (libavutil, the HEVC and AV1 decoders: the AV1
# decoder brings in FFmpeg's RPU writer) from the patched FFmpeg tree.
# Usage: test_dovi_fold.sh [patched-ffmpeg-tree [dovi_tool-checkout]]
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ffmpeg_dir="${1:-}"
dovi_dir="${2:-}"

workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

if [[ -z "$ffmpeg_dir" ]]; then
    ffmpeg_dir="$workdir/ffmpeg"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg apple "$ffmpeg_dir")
fi
read -r dovi_url dovi_ref dovi_commit < <(python3 - "$root/versions.json" <<'PY'
import json, sys
up = json.load(open(sys.argv[1]))["components"]["libdovi"]["upstream"]
print(up["url"], up["ref"], up["commit"])
PY
)
if [[ -z "$dovi_dir" ]]; then
    dovi_dir="$workdir/dovi_tool"
    git clone -q --depth 1 --branch "$dovi_ref" "$dovi_url" "$dovi_dir"
fi

build="$workdir/build"
mkdir -p "$build"
(cd "$build" && "$ffmpeg_dir/configure" --disable-everything --disable-programs \
    --disable-doc --disable-avformat --disable-avdevice --disable-avfilter \
    --disable-swscale --disable-swresample --disable-autodetect --disable-asm \
    --enable-decoder=hevc,av1 >/dev/null && make -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)" \
    libavutil/libavutil.a libavcodec/libavcodec.a >/dev/null)

cc -O1 -std=gnu11 -w -I"$build" -I"$ffmpeg_dir" \
    -o "$workdir/test" "$root/scripts/test_dovi_fold.c" "$ffmpeg_dir/libavcodec/dovi_fold.c" \
    "$build/libavcodec/libavcodec.a" "$build/libavutil/libavutil.a" -lm -lpthread

"$workdir/test" "$dovi_dir"/assets/tests/*.bin
