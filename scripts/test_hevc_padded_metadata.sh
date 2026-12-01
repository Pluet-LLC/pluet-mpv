#!/usr/bin/env bash
# HDR10+ messages and Dolby Vision RPUs with zero padding behind them (patches
# 0306 and 0307), parsed by the patched FFmpeg's own code, built for the host:
# a padded HDR10+ message refused with the wrong error costs every picture,
# and a padded RPU costs the Dolby Vision metadata. The RPUs are libdovi's
# test assets at the dovi_tool commit versions.json records.
# Usage: test_hevc_padded_metadata.sh [patched-ffmpeg-tree [dovi_tool-checkout]]
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
dovi_dir="${2:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg apple "$source_dir")
fi
source_dir="$(cd "$source_dir" && pwd)"
if [[ -z "$dovi_dir" ]]; then
    read -r dovi_url dovi_ref < <(python3 - "$root/versions.json" <<'PY'
import json, sys
up = json.load(open(sys.argv[1]))["components"]["libdovi"]["upstream"]
print(up["url"], up["ref"])
PY
)
    dovi_dir="$workdir/dovi_tool"
    git clone -q --depth 1 --branch "$dovi_ref" "$dovi_url" "$dovi_dir"
fi

build="$workdir/build"
mkdir -p "$build"
(cd "$build" && "$source_dir/configure" --disable-everything --disable-programs --disable-doc \
    --disable-autodetect --disable-asm --disable-avdevice --disable-avfilter \
    --disable-swscale --disable-swresample --disable-network \
    --enable-decoder=hevc >"$workdir/configure.log" 2>&1) \
    || { cat "$workdir/configure.log"; exit 1; }
make -C "$build" -j4 libavcodec/libavcodec.a libavutil/libavutil.a >"$workdir/make.log" 2>&1 \
    || { tail -50 "$workdir/make.log"; exit 1; }

cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare \
    -I"$build" -I"$source_dir" -o "$workdir/test" "$root/scripts/test_hevc_padded_metadata.c" \
    "$build/libavcodec/libavcodec.a" "$build/libavutil/libavutil.a" -lm -lpthread
a="$dovi_dir/assets/tests"
"$workdir/test" "$a"/{profile5,profile8,profile84,fel_orig,mel_orig,cmv40_full_rpu,cmv4_0_2_xml_rpu,empty_dmv1_blocks,unordered_l8_blocks,trailing_bytes_rpu}.bin
