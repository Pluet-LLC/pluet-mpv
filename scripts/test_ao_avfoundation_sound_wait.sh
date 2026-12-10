#!/usr/bin/env bash
# A resume of the compressed (AVPlayer) sink whose sound is waited for (patch
# mpv 0413). The "avp sound wait" region of audio/out/ao_avfoundation.m,
# compiled VERBATIM from the final Apple series and run on a fake clock with
# players that take 40 ms to 1.5 s to go on: the wait ends when the playhead is
# seen to go on (at one look with its timebase running, at two without), never
# for a playhead that stands or was only set somewhere, and at its limit for
# one that does not go on. And the core's side of it, audio/out/buffer.c's
# ao_set_sound_waits() and ao_sound_waits() and video/out/vo.c's
# vo_set_frame_plan_held(), vo_frame_plan_held(), vo_ask_frame_plan(),
# vo_set_paused() and vo_is_ready_for_frame(), VERBATIM: while the sound
# waits no time is a plan and a driver that waits for the sound gets no timed
# frame, the driver is told of the beginning and the end, the first plan after
# it is told, and the player is woken when the wait is over; a driver that
# does not wait for the sound is given its frames as ever. The driver around
# the first is covered by test_ao_avfoundation_fallback.sh, the picture's
# clock by test_avf_host_clock.sh. Plain C. Pass an already-patched mpv tree
# for offline use; otherwise fetch and patch the pinned source.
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
python3 "$E" region "$source_dir/audio/out/ao_avfoundation.m" \
    "$workdir/avp_sound_wait.inc" --start "avp sound wait" \
    --require "avp_sound_wait_check" --require "avp_sound_wait_begin"
b="$source_dir/audio/out/buffer.c"
python3 "$E" symbol "$b" "$workdir/ao_sound_waits.inc" --fn ao_set_sound_waits --return void
python3 "$E" symbol "$b" "$workdir/ao_sound_waits.inc" --append --fn ao_sound_waits --return bool
v="$source_dir/video/out/vo.c"
python3 "$E" symbol "$v" "$workdir/vo_plan_held.inc" --fn vo_is_ready_for_frame --return bool
python3 "$E" symbol "$v" "$workdir/vo_plan_held.inc" --append --fn vo_set_paused --return void
python3 "$E" symbol "$v" "$workdir/vo_plan_held.inc" --append --fn vo_ask_frame_plan --return int64_t
python3 "$E" symbol "$v" "$workdir/vo_plan_held.inc" --append --fn vo_set_frame_plan_held --return void
python3 "$E" symbol "$v" "$workdir/vo_plan_held.inc" --append --fn vo_frame_plan_held --return bool

cc -O2 -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -pthread -I"$workdir" \
    -o "$workdir/test" "$root/scripts/test_ao_avfoundation_sound_wait.c"
"$workdir/test"
