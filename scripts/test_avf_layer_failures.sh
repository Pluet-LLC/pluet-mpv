#!/usr/bin/env bash
# A picture layer that keeps failing (patches/mpv/pool/
# 0445-avfoundation-a-layer-that-keeps-failing-is-told.patch): vo_avfoundation
# only emptied it again every 500 ms, with the sound playing on under a picture
# that stood. After a few failures in a row the decoder is opened again, once,
# at the same place; if that does not help the file ends as failed. The VO's
# own functions on a layer that fails (macOS), and the core's answer
# (player/playloop.c) in plain C. Pass an already-patched mpv tree for offline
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
status=0
if python3 "$E" symbol "$source_dir/player/playloop.c" "$workdir/core.inc" \
    --fn handle_picture_lost --fn handle_vo_events --return void 2>/dev/null; then
    cc -std=c11 -Wall -Wextra -Werror -I"$workdir" "$root/scripts/test_avf_layer_failures_core.c" -o "$workdir/core"
    "$workdir/core" || status=1
else
    echo "FAIL: the core is not told of a picture that cannot be shown"; status=1
fi
[[ "$(uname)" == Darwin ]] || exit $status
vo="$source_dir/video/out/vo_avfoundation.m"
python3 "$E" type "$vo" "$workdir/clock.inc" --name avf_host_clock
sed -n '/^\/\/ --- avf layer failures/,/^\/\/ --- end avf layer failures/p' "$vo" > "$workdir/region.inc"
flags=()
[[ -s "$workdir/region.inc" ]] && flags=(-DHAVE_LAYER_FAILURES)
python3 "$E" define "$vo" "$workdir/vo.inc" --name AVF_UNTIMED_READY_WAIT_NS
fns=(avf_ready_give_up_ns display_layer_needs_recovery recover_display_layer record_not_ready_drop
     record_deadline_drop wait_until_ready_for_more_media_data)
[[ -s "$workdir/region.inc" ]] && fns=("${fns[@]:0:5}" recover_failed_layer "${fns[5]}")
for fn in "${fns[@]}"; do
    python3 "$E" symbol "$vo" "$workdir/vo.inc" --append --fn "$fn"
done
clang -O1 -g -fno-objc-arc -Wall -Wextra -Werror -Wno-unused-function ${flags[@]+"${flags[@]}"} -I"$workdir" \
    -framework Foundation -framework CoreMedia -o "$workdir/test" "$root/scripts/test_avf_layer_failures.m"
"$workdir/test" || status=1
exit $status
