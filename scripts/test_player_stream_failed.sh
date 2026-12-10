#!/usr/bin/env bash
# Compile handle_eof() from the patched player (player/playloop.c, patch 0383)
# and check what the end of the data means once the file's stream has given
# up on a read or a seek (stream->io_failed, test_stream_failed.sh): playback
# ends as failed (end-file with reason "error"), also while paused on a
# picture or with --keep-open, where it used to end as if the
# file were over or stay "seeking" on the old picture; a stream that did not
# fail ends as before. Pass an already-patched mpv tree for offline use;
# otherwise fetch and patch the pinned source.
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
python3 "$root/scripts/extract.py" symbol "$source_dir/player/playloop.c" "$workdir/handle_eof.inc" \
    --fn handle_eof --return void
cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function \
    -I"$workdir" "$root/scripts/test_player_stream_failed.c" -o "$workdir/test"
"$workdir/test"
