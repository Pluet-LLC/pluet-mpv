#!/usr/bin/env bash
# Compile the subtitle preroll of an exact seek from the patched demuxer
# (demux/demux.c, patch 0425) and run it over a model of a file: a picture
# subtitle that started before the target is read and handed on, the picture
# and sound start at the last keyframe at or before the target as the seek
# would have them, nothing is handed on twice and nothing is lost, and
# without a keyframe in the stretch read the seek is an ordinary exact one
# again. Matroska and MP4, seeks of the demuxer's own, keyframe seeks and
# files with no subtitle on are left alone. Pass an already-patched mpv tree
# for offline use; otherwise fetch and patch the pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    # 0425 sits in series.apple, series.linux and series.windows.
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv linux "$source_dir")
fi
E="$root/scripts/extract.py"
demux="$source_dir/demux/demux.c"
python3 "$E" type "$demux" "$workdir/sub_preroll_types.inc" --name sub_preroll
python3 "$E" range "$demux" "$workdir/sub_preroll.inc" \
    --first "// Pluet: an exact seek's subtitles. A picture subtitle" \
    --last '// Returns true if there was "progress" (lock was released temporarily).'
cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function \
    -I"$workdir" -I"$source_dir" "$root/scripts/test_demux_sub_preroll.c" -o "$workdir/test" -lm
"$workdir/test"
