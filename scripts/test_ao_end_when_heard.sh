#!/usr/bin/env bash
# The core's side of an output that says itself when the end of the stream
# was heard (ao->ends_when_heard, patch 0367): ao_read_data_locked(),
# ao_stop_streaming_tail(), ao_finish_streaming(), ao_start() and
# ao_set_paused() of audio/out/buffer.c compiled VERBATIM. The output stays
# "playing" after it read EOF, until the driver says it was heard; a pause in
# between goes to the driver's set_pause(), and so does the resume unless
# there is new sound, which starts the driver; an output without the flag
# ends at the read, as ever. Plain C. Pass an already-patched mpv tree for
# offline use.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi
E="$root/scripts/extract.py"
b="$source_dir/audio/out/buffer.c"
python3 "$E" symbol "$b" "$workdir/end_when_heard.inc" --fn ao_read_data_locked --return int
python3 "$E" symbol "$b" "$workdir/end_when_heard.inc" --append --fn ao_stop_streaming_tail --return void
python3 "$E" symbol "$b" "$workdir/end_when_heard.inc" --append --fn ao_finish_streaming --return void
python3 "$E" symbol "$b" "$workdir/end_when_heard.inc" --append --fn ao_start --return void
python3 "$E" symbol "$b" "$workdir/end_when_heard.inc" --append --fn ao_set_paused --return void
cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -pthread \
    -I"$workdir" -o "$workdir/test" "$root/scripts/test_ao_end_when_heard.c"
"$workdir/test"
