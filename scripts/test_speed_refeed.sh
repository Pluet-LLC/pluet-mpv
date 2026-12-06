#!/usr/bin/env bash
# Compile when a speed change has the sound made again (player/command.c,
# patch 0361): a deep output playing PCM gets UPDATE_AD, the refeed patch 0353
# does for a new decoder; passthrough, a shallow output, a chain not playing
# yet and other options do not. test_audio_decoder_change.sh covers the
# refeed itself. Pass an already-patched mpv tree for offline use; otherwise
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
python3 "$root/scripts/extract.py" range "$source_dir/player/command.c" "$workdir/speed_refeed.inc" \
    --first '    // A speed change: the sound the output holds was made by the speed filter' \
    --last '        flags |= UPDATE_AD;' --last-inclusive
python3 "$root/scripts/extract.py" define "$source_dir/player/command.c" "$workdir/speed_define.inc" \
    --name SPEED_REFEED_MIN_QUEUED
cat "$workdir/speed_define.inc" "$workdir/speed_refeed.inc" > "$workdir/all.inc"
mv "$workdir/all.inc" "$workdir/speed_refeed.inc"
cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function \
    -I"$workdir" "$root/scripts/test_speed_refeed.c" -o "$workdir/test"
"$workdir/test"
