#!/usr/bin/env bash
# mpv patch 0420 (the demuxer's cache file written and read outside the
# demuxer lock).
#
# Always: where each call is made in the patched demux/demux.c and
# demux/cache.c -- the cache file is written in read_packet() with the lock
# let go and never in add_packet_locked(), read in dequeue_packet() with the
# lock let go and the packet held there (0426), through positional I/O only,
# with no file written or read under the cache's own lock.
#
# With a libmpv build (MPV_CFLAGS and MPV_LIBS, as pkg-config gives them for
# one, and ffmpeg on the PATH for the test clip): the behaviour, frame by
# frame -- seeks into the cache and the end of the file, pruning, the cache
# turned off mid-file and a full storage (RLIMIT_FSIZE), the video stepped
# and every picture (screenshot-raw) the one a plain decode without a cache
# gives at that time.
#
# Pass an already-patched mpv tree for offline use; otherwise fetch and patch
# the pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi

python3 - "$source_dir" <<'PY'
import re, sys
src = sys.argv[1]
demux = open(f"{src}/demux/demux.c", encoding="utf-8").read()
cache = open(f"{src}/demux/cache.c", encoding="utf-8").read()
failures = []

def body(text, signature):
    i = text.find(signature)
    if i < 0:
        failures.append(f"cannot find {signature!r}")
        return ""
    j = text.find("\n}\n", i)
    return text[i:j]

# Written in read_packet(), between letting the lock go and taking it back.
rp = body(demux, "static bool read_packet(struct demux_internal *in)")
u = rp.find("mp_mutex_unlock(&in->lock);")
w = rp.find("demux_cache_write(")
l = rp.find("mp_mutex_lock(&in->lock);", u + 1)
if not (0 <= u < w < l):
    failures.append("read_packet() does not write the cache file with the lock let go")
if "demux_cache_write(" in body(demux, "static void add_packet_locked("):
    failures.append("add_packet_locked() still writes the cache file under the lock")

# Read in dequeue_packet() with the lock let go, and a stale read thrown away.
dq = body(demux, "static int dequeue_packet(struct demux_stream *ds")
u = dq.find("mp_mutex_unlock(&in->lock);")
r = dq.find("demux_cache_read(")
l = dq.find("mp_mutex_lock(&in->lock);", u + 1)
if not (0 <= u < r < l):
    failures.append("dequeue_packet() does not read the cache file with the lock let go")
if "reader_gen != gen" not in dq:
    failures.append("dequeue_packet() keeps a packet read while the reader's place changed")
if "ds->reader_gen++" not in body(demux, "static void ds_clear_reader_queue_state("):
    failures.append("a cleared reader does not move reader_gen")

h = dq.find("demux_cache_hold(")
if not (0 <= h < u):
    failures.append("dequeue_packet() reads a packet nothing keeps in the file")

# Positional I/O only, and never under the cache's own lock.
for call in ("lseek(", " read(", " write(", "\tread(", "\twrite("):
    if call in cache:
        failures.append(f"cache.c still uses {call.strip()} (a shared file position)")
for need in ("pwrite(", "pread("):
    if need not in cache:
        failures.append(f"cache.c lacks {need}")
for name in ("static bool file_io(", "static bool pos_io(", "int64_t demux_cache_write("):
    locked = False
    for line in body(cache, name).split("\n"):
        locked = "mp_mutex_lock(" in line or locked and "mp_mutex_unlock(" not in line
        if locked and re.search(r"(pread|pwrite|ReadFile|WriteFile|file_io|pos_io)\(", line):
            failures.append(f"{name} works on the file under the cache's lock")

for f in failures:
    print("FAIL:", f)
if failures:
    sys.exit(1)
print("structure: all passed")
PY

if [[ -z "${MPV_CFLAGS:-}${MPV_LIBS:-}" ]]; then
    echo "behaviour: skipped (no libmpv build given: MPV_CFLAGS, MPV_LIBS)"
    exit 0
fi
ffmpeg -hide_banner -loglevel error -f lavfi -i "testsrc2=s=320x180:r=25" -f lavfi -i "sine=f=440:r=48000" \
    -t 120 -c:v libx264 -preset veryfast -g 25 -pix_fmt yuv420p -c:a aac "$workdir/clip.mkv"
# shellcheck disable=SC2086
cc -std=c11 -O1 -Wall -Wno-unused-parameter $MPV_CFLAGS "$root/scripts/test_demux_cache_writer.c" \
    -o "$workdir/test" $MPV_LIBS -lm
mkdir -p "$workdir/cache"
"$workdir/test" "$workdir/clip.mkv" "$workdir/cache" 0420
