#!/usr/bin/env bash
# A DVD's title ends when its picture does (mpv 0440), not when the reader is
# through it: an image over http whose last ten seconds are all read ahead (the
# audio output holds them, as one that is sent Dolby Digital as it is does)
# plays to its last frame, from the start and after skips near its end; a skip
# back from there stays in the film (also the first one after playing straight
# through, with the buffers and the seeks an app uses: ten seconds, to the
# start, twice, paused, by chapter, after a skip past the end, after the end;
# on an image from a server, a local one and a folder), another sound track doesn't hold it up; then the disc's next title plays, or the
# file ends, once, also where the disc goes on to its menu.
#
# Needs a libmpv build with DVD support (MPV_CFLAGS and MPV_LIBS, as pkg-config
# gives them for one), and on the PATH ffmpeg, dvdauthor and one of
# genisoimage, mkisofs, xorriso, hdiutil. The discs are made here.
# Usage: test_disc_end.sh [case ...]   (full near tail sound next menu, and
#        skip-back|far|twice|paused|chapter|beyond|replay|title|disk|nocache[@one|@local|@folder|@next|@menu])
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [[ -z "${MPV_CFLAGS:-}${MPV_LIBS:-}" ]]; then
    echo "test_disc_end.sh needs a libmpv build: MPV_CFLAGS, MPV_LIBS" >&2
    exit 2
fi
workdir="$(mktemp -d)"
server=
trap '[ -n "$server" ] && kill "$server" 2>/dev/null; rm -rf "$workdir"' EXIT
cases=("$@")
[ ${#cases[@]} -gt 0 ] || cases=(full near tail sound next menu
    skip-{back,far,twice,paused,beyond,replay,title,disk,nocache}@one skip-{back,replay}@{local,folder}
    skip-{back,chapter,replay,title} skip-{back,replay}@menu skip-back@next)
film=16
export VIDEO_FORMAT=NTSC
part() { # <name> <seconds> <picture>
    ffmpeg -hide_banner -loglevel error -f lavfi -i "$3=size=352x240:rate=30000/1001" \
        -f lavfi -i "sine=f=440:r=48000" -f lavfi -i "sine=f=660:r=48000" \
        -map 0 -map 1 -map 2 -t "$2" -target ntsc-dvd -s 352x240 -b:v 600k \
        -c:a ac3 -ac 2 -b:a 192k -g 15 "$workdir/$1.mpg"
}
part film $film testsrc
part extra 6 smptebars
disc() { # <name> <what the film's end does> [the film's chapters]
    cat > "$workdir/$1.xml" <<X
<dvdauthor dest="$workdir/$1"><vmgm><menus><video format="ntsc"/><audio format="ac3"/>
<pgc><vob file="$workdir/extra.mpg"/><post>jump vmgm menu 1;</post></pgc></menus></vmgm>
<titleset><titles><video format="ntsc" aspect="4:3"/>
<audio format="ac3" lang="en"/><audio format="ac3" lang="fr"/>
<pgc><vob file="$workdir/film.mpg" chapters="${3-0,0:06,0:12}"/><post>$2</post></pgc>
<pgc><vob file="$workdir/extra.mpg"/><post>exit;</post></pgc></titles></titleset></dvdauthor>
X
    dvdauthor -x "$workdir/$1.xml" > "$workdir/$1.log" 2>&1 || { cat "$workdir/$1.log"; exit 1; }
    mkdir -p "$workdir/$1/AUDIO_TS"
    if command -v genisoimage >/dev/null; then
        genisoimage -quiet -dvd-video -udf -o "$workdir/$1.iso" "$workdir/$1"
    elif command -v mkisofs >/dev/null; then
        mkisofs -quiet -dvd-video -udf -o "$workdir/$1.iso" "$workdir/$1"
    elif command -v xorriso >/dev/null; then
        xorriso -as mkisofs -quiet -o "$workdir/$1.iso" "$workdir/$1"
    else
        hdiutil makehybrid -quiet -iso -udf -o "$workdir/$1.iso" "$workdir/$1"
    fi
}
disc end "exit;"
# A film of one chapter, as home-made discs have them: a disc started over for a
# seek can then stand exactly where it stopped.
disc one "exit;" 0
disc next "jump title 2;"
disc menu "call vmgm menu 1;"
cat > "$workdir/server.py" <<'PY'
import os, re, sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def do_GET(self):
        path = os.path.join(sys.argv[1], os.path.basename(self.path))
        size = os.path.getsize(path)
        m = re.match(r"bytes=(\d+)-(\d*)", self.headers.get("Range", "bytes=0-"))
        a = int(m[1]); b = min(int(m[2]) if m[2] else size - 1, size - 1)
        if a >= size:
            self.send_response(416); self.send_header("Content-Range", f"bytes */{size}")
            self.send_header("Content-Length", "0"); self.end_headers(); return
        self.send_response(206)
        self.send_header("Content-Range", f"bytes {a}-{b}/{size}")
        self.send_header("Content-Length", str(b - a + 1)); self.send_header("Accept-Ranges", "bytes")
        self.end_headers()
        with open(path, "rb") as f:
            f.seek(a); left = b - a + 1
            while left:
                d = f.read(min(65536, left)); left -= len(d); self.wfile.write(d)
class S(ThreadingHTTPServer):
    daemon_threads = True
    def handle_error(self, *a): pass
s = S(("127.0.0.1", 0), H)
print(s.server_port, flush=True); s.serve_forever()
PY
python3 -I "$workdir/server.py" "$workdir" > "$workdir/port" 2>/dev/null &
server=$!
for _ in $(seq 1 50); do [ -s "$workdir/port" ] && break; sleep 0.1; done
# shellcheck disable=SC2086
cc -std=gnu11 -Wall ${MPV_CFLAGS:-} "$here/test_disc_end.c" -o "$workdir/disc_end" ${MPV_LIBS:-} -lm
url="http://127.0.0.1:$(cat "$workdir/port")"
run() { # <case>
    local c=${1%@*} at="disc://$url/end.iso"
    case "$1" in
        next | menu) at="disc://$url/$1.iso" ;;
        *@one | *@next | *@menu) at="disc://$url/${1#*@}.iso" ;;
        *@local) at="$workdir/one.iso" ;;
        *@folder) at="dvd://longest/$workdir/one" ;;
    esac
    mkdir -p "$workdir/$1.cache"
    DISC_END_DIR="$workdir/$1.cache" DISC_END_LOG="$workdir/$1.mpv" "$workdir/disc_end" "$at" $film "$c" > "$workdir/$1.out" 2>&1
}
# Four at a time: each plays in real time.
failed=0
for ((n = 0; n < ${#cases[@]}; n += 4)); do
    pids=()
    for c in "${cases[@]:n:4}"; do run "$c" & pids+=("$!"); done
    k=0
    for c in "${cases[@]:n:4}"; do
        ok=1
        wait "${pids[k]}" || ok=0
        k=$((k + 1))
        echo "== $c"
        grep -v "^libdvd" "$workdir/$c.out" || true
        if [ $ok = 0 ]; then
            failed=1
            grep -E "disc|dvdnav|End|seek" "$workdir/$c.mpv" | tail -40 || true
        fi
    done
done
[ $failed = 0 ] && echo "disc end: passed" || { echo "disc end: FAILED"; exit 1; }
