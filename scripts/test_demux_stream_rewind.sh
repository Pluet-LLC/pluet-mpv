#!/usr/bin/env bash
# Compile demux_stream_rewind() from the patched demuxer (demux/demux.c, patch
# 0375) and have a stream's reader start again inside what the cache holds:
# the reader goes back to the packet up to a second before the place asked
# for, nothing of this or another stream is dropped, and what the reader "was
# given last" is the packet before, so a later refresh seek goes on from
# there. Where the cache does not reach back, is being rebuilt or is off,
# nothing changes and the caller is told. Pass an already-patched mpv tree for
# offline use; otherwise fetch and patch the pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    # 0375 sits in series.common, so any group carries it.
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv linux "$source_dir")
fi
E="$root/scripts/extract.py"
demux="$source_dir/demux/demux.c"
python3 "$E" type "$demux" "$workdir/rewind_types.inc" --name demux_queue --name demux_stream
python3 "$E" type "$demux" "$workdir/rewind_types.inc" --append --name run_packet --name demux_packet_run
python3 "$E" symbol "$demux" "$workdir/rewind_entry.inc" --fn entry_last_pos --return int64_t
python3 "$E" symbol "$demux" "$workdir/rewind_entry.inc" --append --fn entry_last_dts --return double
python3 "$E" symbol "$demux" "$workdir/rewind_entry.inc" --append --fn set_reader_head --return void
python3 "$E" range "$demux" "$workdir/rewind.inc" \
    --first 'bool demux_stream_rewind(struct demuxer *demuxer, struct sh_stream *stream,' \
    --last '// This is for demuxer implementations only. demuxer_select_track() sets the'
cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function \
    -I"$workdir" -I"$source_dir" "$root/scripts/test_demux_stream_rewind.c" -o "$workdir/test" -lm
"$workdir/test"
