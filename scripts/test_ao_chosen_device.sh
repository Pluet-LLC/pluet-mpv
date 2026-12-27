#!/usr/bin/env bash
# On a Mac, the sound output that was chosen (--audio-device) had no effect on a
# compressed stream, and one that is not there made decoded sound silent
# (patches/mpv/pool/0446-avfoundation-the-chosen-output-device-on-a-mac.patch):
# ao_avfoundation as it is, with a second output device made for the test, which
# goes and comes back. macOS only; skips where there is no output. Pass an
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
printf '#pragma once\n#define HAVE_AVFOUNDATION 1\n#define HAVE_COREAUDIO 1\n#define HAVE_MACOS_12_FEATURES 1\n' \
    > "$workdir/config.h"
status=0
for kind in PCM COMPRESSED; do
    xcrun --sdk macosx clang -x objective-c -std=c11 -fno-objc-arc -Wall -Wno-unused-parameter \
        -Wno-unused-function -D$kind -I"$workdir" -I"$source_dir" -I"$source_dir/include" -I"$root/scripts" \
        "$root/scripts/test_ao_chosen_device.m" \
        -framework AVFoundation -framework CoreAudio -framework CoreMedia -framework Foundation \
        -o "$workdir/$kind"
    "$workdir/$kind" | tee "$workdir/said" || status=1
    # No failure, and not a pass either: CI shows this on the run's page.
    ! grep -q '^skipped' "$workdir/said" \
        || echo "::warning title=test_ao_chosen_device::skipped, nothing was checked: no second sound output here"
done
exit $status
