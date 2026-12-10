#!/usr/bin/env bash
# Compile vo_avfoundation's speed-change rule (the marked "avf rate step"
# region, patch 0397) VERBATIM from the final Apple series and drive it
# against a model of a media-mode layer (a frame is shown when the timebase
# reaches its media time): at a change of the playback speed every frame is
# shown at the time the core planned it for, whatever the queue lead; a change
# of the stream's frame rate is not taken for one. Pass an already-patched mpv
# tree for offline use; otherwise fetch and patch the pinned source.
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
    "$workdir/avf_rate_step.inc" --start "avf rate step" \
    --require "avf_rate_step_frame"

cc -O2 -std=c11 -Wall -Wextra -Werror -I"$workdir" \
    -o "$workdir/test" "$root/scripts/test_avf_rate_step.c" -lm
"$workdir/test"
