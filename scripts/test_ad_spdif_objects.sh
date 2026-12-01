#!/usr/bin/env bash
# Whether ad_spdif may say that a TrueHD or DTS-HD stream has no audio objects
# (mpv 0336), compiled verbatim from the patched decoder. Without it every such
# track opens the spatial output, is refused after it began and starts again.
# Usage: test_ad_spdif_objects.sh <patched-mpv-tree> <patched-ffmpeg-tree> [plain TrueHD files]
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
mpv_dir="${1:-}"
ffmpeg_dir="${2:-}"
if [[ -z "$mpv_dir" ]]; then
    mpv_dir="$workdir/mpv"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$mpv_dir")
fi
if [[ -z "$ffmpeg_dir" ]]; then
    ffmpeg_dir="$workdir/ffmpeg"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg apple "$ffmpeg_dir")
fi
shift $(( $# < 2 ? $# : 2 ))
python3 "$root/scripts/extract.py" symbol "$mpv_dir/audio/decode/ad_spdif.c" "$workdir/objects.inc" \
    --fn truehd_substreams --return int
python3 "$root/scripts/extract.py" symbol "$mpv_dir/audio/decode/ad_spdif.c" "$workdir/objects.inc" \
    --append --fn no_audio_objects --return bool
mkdir -p "$workdir/inc/libavutil"
printf '#define AV_HAVE_BIGENDIAN 0\n#define AV_HAVE_FAST_UNALIGNED 1\n' > "$workdir/inc/libavutil/avconfig.h"
cc -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -I"$workdir" -I"$workdir/inc" -I"$ffmpeg_dir" \
    "$root/scripts/test_ad_spdif_objects.c" -o "$workdir/test"
"$workdir/test" "$@"
