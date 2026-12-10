#!/usr/bin/env bash
# Compile, from player/audio.c, --ao-hold's part of
# reinit_audio_filters_and_output() (patch 0377) and reload_audio_output()
# with the place its sound is read again from (audio_reread_pts(), patch
# 0376):
# - while the option is set no output is opened, the chain says so once
#   (ao-held), and clearing it lets the output open, once;
# - a reload flushes the decoder and has the stream read again from the
#   picture that is shown when nothing has played yet, from where playback is
#   otherwise, and without an open output it does nothing.
# Pass an already-patched mpv tree for offline use; otherwise fetch and patch
# the pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    # 0376 and 0377 sit in series.common, so any group carries them.
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv linux "$source_dir")
fi
E="$root/scripts/extract.py"
audio="$source_dir/player/audio.c"
python3 "$E" region "$audio" "$workdir/ao_hold.inc" --start 'ao hold'
python3 "$E" symbol "$audio" "$workdir/ao_reload.inc" --fn audio_reread_pts --return double
python3 "$E" range "$audio" "$workdir/ao_reload.inc" --append \
    --first 'void reload_audio_output(struct MPContext *mpctx)' \
    --last '// --- audio updates'
cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function \
    -I"$workdir" "$root/scripts/test_ao_hold.c" -o "$workdir/test"
"$workdir/test"
