#!/usr/bin/env bash
# The audio pts following the file's timestamps without steps
# (filters/f_decoder_wrapper.c, patch 0332): correct_audio_pts() VERBATIM,
# with MP_PTS_ROUNDING_TOLERANCE and MPCLAMP from common/common.h, driven by
# frames of different lengths against timestamps that are off by less than
# the rounding tolerance, or jump. Pass an already-patched mpv tree for
# offline use; otherwise fetch and patch the pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    # 0332 sits in series.common, so any group carries it.
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi
E="$root/scripts/extract.py"
inc="$workdir/audio_pts.inc"
python3 "$E" define "$source_dir/common/common.h" "$inc" \
    --name MP_PTS_ROUNDING_TOLERANCE --name MPCLAMP
python3 "$E" symbol "$source_dir/filters/f_decoder_wrapper.c" "$inc" --append \
    --fn correct_audio_pts --return void
cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter \
    -I"$workdir" "$root/scripts/test_audio_pts_follow.c" -o "$workdir/test" -lm
"$workdir/test"
