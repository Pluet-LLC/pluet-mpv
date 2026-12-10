#!/usr/bin/env bash
# Compile vo_avfoundation's host-mode clock (the marked "avf host clock" and
# "avf host present stamp" regions, patches 0391 and 0406) VERBATIM from the final Apple
# series and drive it against a model of a layer (it shows the sample with the
# latest stamp its clock has reached): a pause stops the picture at once and a
# resume goes on from there with the frames that were queued, started when the
# sound goes on (the PCM sink's clock starts ahead, a passthrough resume may be
# set for a time) so that each of them comes up with its sound; the frames after
# a seek keep their spacing; a seek, a frame step and a redraw while paused
# show at once, the redraw without skipping what is queued. A compressed
# stream's resume (0413): the clock stands until the sound is heard to go on,
# however long the player takes, and goes on where the sound is, no further
# than the next queued frame (none is left out), also when the core's first
# frame after the wait comes before the VO is told that it is over. Pass an
# already-patched mpv tree for offline use; otherwise fetch and patch the
# pinned source.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"

workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi

python3 "$root/scripts/extract.py" region "$source_dir/video/out/vo_avfoundation.m" \
    "$workdir/avf_host_present.inc" --start "avf host present stamp" \
    --require "avf_host_present_ns"
python3 "$root/scripts/extract.py" region "$source_dir/video/out/vo_avfoundation.m" \
    "$workdir/avf_host_clock.inc" --start "avf host clock" \
    --require "avf_host_clock_reset" --require "avf_host_clock_resume_start"

cc -O2 -std=c11 -Wall -Wextra -Werror -I"$workdir" \
    -o "$workdir/test" "$root/scripts/test_avf_host_clock.c"
"$workdir/test"
