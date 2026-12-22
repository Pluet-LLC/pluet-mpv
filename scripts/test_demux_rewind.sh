#!/usr/bin/env bash
# mpv patch 0426 (the cache file's space is used again, within a limit).
#
# With a libmpv build (MPV_CFLAGS and MPV_LIBS, as pkg-config gives them for
# one, and ffmpeg on the PATH for the test clip): a channel through a pipe,
# made seekable by its cache on disk alone, stepped frame by frame with every
# picture compared to a plain decode's (test_demux_rewind.c) -- the file goes
# round within its limit, seeks back into what is kept, seeks past either end,
# a long pause, a storage that gets full and one with no room at all.
#
#   test_demux_rewind.sh [soak]    soak: an hour of a channel too, and what it
#                                  took on the storage and in memory
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [[ -z "${MPV_CFLAGS:-}${MPV_LIBS:-}" ]]; then
    echo "skipped (no libmpv build given: MPV_CFLAGS, MPV_LIBS)"
    exit 0
fi
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
ffmpeg -hide_banner -loglevel error -f lavfi -i "testsrc2=s=640x360:r=25" -f lavfi -i "sine=f=440:r=48000" \
    -t 100 -c:v libx264 -preset ultrafast -b:v 2500k -minrate 2500k -maxrate 2500k -bufsize 2500k \
    -g 25 -pix_fmt yuv420p -c:a aac -f mpegts "$workdir/clip.ts"
# shellcheck disable=SC2086
cc -std=c11 -O1 -Wall $MPV_CFLAGS "$root/scripts/test_demux_rewind.c" -o "$workdir/test" $MPV_LIBS -lm -lpthread
mkdir "$workdir/cache"
"$workdir/test" "$workdir/clip.ts" "$workdir/cache"
if [[ "${1:-}" == soak ]]; then
    ffmpeg -hide_banner -loglevel error -stream_loop 35 -i "$workdir/clip.ts" -c copy -f mpegts - |
        "$workdir/test" - "$workdir/cache" soak
fi
