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
# does not wait for the sound is given its frames as ever, and says so under
# the lock the player reads it with (vo_set_waits_for_sound()). player/video.c's
# update_vo_sound_wait(), VERBATIM: not with display-timed frames, not for a
# frame step. The picture's own limit (AVF_HOST_SOUND_WAIT_NS) is longer than
# any the audio output gives the player. The driver around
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
python3 "$E" symbol "$v" "$workdir/vo_plan_held.inc" --append --fn vo_set_waits_for_sound --return void
python3 "$E" symbol "$source_dir/player/video.c" "$workdir/update_vo_sound_wait.inc" \
    --fn update_vo_sound_wait --return void

# The longest the audio output gives the player before it ends the wait
# itself (the start's grace at its last doubling, the stall timeout's
# largest value), and the picture's own limit for a core that never ends it,
# which must be longer.
limits="$(python3 - "$source_dir" <<'PY'
import re, sys
src = sys.argv[1]
ao = open(src + "/audio/out/ao_avfoundation.m").read()
vo = open(src + "/video/out/vo_avfoundation.m").read()
def one(pattern, text):
    found = re.findall(pattern, text)
    if len(found) != 1:
        sys.exit("expected one match of %r, found %d" % (pattern, len(found)))
    return found[0]
grace_s = float(one(r"#define AVP_START_GRACE_NS\s+MP_TIME_S_TO_NS\(([0-9.]+)\)", ao))
doublings = int(one(r"#define AVP_RETRY_DOUBLINGS\s+([0-9]+)", ao))
stall_s = float(one(r'"compressed-stall-timeout", OPT_DOUBLE\(opt_compressed_stall_timeout\),'
                    r'\s*M_RANGE\(0, ([0-9.]+)\)', ao))
vo_ms = float(one(r"#define AVF_HOST_SOUND_WAIT_NS MP_TIME_MS_TO_NS\(([0-9.]+)\)", vo))
ao_ms = max(grace_s * 1000 * (1 << doublings), stall_s * 1000)
print("-DAO_LONGEST_WAIT_MS=%d -DVO_SOUND_WAIT_MS=%d" % (ao_ms, vo_ms))
PY
)"

# shellcheck disable=SC2086
cc -O2 -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -pthread -I"$workdir" $limits \
    -o "$workdir/test" "$root/scripts/test_ao_avfoundation_sound_wait.c"
"$workdir/test"
