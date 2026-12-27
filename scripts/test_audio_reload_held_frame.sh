#!/usr/bin/env bash
# Compile reload_audio_output() and the ao filter's ao_process() from the
# patched mpv core (player/audio.c, patch 0034) and drive a reload while the
# ao filter still holds a frame meant for the old AO: the next AO must still be
# asked for (plezy#2530). Pass an already-patched mpv tree for offline use;
# otherwise fetch and patch the pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    # 0034 sits in series.common, so any group carries it. Apple's ao_process
    # also has the splice of a speed change (0362): both are run.
    for group in linux apple; do
        (cd "$root" && python3 scripts/patches.py fetch-pinned mpv "$group" "$workdir/$group")
        bash "${BASH_SOURCE[0]}" "$workdir/$group"
    done
    exit 0
fi
E="$root/scripts/extract.py"
audio="$source_dir/player/audio.c"
python3 "$E" type "$source_dir/player/core.h" "$workdir/reload_held_frame_types.inc" \
    --name playback_status --name ao_chain
python3 "$E" symbol "$audio" "$workdir/reload_held_frame.inc" --fn ao_process --return void
python3 "$E" symbol "$audio" "$workdir/reload_held_frame.inc" --append --fn reload_audio_output --return void
# The Apple series' reload also consults the passthrough back-off (0303).
defs=()
if grep -q 'spdif_backed_off(mpctx, ao_c->track)' "$audio"; then
    defs+=(-DHAVE_SPDIF_BACKOFF)
fi
# The Apple series' ao_process() also has a speed change cut in (0362).
if grep -q 'ao_c->splice_pending' "$audio"; then
    defs+=(-DHAVE_SPEED_SPLICE)
    grep '^#define SPLICE_REFILL_' "$audio" > "$workdir/reload_held_frame_splice.inc"
fi
# mpv builds its own sources without -Wsign-compare.
cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function \
    ${defs[@]+"${defs[@]}"} -I"$workdir" "$root/scripts/test_audio_reload_held_frame.c" \
    -o "$workdir/test" -lm
"$workdir/test"
