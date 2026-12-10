#!/usr/bin/env bash
# Behavioral test for the PCM sink of ao_avfoundation, against a real
# AVSampleBufferAudioRenderer and its synchronizer, which are given silence
# (patches 0366 to 0368, 0371 and 0407): test_ao_avfoundation_pcm.m includes the patched
# audio/out/ao_avfoundation.m and drives it the way mpv's core does.
# - The renderer is asked for data only while the core has the sink playing:
#   nothing is read through a pause or (but every 10 ms) an underrun, where
#   the renderer called for nothing without a break; it is asked again at the
#   resume, takes buffers until it has enough, and sound after an underrun is
#   due as far ahead as the clock is started at a start (0366).
# - The end of the stream is told the core when the clock has reached it, not
#   when EOF was read, also across a pause; not at all when more sound came
#   first, or a stop (0367). A clock that stands still short of the end for
#   3 s with the driver's clock started is the end too, with a warning (0407).
# - Every layout is given the renderer under a standard tag, whose channels
#   are where mpv has them and are none of the "surround direct" ones;
#   5.1(side) as it is, 7.1 and 6.1 reordered, others reduced (0368).
# - A notification and a request for data that come after the output was
#   closed, or while it is being closed, touch nothing (0371; built with the
#   address sanitizer, which sees a use of the freed output).
# macOS only. Pass an already-patched mpv tree for offline use; otherwise
# fetch and patch the pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi
# The build switches of a macOS build; the test supplies the mpv functions the
# driver calls.
printf '#pragma once\n#define HAVE_AVFOUNDATION 1\n#define HAVE_COREAUDIO 1\n#define HAVE_MACOS_11_3_FEATURES 1\n#define HAVE_MACOS_12_FEATURES 1\n' \
    > "$workdir/config.h"
xcrun --sdk macosx clang -x objective-c -std=c11 -fno-objc-arc -g -fsanitize=address -Wall -Wno-unused-parameter \
    -I"$workdir" -I"$source_dir" -I"$source_dir/include" \
    "$root/scripts/test_ao_avfoundation_pcm.m" \
    -framework AVFoundation -framework AudioToolbox -framework CoreAudio -framework CoreMedia -framework Foundation \
    -o "$workdir/test"
"$workdir/test"
