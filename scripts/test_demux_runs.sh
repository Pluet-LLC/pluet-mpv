#!/usr/bin/env bash
# mpv patch 0449 (packets that follow one another in the cache file are kept as
# one entry).
#
# With a libmpv build (MPV_CFLAGS and MPV_LIBS, as pkg-config gives them for
# one, and ffmpeg on the PATH for the test clips): a minute of sound of each
# kind through the cache on disk, and after exact seeks into it and where two
# cached ranges met, compared byte by byte to the same without a cache
# (test_demux_runs.c) -- decoded where the codec is lossless, else as the
# bitstream a receiver gets; and what the minute held in memory. The pictures
# are test_demux_cache_writer.sh's and test_demux_rewind.sh's to compare.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [[ -z "${MPV_CFLAGS:-}${MPV_LIBS:-}" ]]; then
    echo "skipped (no libmpv build given: MPV_CFLAGS, MPV_LIBS)"
    exit 0
fi
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
f() { ffmpeg -hide_banner -loglevel error -y "$@"; }
tone="0.3*sin(2*PI*(300+7*t)*t)"
noise="0.05*(random(0)-0.5)"
f -f lavfi -i "testsrc2=s=640x360:r=24:d=60" \
    -f lavfi -i "aevalsrc=$tone+$noise|$tone|$noise|0.1*sin(2*PI*60*t)|$noise|$noise:c=5.1:s=48000:d=60" \
    -c:v libx264 -preset veryfast -bf 3 -g 48 -x264-params open-gop=1 -b:v 2M -c:a truehd -strict -2 "$workdir/truehd.mkv"
again() { f -i "$workdir/truehd.mkv" -c:v copy "$@"; }
again -c:a ac3 -b:a 640k "$workdir/ac3.mkv"
again -c:a eac3 -b:a 768k "$workdir/eac3.mkv"
again -c:a dca -strict -2 -b:a 1509k "$workdir/dts.mkv"
again -c:a flac "$workdir/flac.mkv"
# shellcheck disable=SC2086
cc -std=c11 -O1 -Wall $MPV_CFLAGS "$root/scripts/test_demux_runs.c" -o "$workdir/test" $MPV_LIBS -lm -lpthread
mkdir "$workdir/cache"
failed=0
run() { echo "$1 $2"; "$workdir/test" "$workdir/$1" "$workdir/cache" "$2" 1200 "${@:3}" || failed=1; }
# (A minute of TrueHD's 1200 packets a second was 20 MiB with an entry each.)
run truehd.mkv - 2048
run truehd.mkv truehd 2048 whole
run flac.mkv - 2048
run ac3.mkv ac3 512
run eac3.mkv eac3 512
run dts.mkv dts 512
[[ $failed == 0 ]] && echo "ALL PASSED" || { echo "SOME FAILED"; exit 1; }
