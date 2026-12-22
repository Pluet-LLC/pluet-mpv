#!/usr/bin/env bash
# Compile the unbuffered read and seek of the patched stream layer
# (stream/stream.c, patch 0383). Checks that a
# network stream's seek that fails is asked once more, that one that fails for
# good (short of the size, not cancelled) marks the stream failed
# (stream->io_failed, which the player ends the file on) and gives the end of
# the data instead of what is at the old place until a seek works, that a
# read that gives nothing short of the size marks it too and a later read
# clears it, and that the end of the data, a cancelled request and a stream
# that is not a network one are as before. And that a seek back to where the
# stream stands after one that failed (0410: the caller can do without the
# place it asked for) ends the failure, and reading goes on. Pass an already-patched mpv tree
# for offline use; otherwise fetch and patch the pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    # 0383 sits in series.common, so any group carries it.
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv linux "$source_dir")
fi
: > "$workdir/stream_failed.inc"
# 0415 (series.common, where 0318's reader is): a read that failed is asked
# again while playback has packets ahead.
again=""
if grep -q '^static int stream_read_again' "$source_dir/stream/stream.c"; then
    again="stream_read_again:int"
fi
for f in stream_gave_up:bool stream_seek_stands:void $again stream_read_unbuffered:int stream_seek_unbuffered:bool \
    stream_seek:bool; do
    python3 "$root/scripts/extract.py" symbol "$source_dir/stream/stream.c" "$workdir/stream_failed.inc" \
        --append --fn "${f%%:*}" --return "${f##*:}"
done
cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function \
    ${again:+-DREAD_AGAIN} -I"$workdir" "$root/scripts/test_stream_failed.c" -o "$workdir/test"
"$workdir/test"
