#!/usr/bin/env bash
# A subtitle handed to the OSD layer after its time is shown all the same
# (patch 0441), the first after a start or a skip too: vo_avfoundation's own
# hand-over with a real layer in a window (test_avf_osd_late.m). Needs macOS
# 14.4 and a screen that shows windows; without one it says "skipped". Pass an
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

vo="$source_dir/video/out/vo_avfoundation.m"
for fn in mark_show_at_once create_image_sample_buffer enqueue_osd_sample layer_time_ns \
    prime_osd_layer osd_layer_take_at_once clear_osd_layer osd_sample_due flip_enqueue_osd; do
    # (A tree without 0441 has neither of these: the test then fails.)
    [[ "$fn" = mark_show_at_once || "$fn" = osd_sample_due ]] && ! grep -q "$fn(" "$vo" && continue
    python3 "$root/scripts/extract.py" symbol "$vo" "$workdir/avf_osd_late.inc" --append --fn "$fn"
done
clang -O1 -fno-objc-arc -Wall -Wextra -Werror -Wno-unused-function -mmacosx-version-min=14.4 -I"$workdir" \
    -framework Cocoa -framework AVFoundation -framework CoreMedia -framework CoreVideo -framework QuartzCore \
    -o "$workdir/test" "$root/scripts/test_avf_osd_late.m"
"$workdir/test" || { code=$?; [ $code = 77 ] || exit $code; }
