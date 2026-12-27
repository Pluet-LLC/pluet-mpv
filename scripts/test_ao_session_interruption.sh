#!/usr/bin/env bash
# An audio session interruption whose end the system does not tell switched
# every check of the compressed stream's playhead off for as long as nobody
# paused (patches/mpv/pool/0444-avfoundation-an-interruption-without-an-end.patch):
# the session is asked for again, and once given the player goes on and is
# looked after again; not while paused. ao_avfoundation's AVPlayer sink as it
# is, on a fake clock. How often is asked: test_ao_clock_watch.sh. macOS only.
# Pass an already-patched mpv tree for offline use; otherwise fetch and patch
# the pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi
printf '#pragma once\n#define HAVE_AVFOUNDATION 1\n#define HAVE_COREAUDIO 1\n#define HAVE_MACOS_12_FEATURES 1\n' \
    > "$workdir/config.h"
xcrun --sdk macosx clang -x objective-c -std=c11 -fno-objc-arc -Wall -Wno-unused-parameter \
    -Wno-unused-function -I"$workdir" -I"$source_dir" -I"$source_dir/include" -I"$root/scripts" \
    "$root/scripts/test_ao_session_interruption.m" \
    -framework AVFoundation -framework CoreAudio -framework CoreMedia -framework Foundation \
    -o "$workdir/test"
"$workdir/test"
