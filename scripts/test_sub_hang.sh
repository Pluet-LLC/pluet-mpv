#!/usr/bin/env bash
# --sub-hang (patch 0450): hang_under() of sub/osd.c and what it measures with,
# compiled VERBATIM from the final series, put the primary subtitle under the
# secondary one's lines: with room for them before they come and after they
# went, never off the screen, and its change id says so. Pass an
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

cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -I"$workdir" \
    -o "$workdir/test" "$root/scripts/test_sub_hang.c" -lm
"$workdir/test"
