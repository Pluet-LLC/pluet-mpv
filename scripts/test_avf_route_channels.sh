#!/usr/bin/env bash
# The audio session's output channels asked for again when the route offers
# more of them later (patch mpv 0409, the "avf route channels" region of
# audio/out/ao_avfoundation.m), compiled VERBATIM from the final Apple series:
# asked only where the route offers more than are in use and fewer than the
# output wanted are in use, never where the sound has its channels, and not
# over and over for a route that does not take the number. And the driver
# around it, read from the patched file: the question is put at a change of
# the route and of the renderer's output, and it opens nothing again. Pass an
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

ao="$source_dir/audio/out/ao_avfoundation.m"
python3 "$root/scripts/extract.py" region "$ao" \
    "$workdir/avf_route.inc" --start "avf route channels" --require "avf_route_ask_again"

cc -O2 -std=c11 -Wall -Wextra -Werror -I"$workdir" \
    -o "$workdir/test" "$root/scripts/test_avf_route_channels.c"
"$workdir/test"

# The driver: route_changed() only sets the session's preference. It does not
# reload the output, flush the renderer or touch the player; it is called at a
# route change of either sink and at a change of the renderer's output.
python3 "$root/scripts/extract.py" symbol "$ao" "$workdir/route_changed.inc" --fn route_changed
fail=0
grep -q 'setPreferredOutputNumberOfChannels' "$workdir/route_changed.inc" ||
    { echo "FAIL: route_changed() does not set the preferred channels"; fail=1; }
if grep -Eq 'ao_request_reload|flush|pcm_halt|pcm_run|setRate|avp_rebuild|usleep' "$workdir/route_changed.inc"; then
    echo "FAIL: route_changed() touches the sound that plays"; fail=1
fi
[[ "$(grep -c 'route_changed(ao)\|route_changed(self->ao)' "$ao")" -ge 3 ]] ||
    { echo "FAIL: route_changed() is not called from the three notifications"; fail=1; }
grep -q 'addObserverForName:AVAudioSessionRouteChangeNotification' "$ao" ||
    { echo "FAIL: the PCM sink does not watch the route"; fail=1; }
[[ $fail == 0 ]] && echo "avf route channels (driver): ok"
exit $fail
