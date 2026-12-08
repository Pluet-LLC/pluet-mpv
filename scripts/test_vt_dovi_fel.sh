#!/usr/bin/env bash
# FFmpeg 0323 end to end on a Mac: a Dolby Vision profile 7 stream with a
# full enhancement layer through the VideoToolbox Dolby Vision session; each
# picture's DolbyVisionRPUData must be an 8.1 RPU with the layer's residual
# folded into its luma curve, the same again after a seek. See
# test_vt_dovi_fel.c.
#
# The stream is made here: pictures and RPUs by test_vt_dovi_fel_fixture.c,
# both layers encoded with x265, joined by test_vt_dovi_fel_mux.py, put in
# Matroska by FFmpeg's own muxer. Needs x265 and libdovi (Homebrew: x265,
# dovi_tool), and a Mac whose VideoToolbox decodes HEVC Main 10 (a virtual
# Mac without it skips, with a warning).
# Usage: test_vt_dovi_fel.sh [patched-ffmpeg-tree]
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ffmpeg_dir="${1:-}"

workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
log="$workdir/build.log"

if [[ -z "$ffmpeg_dir" ]]; then
    ffmpeg_dir="$workdir/ffmpeg"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg apple "$ffmpeg_dir")
fi
prefix="$(brew --prefix)"
for tool in x265; do
    command -v "$tool" >/dev/null || { echo "$tool is missing (brew install x265 dovi_tool)" >&2; exit 1; }
done
[[ -f "$prefix/include/libdovi/rpu_parser.h" ]] || { echo "libdovi is missing (brew install libdovi)" >&2; exit 1; }

build="$workdir/build"
mkdir -p "$build"
(cd "$build" && "$ffmpeg_dir/configure" --disable-everything --disable-programs \
    --disable-doc --disable-avdevice --disable-avfilter --disable-swresample \
    --disable-autodetect --enable-videotoolbox --enable-hwaccel=hevc_videotoolbox \
    --enable-decoder=hevc --enable-parser=hevc --enable-demuxer=matroska,hevc \
    --enable-muxer=matroska --enable-protocol=file --enable-libdovi \
    --extra-cflags="-I$prefix/include" --extra-ldflags="-L$prefix/lib" >"$log" 2>&1 &&
    make -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)" \
    libavutil/libavutil.a libavcodec/libavcodec.a libavformat/libavformat.a \
    libswscale/libswscale.a >>"$log" 2>&1) || { tail -40 "$log" >&2; exit 1; }

libs=("$build/libavformat/libavformat.a" "$build/libavcodec/libavcodec.a"
      "$build/libswscale/libswscale.a" "$build/libavutil/libavutil.a"
      -L"$prefix/lib" -ldovi -framework CoreFoundation -framework CoreVideo
      -framework CoreMedia -framework VideoToolbox -framework CoreServices
      -framework QuartzCore -lm -lz -lbz2 -liconv)
for prog in test_vt_dovi_fel_fixture test_vt_dovi_fel; do
    cc -O1 -std=gnu11 -w -I"$build" -I"$ffmpeg_dir" -o "$workdir/$prog" \
        "$root/scripts/$prog.c" "${libs[@]}"
done

w=1280 h=720 frames=48
x265_opts=(--input-depth 10 --input-csp i420 --fps 24 --output-depth 10 --profile main10
           --aud --repeat-headers --bframes 3 --b-adapt 0 --keyint 24 --min-keyint 24
           --no-scenecut --no-open-gop --crf 8 --log-level error --no-info
           --colorprim bt2020 --transfer smpte2084 --colormatrix bt2020nc)
"$workdir/test_vt_dovi_fel_fixture" "$workdir/bl.yuv" "$workdir/el.yuv" "$workdir/rpus.bin" $w $h $frames
x265 "${x265_opts[@]}" --input "$workdir/bl.yuv" --input-res ${w}x${h} -o "$workdir/bl.hevc"
x265 "${x265_opts[@]}" --input "$workdir/el.yuv" --input-res $((w / 2))x$((h / 2)) -o "$workdir/el.hevc"
python3 "$root/scripts/test_vt_dovi_fel_mux.py" "$workdir/bl.hevc" "$workdir/el.hevc" \
    "$workdir/rpus.bin" "$workdir/p7.hevc"
"$workdir/test_vt_dovi_fel_fixture" mux "$workdir/p7.hevc" "$workdir/p7.mkv" $w $h 24

set +e
"$workdir/test_vt_dovi_fel" "$workdir/p7.mkv" "$workdir/el.hevc"
rc=$?
set -e
if [[ $rc -eq 77 ]]; then
    echo "::warning::test_vt_dovi_fel skipped: VideoToolbox does not decode HEVC Main 10 here"
    exit 0
fi
exit $rc
