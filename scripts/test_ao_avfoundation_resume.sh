#!/usr/bin/env bash
# Behavioral test for the PCM sink of ao_avfoundation at a start, a resume and
# a change of the output
# (patches/mpv/pool/0364-avfoundation-start-the-clock-ahead-at-a-start-and-a-resume.patch):
# test_ao_avfoundation_resume.m includes the patched audio/out/ao_avfoundation.m
# and drives it the way mpv's core does, against a real
# AVSampleBufferAudioRenderer and its synchronizer, which are given silence.
# The clock starts a known time ahead and stands until then, the first sound
# is stamped at the time it starts with, the core is told when the held sound
# ends, a start no stop came before follows what the renderer holds, and the
# two notifications of one change of the output are one break. macOS only.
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
# The build switches of a macOS build; the test supplies the mpv functions the
# driver calls.
printf '#pragma once\n#define HAVE_AVFOUNDATION 1\n#define HAVE_COREAUDIO 1\n#define HAVE_MACOS_11_3_FEATURES 1\n#define HAVE_MACOS_12_FEATURES 1\n' \
    > "$workdir/config.h"
xcrun --sdk macosx clang -x objective-c -std=c11 -fno-objc-arc -Wall -Wno-unused-parameter \
    -I"$workdir" -I"$source_dir" -I"$source_dir/include" \
    "$root/scripts/test_ao_avfoundation_resume.m" \
    -framework AVFoundation -framework CoreAudio -framework CoreMedia -framework Foundation \
    -o "$workdir/test"
"$workdir/test"
