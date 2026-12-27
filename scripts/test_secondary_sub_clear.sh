#!/usr/bin/env bash
# --secondary-sub-keep-clear (patch 0447): part_box(), sub_box(), clear_of()
# and keep_clear() of sub/osd.c, compiled VERBATIM from the final series, move a
# secondary subtitle off the primary one: whole lines, up or down, never off
# the screen, and its change id says so. Pass an already-patched mpv tree for
# offline use; otherwise fetch and patch the pinned source.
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
python3 "$E" symbol "$osd" "$workdir/clear.inc" --fn ink_row --return bool
python3 "$E" symbol "$osd" "$workdir/clear.inc" --append --fn part_box --return bool
python3 "$E" symbol "$osd" "$workdir/clear.inc" --append --fn sub_box --return bool
python3 "$E" symbol "$osd" "$workdir/clear.inc" --append --fn clear_of --return int
python3 "$E" symbol "$osd" "$workdir/clear.inc" --append --fn keep_clear --return void

cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -I"$workdir" \
    -o "$workdir/test" "$root/scripts/test_secondary_sub_clear.c" -lm
"$workdir/test"
