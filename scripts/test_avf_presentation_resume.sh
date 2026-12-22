#!/usr/bin/env bash
# The app inactive for a moment (Control Center, Siri, Picture in Picture) and
# back: vo_avfoundation empties the layer (recover_display_layer()) and hands
# the frames that took over again (patch 0433). Its own functions, compiled out
# of the final Apple series, with a real host-clock ring and a layer that is a
# queue: while playing the picture goes on without a gap, paused the clock
# still has the frames it counts, and a layer that failed gets nothing back.
# Needs macOS. Pass an already-patched mpv tree for offline use.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi
vo="$source_dir/video/out/vo_avfoundation.m"
E="$root/scripts/extract.py"
python3 "$E" type "$vo" "$workdir/clock.inc" --name avf_host_clock
python3 "$E" define "$vo" "$workdir/ring.inc" --name AVF_HOST_RING
for fn in avf_host_ring_shown host_clock_now host_ring_drop host_ring_clear host_ring_shown host_ring_push \
    host_ring_hand_over recover_display_layer; do
    if ! python3 "$E" symbol "$vo" "$workdir/ring.inc" --append --fn "$fn" 2>"$workdir/err"; then
        [ "$fn" = host_ring_drop ] || [ "$fn" = host_ring_hand_over ] || { cat "$workdir/err"; exit 1; }
        echo "no $fn(): the frames a flush takes are gone"; exit 1
    fi
done
clang -O2 -fno-objc-arc -Wall -Wextra -Werror -Wno-unused-function -I"$workdir" \
    -framework Foundation -framework CoreMedia -framework CoreVideo \
    -o "$workdir/test" "$root/scripts/test_avf_presentation_resume.m"
"$workdir/test"
