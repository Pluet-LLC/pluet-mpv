#!/usr/bin/env bash
# Build the patched FFmpeg's http(s), tls (OpenSSL), hls and dash for the host
# and open resources over loopback HTTPS servers with tls_verify on and a test
# root as the CA file:
#   - patch 0390: a server reached by its IP address is accepted only if its
#     certificate names that address (IP subjectAltName);
#   - patches 0043 and 0391: the segments an HLS playlist or a DASH manifest
#     leads to are checked as the playlist itself was, both when libavformat
#     opens the playlist and when a caller reads it through its own
#     AVIOContext and passes the options to the demuxer (mpv's way).
# Needs openssl (the command and the library, found by pkg-config), libxml2
# and python3. Pass an already patched FFmpeg tree for offline use, otherwise
# the pinned Android source is fetched (no SecTrust fallback, so the result
# depends on nothing in the host's trust store).
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
server_pid=""
cleanup() {
    [[ -n "$server_pid" ]] && kill "$server_pid" 2>/dev/null || true
    rm -rf "$workdir"
}
trap cleanup EXIT

if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg android "$source_dir")
fi
source_dir="$(cd "$source_dir" && pwd)"

if [[ -z "${PKG_CONFIG_PATH:-}" ]] && command -v brew >/dev/null 2>&1; then
    for formula in openssl@3 openssl libxml2; do
        prefix="$(brew --prefix "$formula" 2>/dev/null || true)"
        [[ -d "$prefix/lib/pkgconfig" ]] && PKG_CONFIG_PATH="$prefix/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
    done
    export PKG_CONFIG_PATH
fi

build="$workdir/build"
mkdir -p "$build"
(cd "$build" && "$source_dir/configure" --disable-everything --disable-doc --disable-asm \
    --disable-autodetect --disable-avdevice --disable-avfilter --disable-swscale \
    --disable-swresample --disable-ffmpeg --disable-ffplay --enable-ffprobe \
    --enable-openssl --enable-libxml2 \
    --enable-protocol=file,http,https,tcp,tls,udp,crypto \
    --enable-demuxer=hls,dash,mpegts,mov >"$workdir/configure.log" 2>&1) \
    || { tail -30 "$workdir/configure.log"; exit 1; }
make -C "$build" -j4 ffprobe >"$workdir/make.log" 2>&1 || { tail -50 "$workdir/make.log"; exit 1; }
probe="$build/ffprobe"

# A test root, another root, and leaf certificates for localhost.
pki="$workdir/pki"
mkdir -p "$pki"
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$pki/ca.key" -out "$pki/ca.pem" \
    -days 30 -subj "/CN=Test Root" >/dev/null 2>&1
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$pki/other.key" -out "$pki/other.pem" \
    -days 30 -subj "/CN=Other Root" >/dev/null 2>&1
leaf() { # leaf <name> <subjectAltName> <signing root>
    openssl req -newkey rsa:2048 -nodes -keyout "$pki/$1.key" -out "$pki/$1.csr" \
        -subj "/CN=$1" >/dev/null 2>&1
    printf 'subjectAltName=%s\nbasicConstraints=CA:FALSE\nextendedKeyUsage=serverAuth\n' "$2" >"$pki/$1.ext"
    openssl x509 -req -in "$pki/$1.csr" -CA "$pki/$3.pem" -CAkey "$pki/$3.key" -CAcreateserial \
        -out "$pki/$1.pem" -days 30 -extfile "$pki/$1.ext" >/dev/null 2>&1
}
leaf good "DNS:localhost,IP:127.0.0.1" ca
leaf nameonly "DNS:localhost" ca
leaf otherip "DNS:localhost,IP:127.0.0.2" ca
leaf unknown "DNS:localhost,IP:127.0.0.1" other

# Content: what is fetched only has to reach the demuxer; a TLS refusal
# happens before any byte of it is read.
www="$workdir/www"
mkdir -p "$www/hls" "$www/dash"
head -c 4096 /dev/zero >"$www/file.bin"
head -c 4096 /dev/zero >"$www/hls/seg0.ts"
playlist() { # playlist <file> <segment URL>
    printf '#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n#EXT-X-PLAYLIST-TYPE:VOD\n#EXTINF:2.0,\n%s\n#EXT-X-ENDLIST\n' "$2" >"$1"
}
mpd() { # mpd <file> <BaseURL>
    cat >"$1" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<MPD xmlns="urn:mpeg:dash:schema:mpd:2011" profiles="urn:mpeg:dash:profile:isoff-live:2011"
     type="static" mediaPresentationDuration="PT2.0S" minBufferTime="PT2.0S">
  <BaseURL>$2</BaseURL>
  <Period id="0" start="PT0.0S">
    <AdaptationSet id="0" contentType="video" mimeType="video/mp4">
      <Representation id="0" codecs="avc1.64000d" bandwidth="100000" width="320" height="180">
        <SegmentTemplate timescale="1000" initialization="init.mp4" media="chunk-\$Number\$.m4s" startNumber="1" duration="2000"/>
      </Representation>
    </AdaptationSet>
  </Period>
</MPD>
EOF
}

cat >"$workdir/server.py" <<'EOF'
import functools, http.server, os, ssl, sys, threading
root, pki, log = sys.argv[1], sys.argv[2], sys.argv[3]
cases = {"good": 0, "nameonly": 0, "otherip": 0, "unknown": 0}
lock = threading.Lock()
class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, fmt, *args):
        with lock, open(log, "a") as f:
            f.write("%s %s\n" % (self.server.case, self.path))
for name in cases:
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Handler, directory=root))
    srv.case = name
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(os.path.join(pki, name + ".pem"), os.path.join(pki, name + ".key"))
    srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    cases[name] = srv.server_address[1]
    threading.Thread(target=srv.serve_forever, daemon=True).start()
print(" ".join("%s=%d" % kv for kv in cases.items()), flush=True)
threading.Event().wait()
EOF
: >"$workdir/requests.log"
python3 "$workdir/server.py" "$www" "$pki" "$workdir/requests.log" >"$workdir/ports" &
server_pid=$!
for _ in $(seq 1 50); do [[ -s "$workdir/ports" ]] && break; sleep 0.1; done
[[ -s "$workdir/ports" ]] || { echo "the test servers did not start"; exit 1; }
for kv in $(cat "$workdir/ports"); do declare "port_${kv%%=*}=${kv#*=}"; done

playlist "$www/hls/badseg.m3u8" "https://localhost:$port_unknown/hls/seg0.ts"
playlist "$www/hls/goodseg.m3u8" "https://localhost:$port_good/hls/seg0.ts"
playlist "$www/hls/ipseg.m3u8" "https://127.0.0.1:$port_nameonly/hls/seg0.ts"
mpd "$www/dash/badseg.mpd" "https://localhost:$port_unknown/dash/"
mpd "$www/dash/goodseg.mpd" "https://localhost:$port_good/dash/"
cp "$www/hls/badseg.m3u8" "$workdir/local-badseg.m3u8"
cp "$www/hls/goodseg.m3u8" "$workdir/local-goodseg.m3u8"
cp "$www/dash/badseg.mpd" "$workdir/local-badseg.mpd"

failures=0
# check <label> <expect: accepted|refused> <server whose request decides> <path> <ffprobe args...>
check() {
    local label="$1" expect="$2" server="$3" path="$4"
    shift 4
    : >"$workdir/requests.log"
    local out="$workdir/$label.log"
    timeout 30 "$probe" -v verbose "$@" >"$out" 2>&1 || true
    local got
    if grep -q "^$server $path" "$workdir/requests.log"; then
        got=accepted
    elif grep -q "certificate verify failed" "$out"; then
        got=refused
    else
        got="neither (no request reached $server $path, no refusal)"
    fi
    if [[ "$got" == "$expect" ]]; then
        echo "ok   $label: $got"
    else
        echo "FAIL $label: expected $expect, got $got"
        sed 's/^/     /' "$out" | tail -8
        failures=$((failures + 1))
    fi
}
ca=(-tls_verify 1 -ca_file "$pki/ca.pem")

# 0390: the address of a server reached by IP.
check ip-in-certificate accepted good /file.bin "${ca[@]}" "https://127.0.0.1:$port_good/file.bin"
check ip-not-in-certificate refused nameonly /file.bin "${ca[@]}" "https://127.0.0.1:$port_nameonly/file.bin"
check other-ip-in-certificate refused otherip /file.bin "${ca[@]}" "https://127.0.0.1:$port_otherip/file.bin"
check name-still-checked accepted nameonly /file.bin "${ca[@]}" "https://localhost:$port_nameonly/file.bin"
check ip-unchecked-without-verify accepted nameonly /file.bin -tls_verify 0 "https://127.0.0.1:$port_nameonly/file.bin"
check ip-verifyhost-name accepted nameonly /file.bin "${ca[@]}" -verifyhost localhost "https://127.0.0.1:$port_nameonly/file.bin"

# 0391: segments take the playlist's check (libavformat opens the playlist).
check hls-good-segment accepted good /hls/seg0.ts "${ca[@]}" "https://localhost:$port_good/hls/goodseg.m3u8"
check hls-untrusted-segment refused unknown /hls/seg0.ts "${ca[@]}" "https://localhost:$port_good/hls/badseg.m3u8"
check hls-segment-ip-not-in-certificate refused nameonly /hls/seg0.ts "${ca[@]}" "https://localhost:$port_good/hls/ipseg.m3u8"
check hls-untrusted-segment-without-verify accepted unknown /hls/seg0.ts -tls_verify 0 "https://localhost:$port_good/hls/badseg.m3u8"
check dash-good-segment accepted good /dash/init.mp4 "${ca[@]}" "https://localhost:$port_good/dash/goodseg.mpd"
check dash-untrusted-segment refused unknown /dash/init.mp4 "${ca[@]}" "https://localhost:$port_good/dash/badseg.mpd"

# 0391: the playlist read by the caller (a file here), the options given to
# the demuxer, as mpv passes its network options.
wl=(-protocol_whitelist file,crypto,data,http,https,tcp,tls)
check hls-demuxer-options-good accepted good /hls/seg0.ts "${ca[@]}" "${wl[@]}" "$workdir/local-goodseg.m3u8"
check hls-demuxer-options-untrusted refused unknown /hls/seg0.ts "${ca[@]}" "${wl[@]}" "$workdir/local-badseg.m3u8"
check dash-demuxer-options-untrusted refused unknown /dash/init.mp4 "${ca[@]}" "${wl[@]}" "$workdir/local-badseg.mpd"

if ((failures)); then
    echo "$failures check(s) failed"
    exit 1
fi
echo "all certificate checks passed"
