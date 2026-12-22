#!/usr/bin/env bash
# HLS keeps its connections when the player hands FFmpeg an I/O context of its
# own for the playlist, as mpv does (FFmpeg patch 0418): 8.0.2 and later turn
# connection reuse and the next segment's early request off then, a connection
# (over TLS a handshake) for every segment. The patched FFmpeg's hls demuxer
# reads 12 segments from a loopback server that counts connections: as few as
# when FFmpeg opens everything itself; and a player whose io_open opens every
# address itself still gets every frame.
# Pass an already patched FFmpeg tree for offline use.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg apple "$source_dir")
fi
source_dir="$(cd "$source_dir" && pwd)"
build="$workdir/build"
mkdir -p "$build"
(cd "$build" && "$source_dir/configure" --disable-everything --disable-programs --disable-doc \
    --disable-autodetect --disable-asm --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample \
    --enable-parser=aac --enable-protocol=file,http,tcp --enable-demuxer=hls,aac >"$workdir/configure.log" 2>&1) \
    || { cat "$workdir/configure.log"; exit 1; }
make -C "$build" -j4 libavformat/libavformat.a libavcodec/libavcodec.a \
    libavutil/libavutil.a >"$workdir/make.log" 2>&1 || { tail -50 "$workdir/make.log"; exit 1; }
cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -I"$build" -I"$source_dir" -o "$workdir/test" \
    "$root/scripts/test_hls_connections.c" \
    "$build/libavformat/libavformat.a" "$build/libavcodec/libavcodec.a" "$build/libavutil/libavutil.a" -lm -lpthread
python3 - "$workdir/test" <<'PY'
import subprocess, sys, threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
SEGMENTS, FRAMES = 12, 90
# ADTS frames of 200 bytes, 48 kHz stereo.
def frame(n):
    size = 200
    return bytes([0xFF, 0xF1, 0x4C, 0x80 | size >> 11, size >> 3 & 255, (size & 7) << 5 | 0x1F, 0xFC]) + bytes([n & 0x7F]) * (size - 7)
segment = b"".join(frame(n) for n in range(FRAMES))
playlist = "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n#EXT-X-MEDIA-SEQUENCE:0\n" + "".join(
    f"#EXTINF:1.92,\n{n}.aac\n" for n in range(SEGMENTS)) + "#EXT-X-ENDLIST\n"
connections = set()
class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def do_GET(self):
        connections.add(self.client_address)
        body = playlist.encode() if self.path.endswith("m3u8") else segment
        self.send_response(200)
        self.send_header("Content-Type", "application/vnd.apple.mpegurl" if self.path.endswith("m3u8") else "audio/aac")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except OSError:
            pass
    def log_message(self, *a): pass
server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
failed = False
used = {}
for how in ("ffmpeg", "wrapped", "own"):
    connections.clear()
    r = subprocess.run([sys.argv[1], f"http://127.0.0.1:{server.server_port}/a.m3u8", how], capture_output=True, text=True, timeout=60)
    used[how] = len(connections)
    frames = int(r.stdout.strip() or 0)
    print(f"{how}: {frames} frames, {used[how]} connections")
    if r.returncode or frames != SEGMENTS * FRAMES:
        print("FAIL: every frame is read", r.stderr[-500:]); failed = True
if used["ffmpeg"] > 4 or used["wrapped"] > used["ffmpeg"] + 1:
    print("FAIL: the connections are kept with the playlist through the player's own I/O"); failed = True
sys.exit(failed)
PY
echo "hls connections: passed"
