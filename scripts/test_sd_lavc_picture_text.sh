#!/usr/bin/env bash
# Picture subtitles read as text (sub/sd_lavc.c, patch 0321): the app's
# function is never called, and no picture hashed, from decode() (the
# playloop, under dec_sub's lock); get_bitmaps (the render, lock released)
# hands every decoded picture over once, oldest first; and the function and
# its context are read from the options at each call, so a function the app
# cleared or replaced is never called again. Compiles decode(), the picture
# text helpers, read_pictures() and control() VERBATIM from the patched tree
# against stand-ins for libavcodec, the bitmap reader and the text renderer,
# with mpv's own talloc. Pass an already-patched mpv tree for offline use;
# otherwise fetch and patch the pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    # 0321 sits in series.apple.
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi
E="$root/scripts/extract.py"
lavc="$source_dir/sub/sd_lavc.c"
types="$workdir/sd_lavc_types.inc"
python3 "$E" define "$lavc" "$types" --name MAX_QUEUE --name QUEUE_PLAIN --name QUEUE_TEXT
python3 "$E" range "$lavc" "$types" --append \
    --first 'typedef int (*sub_picture_text_fn)' --last 'char *text, int text_size);' --last-inclusive
python3 "$E" type "$lavc" "$types" --append --name sub --name seekpoint --name sd_lavc_priv
inc="$workdir/sd_lavc_text.inc"
python3 "$E" symbol "$lavc" "$inc" --fn picture_codec --return bool
python3 "$E" symbol "$lavc" "$inc" --append --fn clear_sub --fn alloc_sub \
    --fn text_forget --fn text_set --return void
python3 "$E" symbol "$lavc" "$inc" --append --fn hash_pixels --return uint64_t
python3 "$E" symbol "$lavc" "$inc" --append --fn picture_ready --fn read_pictures \
    --fn decode --return void
python3 "$E" symbol "$lavc" "$inc" --append --fn control --return int
# get_bitmaps is too entangled to compile here (packer, scaling, sub_bitmaps):
# check that it hands pictures over before it picks the one to draw.
python3 "$E" symbol "$lavc" "$workdir/get_bitmaps.c" --fn get_bitmaps --return 'struct sub_bitmaps *'
python3 - "$workdir/get_bitmaps.c" <<'EOF'
import sys
body = open(sys.argv[1]).read()
r, g = body.find("read_pictures(sd);"), body.find("get_current(priv, pts)")
if r < 0 or g < 0 or r > g:
    sys.exit("FAIL: get_bitmaps must call read_pictures(sd) before get_current()")
EOF
: > "$workdir/config.h"
ta=("$source_dir/ta/ta.c" "$source_dir/ta/ta_utils.c" "$source_dir/ta/ta_talloc.c")
# mpv builds its own sources with -Wno-switch and without -Wsign-compare.
cc -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare -Wno-switch -Wno-unused-function \
    -I"$workdir" -I"$source_dir" "$root/scripts/test_sd_lavc_picture_text.c" "${ta[@]}" \
    -o "$workdir/test" -lm
"$workdir/test"
