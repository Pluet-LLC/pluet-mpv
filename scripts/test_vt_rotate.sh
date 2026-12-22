#!/usr/bin/env bash
# A video filmed upright on a phone plays upright through vo_avfoundation with
# VideoToolbox (mpv 0434): H.264 and HEVC 10-bit clips with red, green, blue
# and white corners, flagged to be turned by 0, 90, 180 and 270 degrees; what
# the output gets has the size and the corners of the turned picture, is still
# a VideoToolbox frame of the same format, and nothing was dropped.
# Needs macOS 13, ffmpeg and a libmpv of the Apple series with
# vo_avfoundation: MPV_CFLAGS, MPV_LIBS as pkg-config gives them for it.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [[ -z "${MPV_CFLAGS:-}${MPV_LIBS:-}" ]]; then
    echo "skipped (no libmpv build given: MPV_CFLAGS, MPV_LIBS)"
    exit 0
fi
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
src="color=red:s=320x180:r=30[a];color=lime:s=320x180:r=30[b];color=white:s=320x180:r=30[c];color=blue:s=320x180:r=30[d];[a][b]hstack[t];[c][d]hstack[u];[t][u]vstack"
ffmpeg -hide_banner -loglevel error -f lavfi -i "$src" -t 3 -c:v libx264 -pix_fmt yuv420p "$work/h264.mp4"
ffmpeg -hide_banner -loglevel error -f lavfi -i "$src" -t 3 -c:v libx265 -x265-params log-level=error \
    -pix_fmt yuv420p10le -tag:v hvc1 "$work/hevc.mp4"
clips=()
for c in h264 hevc; do
    for r in 0 90 180 270; do
        # (FFmpeg's angle is counter-clockwise, mpv's clockwise.)
        ffmpeg -hide_banner -loglevel error -display_rotation $(((360 - r) % 360)) -i "$work/$c.mp4" -c copy "$work/$c-$r.mp4"
        clips+=("$work/$c-$r.mp4")
    done
done
# shellcheck disable=SC2086
clang -fno-objc-arc -Wall $MPV_CFLAGS "$root/scripts/test_vt_rotate.m" -o "$work/test" $MPV_LIBS \
    -framework Foundation -framework AVFoundation -framework QuartzCore -framework CoreMedia
"$work/test" "${clips[@]}" | tee "$work/out"
expect=("640x360 RGBW videotoolbox nv12" "360x640 WRGB videotoolbox nv12" \
    "640x360 BWRG videotoolbox nv12" "360x640 GBWR videotoolbox nv12" \
    "640x360 RGBW videotoolbox p010" "360x640 WRGB videotoolbox p010" \
    "640x360 BWRG videotoolbox p010" "360x640 GBWR videotoolbox p010")
n=0
while read -r line; do
    [[ "$line" == "${expect[$n]} drops=0" ]] || { echo "clip $n: wanted ${expect[$n]} drops=0"; exit 1; }
    n=$((n + 1))
done < <(grep '^[0-9]*x' "$work/out")
[ "$n" = 8 ] || { echo "only $n clips played"; exit 1; }
echo "turned videos play upright: passed"
