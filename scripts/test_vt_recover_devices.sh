#!/usr/bin/env bash
# Hardware decoding that goes on after a picture VideoToolbox refuses, on
# devices that differ in what they do then (FFmpeg patch 0315): the functions of
# videotoolbox.c compiled
# VERBATIM from the patched tree over models of their sessions. Pass
# an already patched FFmpeg tree for offline use.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg apple "$source_dir")
fi

E="$root/scripts/extract.py"
vt="$source_dir/libavcodec/videotoolbox.c"
python3 "$E" range "$source_dir/libavcodec/vt_internal.h" "$workdir/vt_context.inc" \
    --first '// The pictures the decoder has taken since the last one it can start' --last '} VTContext;'
python3 "$E" symbol "$vt" "$workdir/vt_recover.inc" --fn videotoolbox_forget_pictures --return void
python3 "$E" range "$vt" "$workdir/vt_recover.inc" --append \
    --first '#define KEPT_MAX_SIZE' --last '// Put a picture that repeats a reference picture in the place of the damaged'
python3 "$E" range "$vt" "$workdir/vt_recover.inc" --append \
    --first '// The picture in the bitstream buffer was not decoded (its error is ret).' \
    --last 'static int videotoolbox_h264_end_frame(AVCodecContext *avctx)'

cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I"$workdir" -o "$workdir/test" "$root/scripts/test_vt_recover_devices.c"
"$workdir/test"
