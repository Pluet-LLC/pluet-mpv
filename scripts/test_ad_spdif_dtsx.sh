#!/usr/bin/env bash
# DTS:X is told from DTS-HD Master Audio by the packet itself (mpv 0435):
# ad_spdif's own functions on the first packet of FFmpeg's two test samples
# (fate-suite dts/, fetched and checked), with a minimal host build of the
# patched FFmpeg. The parser calls both DTS-HD MA; taken at its word, no
# DTS:X stream went to the output that renders its heights.
# Usage: test_ad_spdif_dtsx.sh [patched-mpv [patched-ffmpeg [folder with the samples]]]
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
mpv_dir="${1:-}"
ffmpeg_dir="${2:-}"
samples="${3:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$mpv_dir" ]]; then
    mpv_dir="$workdir/mpv"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$mpv_dir")
fi
if [[ -z "$ffmpeg_dir" ]]; then
    ffmpeg_dir="$workdir/ffmpeg"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg apple "$ffmpeg_dir")
fi
ffmpeg_dir="$(cd "$ffmpeg_dir" && pwd)"
if [[ -z "$samples" ]]; then
    samples="$workdir/samples"
    mkdir -p "$samples"
    for f in dtsx_7.1.4_24bit.dts master_audio_7.1_24bit.dts; do
        curl -fsSL --retry 3 -o "$samples/$f" "https://fate-suite.ffmpeg.org/dts/$f"
    done
fi
(cd "$samples" && python3 - <<'PY'
import hashlib
for name, want in (("dtsx_7.1.4_24bit.dts", "f3b5ac8a758fbf341805d00878a91507c4c663f9466a1bb56a5a3a93813da517"),
                   ("master_audio_7.1_24bit.dts", "227f1008f9529b2bdf937ce856d2562d0128162ac930e2579ef4b8fd7474ee18")):
    assert hashlib.sha256(open(name, "rb").read()).hexdigest() == want, name
PY
)
mpv_c="$mpv_dir/audio/decode/ad_spdif.c"
python3 "$root/scripts/extract.py" symbol "$mpv_c" "$workdir/objects.inc" --fn truehd_substreams --return int
python3 "$root/scripts/extract.py" symbol "$mpv_c" "$workdir/objects.inc" --append --fn dts_decoded_profile --return int
python3 "$root/scripts/extract.py" symbol "$mpv_c" "$workdir/objects.inc" --append --fn no_audio_objects --return bool
mkdir "$workdir/build"
(cd "$workdir/build" && "$ffmpeg_dir/configure" --disable-everything --disable-programs --disable-doc --disable-autodetect \
    --disable-asm --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample \
    --enable-parser=dca --enable-decoder=dca --enable-demuxer=dts --enable-protocol=file >"$workdir/configure.log" 2>&1) \
    || { cat "$workdir/configure.log"; exit 1; }
make -C "$workdir/build" -j4 >"$workdir/make.log" 2>&1 || { tail -40 "$workdir/make.log"; exit 1; }
cc -O1 -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -I"$workdir" -I"$workdir/build" -I"$ffmpeg_dir" \
    -o "$workdir/test" "$root/scripts/test_ad_spdif_dtsx.c" "$workdir/build/libavformat/libavformat.a" \
    "$workdir/build/libavcodec/libavcodec.a" "$workdir/build/libavutil/libavutil.a" -lm -lpthread
"$workdir/test" "$samples/dtsx_7.1.4_24bit.dts" yes "$samples/master_audio_7.1_24bit.dts" no
