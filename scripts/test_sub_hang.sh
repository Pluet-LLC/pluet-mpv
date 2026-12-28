#!/usr/bin/env bash
# --sub-hang (patch 0450): hang_under() of sub/osd.c and what it measures with,
# compiled VERBATIM from the final series, put the primary subtitle under the
# secondary one's lines: with room for them before they come and after they
# went, never off the screen, and its change id says so. And hung_lines() of
# sub/sd_ass.c: how many lines the secondary one's next texts have, laid out on
# another thread while a frame never waits, whatever is read again, later or
# at another time; and hang_rows(), which counts them by what is drawn. Pass an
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

E="$root/scripts/extract.py"
osd="$source_dir/sub/osd.c"
python3 "$E" symbol "$osd" "$workdir/hang.inc" --fn ink_row --return bool
python3 "$E" symbol "$osd" "$workdir/hang.inc" --append --fn part_box --return bool
python3 "$E" symbol "$osd" "$workdir/hang.inc" --append --fn sub_box --return bool
python3 "$E" symbol "$osd" "$workdir/hang.inc" --append --fn hang_under --return bool

sd="$source_dir/sub/sd_ass.c"
python3 "$E" type "$sd" "$workdir/meter.h" --name hang_meter
python3 "$E" define "$sd" "$workdir/hang.inc" --append --name HANG_AHEAD --name HANG_EVENTS
python3 "$E" symbol "$sd" "$workdir/hang.inc" --append --fn hang_tags --return void
python3 "$E" symbol "$sd" "$workdir/hang.inc" --append --fn hung_lines --return int
python3 "$E" symbol "$sd" "$workdir/hang.inc" --append --fn hang_rows --return int

cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -I"$workdir" \
    -o "$workdir/test" "$root/scripts/test_sub_hang.c" -lm
"$workdir/test"
