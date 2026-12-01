#!/usr/bin/env bash
# Exact seeks (patches 0339, 0340, 0343), with the functions compiled VERBATIM
# from the patched tree: the time a keyframe range of the cache starts at
# (demux.c, compute_keyframe_times()), the steps back to the keyframe before
# the target in transport streams and MP4 (demux_lavf.c) over a model of a
# file, and the pictures of an H.264 open GOP VideoToolbox isn't given
# (vd_lavc.c). Pass an already-patched mpv tree for offline use; otherwise
# fetch and patch the pinned source.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi

E="$root/scripts/extract.py"
demux="$source_dir/demux/demux.c"
lavf="$source_dir/demux/demux_lavf.c"
vd="$source_dir/video/decode/vd_lavc.c"
python3 "$E" symbol "$demux" "$workdir/keyframe_times.inc" --fn compute_keyframe_times --return 'struct demux_packet *'
python3 "$E" range "$lavf" "$workdir/step_back_types.inc" \
    --first '#define STEP_BACK_LEAD 1.25' --last 'struct format_hack {'
python3 "$E" range "$lavf" "$workdir/step_back_types.inc" --append \
    --first '// How libavformat'"'"'s seeks in this format miss the keyframe they should find.' --last 'struct nested_stream {'
python3 "$E" symbol "$lavf" "$workdir/step_back.inc" --fn update_key_distance --return void
python3 "$E" range "$lavf" "$workdir/step_back.inc" --append \
    --first 'static int64_t seek_ts(double pts)' --last 'static void demux_drop_buffers_lavf(demuxer_t *demuxer)'
python3 "$E" symbol "$vd" "$workdir/leading.inc" --fn start_skip_leading --return void
python3 "$E" symbol "$vd" "$workdir/leading.inc" --append --fn is_skipped_leading --return bool

cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare \
    -I"$workdir" -o "$workdir/test" "$root/scripts/test_exact_seek.c" -lm
"$workdir/test"
