#!/usr/bin/env bash
# Compile vo_avfoundation's subtitle compositing (patch 0329) VERBATIM from the
# final Apple series and run it on real pixel buffers (see
# test_avf_pip_composite.m). Needs macOS. Pass an already-patched mpv tree for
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
inc="$workdir/avf_pip_composite.inc"
symbol() { python3 "$root/scripts/extract.py" symbol "$vo" "$inc" --append --fn "$1"; }
python3 "$root/scripts/extract.py" region "$vo" "$inc" --start "avf frame-space osd core"
for fn in is_nv12_format is_p010_format is_biplanar_yuv_format is_full_range_yuv_format \
    set_colorspace_from_attachments copy_pixel_buffer_attachment copy_pixel_buffer_metadata \
    get_yuv_coefficients copy_pixel_buffer_planes clip_u8 clip_u10; do
    symbol "$fn"
done
python3 "$root/scripts/extract.py" region "$vo" "$workdir/level.inc" --start "avf hdr subtitle level"
cat "$workdir/level.inc" >> "$inc"
for fn in osd_hdr_table composite_yuv_frame composite_frame; do
    symbol "$fn"
done

# The VO's deployment target: CVBufferGetAttachment is deprecated from 12.
clang -O2 -fno-objc-arc -Wall -Wextra -Werror -Wno-unused-function -mmacosx-version-min=11.0 \
    -I"$workdir" -framework Foundation -framework CoreVideo -framework CoreGraphics \
    -o "$workdir/test" "$root/scripts/test_avf_pip_composite.m"
"$workdir/test"
