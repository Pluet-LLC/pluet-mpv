#!/usr/bin/env bash
# A resume whose sound is waited for (patch mpv 0413), against a real AVPlayer
# that plays: the "avp sound wait" region of audio/out/ao_avfoundation.m,
# compiled VERBATIM, looks at a real item's timebase every 5 ms after each of
# six pauses and resumes, as the driver does. The wait ends because the
# playhead is seen to go on (never at its limit), not before the player was
# told to go on, and the playhead read at that look goes on at the rate of
# time from there: the time worked out by it for a frame a quarter of a second
# on is when the playhead gets there, within 2 ms. That is what the picture's
# start goes by. The player is given silence as PCM (the wait reads only the
# item's timebase, whatever the stream; what a television and a receiver take
# to go on with a compressed one is not measured here). Skips where no player
# plays (no audio output). macOS only. Pass an already-patched mpv tree for
# offline use.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi
python3 "$root/scripts/extract.py" region "$source_dir/audio/out/ao_avfoundation.m" \
    "$workdir/avp_sound_wait.inc" --start "avp sound wait" \
    --require "avp_sound_wait_check" --require "avp_sound_wait_begin"
xcrun --sdk macosx clang -x objective-c -std=gnu11 -fno-objc-arc -Wall -Werror \
    -I"$workdir" "$root/scripts/test_ao_avfoundation_resume_heard.m" \
    -framework AVFoundation -framework CoreMedia -framework Foundation -o "$workdir/test"
"$workdir/test" "$workdir/silence.wav"
