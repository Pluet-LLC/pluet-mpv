#!/usr/bin/env bash
# Compile vo_avfoundation's layer recovery and OSD hand-over VERBATIM from the
# final Apple series with the layers replaced by queues (patch 0326; see
# test_avf_osd_recovery.m). Needs macOS. Pass an already-patched mpv tree for
# offline use; otherwise fetch and patch the pinned source.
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
for fn in display_layer_needs_recovery recover_display_layer create_osd_sample_buffer \
    enqueue_osd_sample; do
    python3 "$root/scripts/extract.py" symbol "$vo" "$workdir/avf_osd_recovery.inc" --append --fn "$fn"
done

clang -O2 -fno-objc-arc -Wall -Wextra -Werror -Wno-unused-function -I"$workdir" \
    -framework Foundation -framework CoreMedia -framework CoreVideo \
    -o "$workdir/test" "$root/scripts/test_avf_osd_recovery.m"
"$workdir/test"
