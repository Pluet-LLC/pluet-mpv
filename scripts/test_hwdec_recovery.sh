#!/usr/bin/env bash
# The hardware decoder's mid-stream error recovery (patch 0025, made
# configurable by 0306): handle_err() in video/decode/vd_lavc.c, compiled
# VERBATIM from the final Apple series, against the option defaults read from
# the same file. With the defaults a hwdec that has delivered frames gets one
# keyframe (0373; two before), or 240 errored frames, before the software fallback; while
# probing it falls back at --hwdec-software-fallback; --hwdec-recover-keyframes=0
# is upstream mpv's behaviour. The defaults differ by platform (0411: two
# keyframes and no limit of time on Apple, one keyframe or 2 seconds
# elsewhere); both sets are built here, the Apple one with -DHWDEC_TEST_APPLE
# (the "hwdec recovery defaults" region with that name for __APPLE__), and the
# checks written for 0373's defaults run on the other. Pass an already-patched mpv tree for offline
# use; otherwise fetch and patch the pinned source.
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
vd="$source_dir/video/decode/vd_lavc.c"
python3 "$E" symbol "$vd" "$workdir/handle_err.inc" --fn handle_err --return void
# The shipped defaults, as initializers the test reuses.
python3 "$E" range "$vd" "$workdir/defaults.inc" \
    --first '        .recover_keyframes = ' --last '        .recover_max_frames = ' --last-inclusive
python3 "$E" range "$vd" "$workdir/defaults.inc" --append \
    --first '        .software_fallback = 3,' --last '        .software_fallback = 3,' --last-inclusive

python3 "$E" region "$vd" "$workdir/recover_defaults.raw" --start "hwdec recovery defaults" \
    --require "HWDEC_RECOVER_KEYFRAMES"
grep -q '^#ifdef __APPLE__$' "$workdir/recover_defaults.raw"
sed 's/^#ifdef __APPLE__$/#ifdef HWDEC_TEST_APPLE/' "$workdir/recover_defaults.raw" \
    > "$workdir/recover_defaults.inc"

for which in "" -DHWDEC_TEST_APPLE; do
    cc -O1 -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter $which -I"$workdir" \
        -o "$workdir/test" "$root/scripts/test_hwdec_recovery.c"
    "$workdir/test"
done

# The decoder that takes over (patch 0373): see test_hwdec_takeover.c.
python3 "$E" symbol "$vd" "$workdir/hwdec_takeover.inc" --fn hwdec_gop_drop --return void
for fn in hwdec_gop_keep:void hwdec_gop_requeue:void hwdec_skip_requeued:bool handle_err:void \
          send_packet:int send_queued_packet:void receive_frame:int; do
    python3 "$E" symbol "$vd" "$workdir/hwdec_takeover.inc" --append --fn "${fn%%:*}" --return "${fn##*:}"
done
python3 "$E" define "$vd" "$workdir/hwdec_takeover_defs.inc" --name HWDEC_GOP_MAX_PACKETS --name HWDEC_GOP_MAX_BYTES
python3 "$E" range "$vd" "$workdir/defaults.inc" --append \
    --first '        .recover_max_time = ' --last '        .recover_max_time = ' --last-inclusive
for which in "" -DHWDEC_TEST_APPLE; do
    cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function $which \
        -I"$workdir" -o "$workdir/test_takeover" "$root/scripts/test_hwdec_takeover.c" -lm
    "$workdir/test_takeover"
done
