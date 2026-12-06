#!/usr/bin/env bash
# Compile how a speed change is cut in (player/audio.c, patch 0362): while the
# output plays the old sound on, the sound made again at the new speed is held
# until what's held reaches a point the output can cut at (ao_cut()), and then
# follows the old exactly there, trimmed to the sample; an output that can't
# cut has it follow all of the old. The playing point, the speed of each part
# of the queue, the video's account of the written audio and the A/V
# difference's account of the time to the next frame stay exact. Pass
# an already-patched mpv tree for offline use; otherwise fetch and patch the
# pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    # 0362 sits in series.apple: the output that can cut is AVFoundation's.
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi
E="$root/scripts/extract.py"
audio="$source_dir/player/audio.c"
python3 "$E" type "$source_dir/player/core.h" "$workdir/speed_splice_types.inc" \
    --name playback_status --name ao_chain
python3 "$E" define "$audio" "$workdir/speed_splice_defs.inc" \
    --name SPLICE_MIN_LEAD --name SPLICE_REFILL_TURN --name SPLICE_REFILL_LOW
: > "$workdir/speed_splice.inc"
for fn in queued_media_back:double queued_out_back:double queued_speed_at:double \
          queued_speed_prune:void splice_held_start:double splice_held_end:double \
          splice_finish:void splice_process:void audio_media_ahead:double; do
    python3 "$E" symbol "$audio" "$workdir/speed_splice.inc" --append \
        --fn "${fn%%:*}" --return "${fn#*:}"
done
cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$workdir" "$root/scripts/test_speed_splice.c" -o "$workdir/test" -lm
"$workdir/test"
