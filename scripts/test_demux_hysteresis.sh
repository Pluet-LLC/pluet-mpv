#!/usr/bin/env bash
# Compile, from dequeue_packet() in the patched demuxer (demux/demux.c), the
# decision to leave the demuxer thread asleep while the hysteresis holds
# (patch 0213) and check that both limits end it: --demuxer-hysteresis-secs
# for the stream a packet is taken from, and --demuxer-hysteresis-bytes for
# what all streams have queued ahead (patch 0382; with the bytes alone the
# thread was never woken). Pass an already-patched mpv tree for offline use;
# otherwise fetch and patch the pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    # 0213 and 0382 sit in series.common, so any group carries them.
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv linux "$source_dir")
fi
python3 "$root/scripts/extract.py" range "$source_dir/demux/demux.c" "$workdir/hyst_holds.inc" \
    --first '    bool hyst_holds = in->hyst_active && ds->eager && ds->reader_head &&' \
    --last '    if (!in->reading && !in->eof && !hyst_holds) {'
cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function \
    -I"$workdir" "$root/scripts/test_demux_hysteresis.c" -o "$workdir/test"
"$workdir/test"
