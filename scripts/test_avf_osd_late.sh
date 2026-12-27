#!/usr/bin/env bash
# A subtitle handed to the OSD layer after its time is shown all the same
# (patch 0441), the first after a start or a skip too: vo_avfoundation's own
# hand-over with a real layer in a window (test_avf_osd_late.m). Needs macOS
# 14.4 and a screen that shows windows; without one it says "skipped",
# in CI as a warning on the run. Pass an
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
    prime_osd_layer osd_layer_take_at_once clear_osd_layer osd_sample_due \
    osd_confirm_stop osd_layer_cleared osd_confirm_taken osd_confirm flip_enqueue_osd; do
    # (A tree without 0441 has not all of these: the test then fails.)
    case "$fn" in
        mark_show_at_once | osd_sample_due | osd_confirm* | osd_layer_cleared) grep -q "$fn(" "$vo" || continue ;;
    esac
    python3 "$root/scripts/extract.py" symbol "$vo" "$workdir/avf_osd_late.inc" --append --fn "$fn"
done
confirm=()
if grep -q "@interface AVFOsdLook" "$vo"; then
    confirm=(-DOSD_CONFIRM)
    sed -n '/^@interface AVFOsdLook/,/^@implementation AVFOsdLook/p' "$vo" > "$workdir/avf_osd_look.inc"
    echo "@end" >> "$workdir/avf_osd_look.inc"
    grep "^#define AVF_OSD_CONFIRM_" "$vo" >> "$workdir/avf_osd_look.inc"
fi
clang ${confirm[@]+"${confirm[@]}"} -O1 -fno-objc-arc -Wall -Wextra -Werror -Wno-unused-function -mmacosx-version-min=14.4 -I"$workdir" \
    -framework Cocoa -framework AVFoundation -framework CoreMedia -framework CoreVideo -framework IOSurface -framework QuartzCore \
    -o "$workdir/test" "$root/scripts/test_avf_osd_late.m"
code=0
"$workdir/test" || code=$?
if [[ $code == 77 ]]; then
    # No failure, and not a pass either: CI shows this on the run's page.
    echo "::warning title=test_avf_osd_late::skipped, nothing was checked: no screen here shows a layer"
    exit 0
fi
exit $code
