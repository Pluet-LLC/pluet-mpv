#!/usr/bin/env bash
# The end of a file is no failed read (mpv 0430, stream/stream_lavf.c).
#
# With a libmpv build (MPV_CFLAGS and MPV_LIBS, as pkg-config gives them for
# one, and ffmpeg on the PATH): a song over http read to its end through one
# connection, then a seek back to its start: the server must get one request
# for it, not two on two connections. Without one, the rule itself, compiled
# out of the patched tree.
# Usage: test_http_end_seek.sh [patched-mpv]
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
server=
trap '[ -n "$server" ] && kill "$server" 2>/dev/null; rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv linux "$source_dir")
fi
python3 "$root/scripts/extract.py" symbol "$source_dir/stream/stream_lavf.c" "$workdir/rule.inc" --fn read_fell_short
cat > "$workdir/rule.c" <<'C'
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#define AVERROR_EOF (-541478725)
#include "rule.inc"
int main(void)
{
    int bad = read_fell_short(100, 100, AVERROR_EOF) + read_fell_short(100, 100, 0) +
              read_fell_short(5, -1, AVERROR_EOF) + read_fell_short(5, -38, 0) +
              !read_fell_short(99, 100, AVERROR_EOF) + !read_fell_short(0, 100, -5) +
              !read_fell_short(5, -1, -5);
    printf("the end of a file is no failed read: %s\n", bad ? "FAILED" : "passed");
    return bad != 0;
}
C
cc -std=c11 -Wall -Werror -I"$workdir" "$workdir/rule.c" -o "$workdir/rule"
"$workdir/rule"
if [[ -z "${MPV_CFLAGS:-}${MPV_LIBS:-}" ]]; then
    echo "over http: skipped (no libmpv build given: MPV_CFLAGS, MPV_LIBS)"
    exit 0
fi
ffmpeg -hide_banner -loglevel error -f lavfi -i "sine=f=440:r=44100" -t 60 -c:a pcm_s16le "$workdir/song.wav"
cat > "$workdir/server.py" <<'PY'
import re, sys, threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
data = open(sys.argv[1], "rb").read()
class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    conns = 0
    def setup(self):
        super().setup(); H.conns += 1; self.conn = H.conns
    def log_message(self, *a): pass
    def do_GET(self):
        m = re.match(r"bytes=(\d+)-(\d*)", self.headers.get("Range", "bytes=0-"))
        a = int(m[1]); b = int(m[2]) if m[2] else len(data) - 1
        with open(sys.argv[2], "a") as log: log.write(f"{self.conn} {a}\n")
        if a >= len(data):
            self.send_response(416); self.send_header("Content-Range", f"bytes */{len(data)}")
            self.send_header("Content-Length", "0"); self.end_headers(); return
        self.send_response(206)
        self.send_header("Content-Range", f"bytes {a}-{b}/{len(data)}")
        self.send_header("Content-Length", str(b - a + 1)); self.send_header("Accept-Ranges", "bytes")
        self.end_headers(); self.wfile.write(data[a:b + 1])
s = ThreadingHTTPServer(("127.0.0.1", 0), H)
print(s.server_port, flush=True); s.serve_forever()
PY
python3 -I "$workdir/server.py" "$workdir/song.wav" "$workdir/log" > "$workdir/port" 2>/dev/null &
server=$!
for _ in $(seq 1 50); do [ -s "$workdir/port" ] && break; sleep 0.1; done
cat > "$workdir/play.c" <<'C'
#include <mpv/client.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
static mpv_handle *h;
static double pos(void) { double v = -1; mpv_get_property(h, "demuxer-cache-time", MPV_FORMAT_DOUBLE, &v); return v; }
static void pump(double s) { for (int n = 0; n < s * 20; n++) mpv_wait_event(h, 0.05); }
int main(int argc, char **argv)
{
    h = mpv_create();
    const char *o[][2] = {{"ao", "null"}, {"vo", "null"}, {"pause", "yes"}, {"keep-open", "yes"},
        // Read to the end, nothing kept of it: a seek goes to the server.
        {"cache", "no"}, {"demuxer-readahead-secs", "100"}, {"demuxer-max-back-bytes", "0"},
        {"stream-buffer-size", "4096"}, {"stream-http-connections", "1"}, {"stream-network-retry", "20"}};
    for (unsigned n = 0; n < sizeof(o) / sizeof(o[0]); n++) mpv_set_option_string(h, o[n][0], o[n][1]);
    if (mpv_initialize(h) < 0) return 2;
    mpv_command(h, (const char *[]){"loadfile", argv[1], NULL});
    for (int n = 0; n < 200 && pos() < 59; n++) pump(0.05);
    pump(0.5);
    mpv_command(h, (const char *[]){"seek", "50", "absolute", NULL}); pump(1);
    FILE *f = fopen(argv[2], "a"); fputs("back\n", f); fclose(f);
    mpv_command(h, (const char *[]){"seek", "1", "absolute", NULL}); pump(1.5);
    mpv_terminate_destroy(h);
    return 0;
}
C
# shellcheck disable=SC2086
cc $MPV_CFLAGS "$workdir/play.c" -o "$workdir/play" $MPV_LIBS
"$workdir/play" "http://127.0.0.1:$(cat "$workdir/port")/song.wav" "$workdir/log"
echo "requests (connection, place):"; sed 's/^/  /' "$workdir/log"
twice=$(grep -v back "$workdir/log" | awk '$2 >= 1000 {print $2}' | sort | uniq -d | grep -vx "$(awk 'NF == 2 {print $2}' "$workdir/log" | sort -n | tail -1)" || true)
[ -z "$twice" ] || { echo "a seek back from the end asked twice for the same place:" $twice; exit 1; }
echo "a seek back from the end asks once"
