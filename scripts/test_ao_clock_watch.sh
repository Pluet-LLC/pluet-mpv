#!/usr/bin/env bash
# The system stops the sound's clock (an interruption, a route that goes, the
# sound of another app) without being asked, and the picture stands with it
# (patches/mpv/pool/0443-avfoundation-a-clock-the-system-stopped-goes-on.patch).
# The policy (audio/out/ao_avf_watch.h) on a clock of its own, and, on macOS,
# ao_avfoundation's PCM sink and ao_spatial with a real synchronizer whose rate
# is set to 0 from outside: it goes on by itself from the same place, never
# while paused, never in a loop. Silence only. Pass an already-patched mpv tree
# for offline use; otherwise fetch and patch the pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi
if [[ -f "$source_dir/audio/out/ao_avf_watch.h" ]]; then
    { printf '#include <stdbool.h>\n#include <stdint.h>\n'
      sed -n '/^\/\/ --- avf clock watch/,/^\/\/ --- end avf interruption/p' \
        "$source_dir/audio/out/ao_avf_watch.h"; } > "$workdir/watch.inc"
    cc -std=c11 -Wall -Wextra -Werror -I"$workdir" "$root/scripts/test_ao_clock_watch.c" -o "$workdir/policy"
    "$workdir/policy"
else
    echo "no audio/out/ao_avf_watch.h: nothing looks at the clock"
fi
[[ "$(uname)" == Darwin ]] || exit 0
printf '#pragma once\n#define HAVE_AVFOUNDATION 1\n#define HAVE_COREAUDIO 1\n#define HAVE_MACOS_11_3_FEATURES 1\n#define HAVE_MACOS_12_FEATURES 1\n' \
    > "$workdir/config.h"
status=0
for output in pcm spatial; do
    xcrun --sdk macosx clang -x objective-c -std=c11 -fno-objc-arc -Wall -Wno-unused-parameter \
        -Wno-unused-function -I"$workdir" -I"$source_dir" -I"$source_dir/include" -I"$root/scripts" \
        "$root/scripts/test_ao_clock_watch_$output.m" \
        -framework AVFoundation -framework CoreAudio -framework CoreMedia -framework Foundation \
        -framework QuartzCore -o "$workdir/$output"
    "$workdir/$output" || status=1
done
exit $status
