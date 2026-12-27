"""The servers and the walk of test_origin_headers.sh: a real libmpv on a real
FFmpeg opens files from servers on loopback that keep every request as it came
over the wire. Usage: test_origin_headers.py <libmpv> <ffmpeg program> <workdir>"""
import ctypes as C
import os
import re
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

LIBMPV, FFMPEG, WORK = sys.argv[1], sys.argv[2], Path(sys.argv[3])
# Made-up values. The second has what a list, a string and a printf choke on.
VALUE = "sesame-9f1c44"
ODD = "oleander=1,2;%s \"q\" 'r' \\ x"
BIG = "marigold" * 700
FOR_B = "tulip-0b7e"
SECRETS = [VALUE, "oleander", "marigold", FOR_B, "nightshade"]

failures = []


def check(ok, what):
    if not ok:
        failures.append(what)
        print(f"FAIL: {what}")


# ---- Servers ----

class Request:
    def __init__(self, server, conn, raw):
        self.server, self.conn, self.raw = server, conn, raw
        self.line, *lines = raw.decode("latin-1").split("\r\n")
        self.headers = [tuple(l.split(": ", 1)) for l in lines if ": " in l]
        self.method, self.target = self.line.split(" ")[:2]
        self.path = re.sub(r"^https?://[^/]*", "", self.target)

    def get(self, name):
        return [v for k, v in self.headers if k.lower() == name.lower()]


class Server:
    """HTTP/1.1 with ranges and kept connections. `files`: path -> bytes, or a
    function of the request giving (status, headers, body) or None (hang up)."""

    def __init__(self, name, tls=None):
        self.name, self.files, self.requests = name, {}, []
        self.tls = tls
        self.sock = socket.create_server(("127.0.0.1", 0))
        self.port = self.sock.getsockname()[1]
        self.lock = threading.Lock()
        self.conns = 0
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self):
        while True:
            c, _ = self.sock.accept()
            with self.lock:
                self.conns += 1
                n = self.conns
            threading.Thread(target=self.guarded, args=(c, n), daemon=True).start()

    def guarded(self, c, n):
        try:
            if self.tls:
                c = self.tls.wrap_socket(c, server_side=True)
            self.serve(c, n)
        except (OSError, ValueError):
            pass
        finally:
            c.close()

    def read(self, c, buf):
        while b"\r\n\r\n" not in buf:
            more = c.recv(65536)
            if not more:
                return None, b""
            buf += more
        raw, buf = buf.split(b"\r\n\r\n", 1)
        return raw + b"\r\n\r\n", buf

    def serve(self, c, n):
        buf = b""
        while True:
            raw, buf = self.read(c, buf)
            if raw is None:
                return
            r = Request(self, n, raw)
            with self.lock:
                self.requests.append(r)
            if not self.answer(c, r):
                return

    def answer(self, c, r):
        what = self.files.get(r.path.split("?")[0])
        if callable(what):
            what = what(r)
            if what is None:
                return False
        if what is None:
            what = (404, {}, b"no")
        status, headers, body = what if isinstance(what, tuple) else (200, {}, what)
        start, end = 0, len(body)
        rng = r.get("Range")
        if status == 200 and rng:
            a, b = rng[0][6:].split("-")
            start = int(a)
            if start >= len(body):
                c.sendall(b"HTTP/1.1 416 No\r\nContent-Range: bytes */%d\r\nContent-Length: 0\r\n\r\n" % len(body))
                return True
            end = min(int(b) + 1, len(body)) if b else len(body)
            status = 206
            headers = {**headers, "Content-Range": f"bytes {start}-{end - 1}/{len(body)}"}
        cut = headers.pop("X-Cut", None)
        head = f"HTTP/1.1 {status} X\r\nAccept-Ranges: bytes\r\nContent-Length: {end - start}\r\n"
        head += "".join(f"{k}: {v}\r\n" for k, v in headers.items()) + "\r\n"
        c.sendall(head.encode())
        c.sendall(body[start:end] if cut is None else body[start:min(end, start + cut)])
        return cut is None

    def url(self, path, host="127.0.0.1"):
        return f"{'https' if self.tls else 'http'}://{host}:{self.port}{path}"

    def origin(self, host="127.0.0.1"):
        return self.url("", host)

    def take(self):
        with self.lock:
            got, self.requests = self.requests, []
        return got


class Proxy(Server):
    """A plain proxy that stands for any server (`files` by path), and tunnels
    CONNECT to `inner`."""

    inner = None

    def answer(self, c, r):
        if r.method != "CONNECT":
            return super().answer(c, r)
        up = socket.create_connection(("127.0.0.1", self.inner.port))
        c.sendall(b"HTTP/1.1 200 OK\r\n\r\n")

        def pump(a, b):
            try:
                while data := a.recv(65536):
                    b.sendall(data)
            except OSError:
                pass
            for s in (a, b):
                try:
                    s.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass
        t = threading.Thread(target=pump, args=(up, c), daemon=True)
        t.start()
        pump(c, up)
        t.join()
        return False


# ---- libmpv ----

if sys.platform.startswith("linux"):
    # A static libplacebo leaves its C++ to whoever loads libmpv; a player
    # links it, Python doesn't.
    C.CDLL("libstdc++.so.6", mode=C.RTLD_GLOBAL)
lib = C.CDLL(LIBMPV)


class Node(C.Structure):
    pass


class NodeList(C.Structure):
    _fields_ = [("num", C.c_int), ("values", C.POINTER(Node)), ("keys", C.POINTER(C.c_char_p))]


class NodeU(C.Union):
    _fields_ = [("string", C.c_char_p), ("flag", C.c_int), ("int64", C.c_int64),
                ("double_", C.c_double), ("list", C.POINTER(NodeList))]


Node._fields_ = [("u", NodeU), ("format", C.c_int)]


class Event(C.Structure):
    _fields_ = [("event_id", C.c_int), ("error", C.c_int), ("reply_userdata", C.c_uint64), ("data", C.c_void_p)]


class LogMessage(C.Structure):
    _fields_ = [("prefix", C.c_char_p), ("level", C.c_char_p), ("text", C.c_char_p), ("log_level", C.c_int)]


for f in ("mpv_create", "mpv_wait_event", "mpv_get_property_string", "mpv_error_string"):
    getattr(lib, f).restype = {"mpv_create": C.c_void_p, "mpv_wait_event": C.POINTER(Event),
                               "mpv_get_property_string": C.c_void_p, "mpv_error_string": C.c_char_p}[f]
EV_LOG, EV_START, EV_END, EV_RESTART = 2, 6, 7, 21
FMT_STRING, FMT_NODE, FMT_ARRAY, FMT_MAP = 1, 6, 7, 8


def node(v):
    n = Node()
    if isinstance(v, str):
        n.format, n.u.string = FMT_STRING, v.encode()
        return n
    values = list(v.values()) if isinstance(v, dict) else list(v)
    arr = (Node * len(values))(*[node(x) for x in values])
    l = NodeList(len(values), arr, None)
    if isinstance(v, dict):
        l.keys = (C.c_char_p * len(values))(*[k.encode() for k in v])
    n.format, n.u.list = (FMT_MAP if isinstance(v, dict) else FMT_ARRAY), C.pointer(l)
    n.keep = (arr, l)
    return n


ALL_LOGS = []


class Mpv:
    def __init__(self, headers=(), **options):
        self.h = C.c_void_p(lib.mpv_create())
        check(self.h.value, "mpv_create")
        # Every line there is, from before the first option.
        lib.mpv_request_log_messages(self.h, b"trace")
        self.logfile = WORK / f"mpv{len(ALL_LOGS)}.log"
        self.started = self.ended = self.loaded = False
        self.log = []
        ALL_LOGS.append(self)
        self.opt("log-file", str(self.logfile))
        self.opt("msg-level", "all=trace")
        for k, v in {"vo": "null", "ao": "null", "config": "no", "idle": "yes", "pause": "yes",
                     "tls-verify": "no", **options}.items():
            check(self.opt(k.replace("_", "-"), v) >= 0, f"option {k}")
        if headers:
            check(self.set_list("http-origin-headers", headers) >= 0, "the option is taken")
        check(lib.mpv_initialize(self.h) >= 0, "mpv_initialize")

    def opt(self, k, v):
        return lib.mpv_set_option_string(self.h, k.encode(), v.encode())

    def set_list(self, k, v):
        n = node(list(v))
        return lib.mpv_set_option(self.h, k.encode(), FMT_NODE, C.byref(n))

    def prop(self, k, v):
        return lib.mpv_set_property_string(self.h, k.encode(), v.encode())

    def get(self, k):
        p = lib.mpv_get_property_string(self.h, k.encode())
        if not p:
            return None
        s = C.string_at(p).decode()
        lib.mpv_free(C.c_void_p(p))
        return s

    def cmd(self, *a):
        r = lib.mpv_command(self.h, (C.c_char_p * (len(a) + 1))(*[x.encode() for x in a], None))
        return r

    def cmd_node(self, v):
        n = node(v)
        return lib.mpv_command_node(self.h, C.byref(n), None)

    def pump(self, until, secs=15):
        end = time.time() + secs
        while time.time() < end:
            e = lib.mpv_wait_event(self.h, C.c_double(0.05)).contents
            if e.event_id == EV_LOG:
                m = C.cast(e.data, C.POINTER(LogMessage)).contents
                self.log.append(m.text.decode("utf-8", "replace"))
            elif e.event_id == EV_START:
                self.started, self.ended, self.loaded = True, False, False
            elif e.event_id == EV_END:
                self.ended = self.started
            elif e.event_id == EV_RESTART:
                self.loaded = True
            if until():
                return True
        return False

    def opened(self, secs=15):
        """The file just asked for plays (the end of the one before it is none of its own)."""
        return self.pump(lambda: self.started and (self.loaded or self.ended), secs) and self.loaded

    def load(self, url, options=None):
        self.started = False
        if options is None:
            r = self.cmd("loadfile", url, "replace")
        else:
            r = self.cmd_node(["loadfile", url, "replace", "-1", options])
        check(r >= 0, f"loadfile: {lib.mpv_error_string(r).decode()}")
        return self.opened()

    def seek(self, to):
        self.loaded = False
        check(self.cmd("seek", str(to), "absolute", "exact") >= 0, "seek")
        return self.pump(lambda: self.loaded or self.ended) and self.loaded

    def play_out(self, secs=20):
        self.prop("speed", "20")
        self.prop("pause", "no")
        return self.pump(lambda: self.ended, secs)

    def close(self):
        if self.h:
            self.pump(lambda: False, 0.2)
            lib.mpv_terminate_destroy(self.h)
            self.h = None


# ---- What there is to play ----

def run(*a):
    r = subprocess.run([FFMPEG, "-hide_banner", "-loglevel", "error", "-y", *map(str, a)], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"making the test files: {r.stderr[-2000:]}")


def wav(seconds):
    rate, block = 48000, 4
    size = int(seconds * rate) * block
    return struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", 36 + size, b"WAVE", b"fmt ", 16, 1, 2, rate,
                       rate * block, block, 16, b"data", size) + bytes(size)


def made(args, folder):
    d = WORK / folder
    d.mkdir()
    run(*args(d))
    return {p.name: p.read_bytes() for p in d.iterdir()}


SMALL, LARGE = wav(60), wav(240)     # 11 MB, 46 MB (several connections from 32 MB)
(WORK / "sound.wav").write_bytes(wav(12))
SOUND = ["-i", WORK / "sound.wav"]
SRT = b"1\n00:00:00,000 --> 00:00:50,000\nhello\n\n"
key = WORK / "key.bin"
key.write_bytes(bytes(range(16)))
(WORK / "keyinfo").write_text(f"KEYADDRESS\n{key}\n000102030405060708090a0b0c0d0e0f\n")
HLS_TS = made(lambda d: [*SOUND, "-c:a", "aac", "-f", "hls", "-hls_time", "2", "-hls_list_size", "0",
                         "-hls_key_info_file", WORK / "keyinfo", d / "a.m3u8"], "ts")
HLS_MP4 = made(lambda d: [*SOUND, "-c:a", "aac", "-f", "hls", "-hls_time", "2", "-hls_list_size", "0",
                          "-hls_segment_type", "fmp4", d / "a.m3u8"], "fmp4")
DASH = made(lambda d: [*SOUND, "-c:a", "aac", "-f", "dash", "-seg_duration", "2", d / "a.mpd"], "dash")

pki = WORK / "pki"
pki.mkdir()
subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", pki / "k.pem", "-out",
                pki / "c.pem", "-days", "30", "-subj", "/CN=localhost"], check=True, capture_output=True)
tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
tls.load_cert_chain(pki / "c.pem", pki / "k.pem")

A, B, S = Server("a"), Server("b"), Server("tls", tls)
P = Proxy("proxy")
P.inner = S
SERVERS = [A, B, S, P]


def take_all():
    time.sleep(0.05)
    return {s.name: s.take() for s in SERVERS}


def move(to, status=302):
    return lambda r: (status, {"Location": to}, b"")


for s in SERVERS:
    s.files.update({"/small.wav": SMALL, "/large.wav": LARGE, "/t.srt": SRT, "/disc.iso": bytes(4 << 20)})
A.files["/moved.wav"] = move(B.url("/small.wav"))
A.files["/moved-for-good.wav"] = move(B.url("/small.wav"), 301)
A.files["/moved-here.wav"] = move("/small.wav", 307)
A.files["/moved-large.wav"] = move(B.url("/large.wav"))
B.files["/back.wav"] = move(A.url("/small.wav"))
A.files["/other-name.wav"] = move(A.url("/small.wav", "localhost"))
A.files["/to-tls.wav"] = move(S.url("/small.wav"))
A.files["/trick.wav"] = move(f"http://127.0.0.1:{A.port}@localhost:{B.port}/small.wav")

NAME = "X-Pluet-Test"


def mine(got, value, name=NAME):
    return all(r.get(name) == [value] for r in got)


def none(got):
    return all(not r.get(n) for r in got for n in (NAME, "X-Odd", "X-Big", "X-B")) and \
        not any(s.encode() in r.raw for r in got for s in SECRETS)


def item(server, value=VALUE, name=NAME, host="127.0.0.1"):
    return f"{server.origin(host)} {name}: {value}"


# ---- The walk ----

def direct():
    m = Mpv([item(A), item(A, ODD, "X-Odd"), item(A, BIG, "X-Big")])
    check(m.load(A.url("/small.wav")), "a file of the server plays")
    check(m.seek(50) and m.seek(5) and m.seek(40), "seeks in it")
    got = take_all()
    check(len(got["a"]) >= 3, "seeks ask the server again")
    check(mine(got["a"], VALUE), "every request, after a seek too, has the header")
    check(all(r.get("X-Odd") == [ODD] and r.get("X-Big") == [BIG] for r in got["a"]),
          "values arrive as they are, whatever is in them and however long")

    check(not m.load(B.url("/nothing.wav")), "a file that isn't there")
    check(m.load(B.url("/small.wav")), "another server's file")
    got = take_all()
    check(got["b"] and none(got["b"]), "another port is another server")
    for sub, flag in ((A.url("/t.srt"), "select"), (B.url("/t.srt"), "select")):
        check(m.cmd("sub-add", sub, flag) >= 0, "sub-add")
    for s in (A, B):
        check(m.cmd("audio-add", s.url("/small.wav"), "auto") >= 0, "audio-add")
    got = take_all()
    check(len(got["a"]) >= 2 and mine(got["a"], VALUE), "a subtitle and a sound file of the server have it")
    check(len(got["b"]) >= 2 and none(got["b"]), "those of another server don't")
    if "disc" in m.get("protocol-list").split(","):
        for s in (A, B):
            m.load("disc://" + s.url("/disc.iso"))
        got = take_all()
        check(got["a"] and mine(got["a"], VALUE), "a disc image of the server has it")
        check(got["b"] and none(got["b"]), "one of another server doesn't")
    else:
        print("disc images: not in this libmpv")
    m.close()


def redirects():
    m = Mpv([item(A), item(A, ODD, "X-Odd")])
    for path in ("/moved.wav", "/moved-for-good.wav", "/trick.wav"):
        check(m.load(A.url(path)), f"{path} plays")
        check(m.seek(50) and m.seek(3), f"{path}: seeks")
        got = take_all()
        check(got["a"] and mine(got["a"], VALUE), f"{path}: the server that redirects has it")
        check(len(got["b"]) >= 2 and none(got["b"]), f"{path}: the one it leads to never does")
    check(m.load(A.url("/moved-here.wav")) and m.seek(50), "a redirect on the same server")
    got = take_all()
    check(len(got["a"]) >= 3 and mine(got["a"], VALUE), "keeps the header")
    check(m.load(A.url("/other-name.wav")) and m.seek(50), "a redirect to another name of the machine")
    got = take_all()
    named = [r for r in got["a"] if r.get("Host") == [f"localhost:{A.port}"]]
    check(named and none(named), "another name is another server")
    check(m.load(A.url("/to-tls.wav")), "a redirect to https")
    got = take_all()
    check(got["tls"] and none(got["tls"]), "https is another server than http")
    check(m.load(B.url("/back.wav")) and m.seek(50), "another server's redirect to this one")
    got = take_all()
    check(none([r for r in got["b"]]) and got["a"] and mine(got["a"], VALUE), "has it here, not there")
    m.close()


def reconnects():
    # The connection breaks in the middle, and the server has moved since.
    state = {"n": 0}

    def breaks(r):
        state["n"] += 1
        if state["n"] == 1:
            return 200, {"X-Cut": 3000000}, SMALL
        return 302, {"Location": B.url("/small.wav")}, b""
    A.files["/breaks.wav"] = breaks
    m = Mpv([item(A)], cache="yes", demuxer_max_bytes="64MiB", demuxer_readahead_secs="100")
    check(m.load(A.url("/breaks.wav")), "a file whose connection breaks")
    m.pump(lambda: len(B.requests) > 0, 15)
    got = take_all()
    check(len(got["a"]) >= 2 and mine(got["a"], VALUE), "asked again with the header")
    check(got["b"] and none(got["b"]), "and not where it has moved to")

    # A server that is away, then back: the same connection's reconnect.
    state["n"] = 0

    def away(r):
        state["n"] += 1
        return (200, {"X-Cut": 3000000}, SMALL) if state["n"] == 1 else None if state["n"] < 3 else SMALL
    A.files["/away.wav"] = away
    check(m.load(A.url("/away.wav")), "a file whose server goes away")
    m.pump(lambda: state["n"] >= 3, 20)
    got = take_all()
    check(len(got["a"]) >= 3 and mine(got["a"], VALUE), "every try has the header")
    m.close()


def playlist(files, put, change):
    text = files[put]
    for a, b in change:
        text = text.replace(a.encode(), b.encode())
    return text


def segments():
    # HLS: the playlist here, every other segment and the key on the other server.
    for s in (A, B):
        s.files.update({f"/ts/{n}": d for n, d in HLS_TS.items()})
        s.files.update({f"/fmp4/{n}": d for n, d in HLS_MP4.items()})
        s.files.update({f"/dash/{n}": d for n, d in DASH.items()})
        s.files["/ts/key"] = key.read_bytes()
    cases = {
        "/ts/a.m3u8": playlist(HLS_TS, "a.m3u8", [("KEYADDRESS", "key")]),
        "/ts/half.m3u8": playlist(HLS_TS, "a.m3u8", [("KEYADDRESS", "key"), ("a1.ts", B.url("/ts/a1.ts")),
                                                     ("a3.ts", B.url("/ts/a3.ts"))]),
        "/ts/key-there.m3u8": playlist(HLS_TS, "a.m3u8", [("KEYADDRESS", B.url("/ts/key"))]),
        "/fmp4/a.m3u8": HLS_MP4["a.m3u8"],
        "/fmp4/init-there.m3u8": playlist(HLS_MP4, "a.m3u8", [("init.mp4", B.url("/fmp4/init.mp4"))]),
        "/master.m3u8": f"#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=100000\n{B.url('/fmp4/a.m3u8')}\n".encode(),
        "/dash/a.mpd": DASH["a.mpd"],
        "/dash/there.mpd": re.sub(rb"(<Period[^>]*>)",
                                  rb"\1<BaseURL>" + B.url("/dash/").encode() + rb"</BaseURL>", DASH["a.mpd"]),
    }
    A.files.update(cases)
    A.files["/moved.m3u8"] = move(B.url("/fmp4/a.m3u8"))
    m = Mpv([item(A), item(A, ODD, "X-Odd")])
    for path in [*cases, "/moved.m3u8"]:
        check(m.load(A.url(path)), f"{path} plays")
        check(m.play_out(), f"{path}: to its end")
        m.prop("pause", "yes")
        got = take_all()
        there = {"half", "key-there", "init-there", "master", "there", "moved"} & {Path(path).stem}
        check(got["a"] and mine(got["a"], VALUE), f"{path}: every request here has it")
        if not there:
            check(len(got["a"]) >= 6 and not got["b"], f"{path}: all of it from here")
            check(path != "/fmp4/a.m3u8" or len({r.conn for r in got["a"]}) < len(got["a"]), "on kept connections too")
        else:
            check(got["b"] and none(got["b"]), f"{path}: none there has it ({len(got['b'])} requests)")
    m.close()


def several_connections():
    # A name that is not this machine's (loopback is read through one), by a proxy.
    P.files["/large-moved.wav"] = move("http://other.example.com/large.wav")
    m = Mpv(["http://media.example.com:80 X-Pluet-Test: " + VALUE], http_proxy=P.url(""),
            cache="yes", demuxer_max_bytes="200MiB", demuxer_readahead_secs="400")
    for path, host in (("/large.wav", "media"), ("/large-moved.wav", "other")):
        check(m.load("http://media.example.com" + path), f"{path} by several connections")
        m.pump(lambda: sum(r.path == "/large.wav" for r in P.requests) > 12, 15)
        check(m.seek(200), "a seek in it")
        m.cmd("stop")
        m.pump(lambda: False, 0.3)
        got = take_all()["proxy"]
        here = [r for r in got if r.target.startswith("http://media.example.com:80/")]
        there = [r for r in got if r.target.startswith("http://other.example.com:80/")]
        check(here and mine(here, VALUE), f"{path}: every request of the server has it")
        check(len({r.conn for r in got}) >= 3, f"{path}: several connections")
        if host == "other":
            check(there and none(there), f"{path}: none where it leads has it")
    # The scheme's port, and letters in the host's name.
    for url, ok in (("http://media.example.com/small.wav", True), ("http://MEDIA.Example.com:80/small.wav", True),
                    ("http://media.example.com:8080/small.wav", False), ("http://media.example.com./small.wav", False),
                    ("http://x.media.example.com/small.wav", False), ("http://media.example.com.evil.example/small.wav", False),
                    ("http://media.example.com@evil.example/small.wav", False),
                    ("http://media.example.com%2f@evil.example/small.wav", False),
                    ("http://media.example.com:80@evil.example:80/small.wav", False),
                    ("http://user:pw@media.example.com/small.wav", True)):
        m.load(url)
        got = take_all()["proxy"]
        check(got and (mine(got, VALUE) if ok else none(got)), f"{url}: {'has it' if ok else 'has none'}")
    m.close()

    m = Mpv(["https://media.example.com X-Pluet-Test: " + VALUE, "http://plain.example.com:443 X-Pluet-Test: " + VALUE],
            http_proxy=P.url(""))
    for url, ok in (("https://media.example.com/small.wav", True), ("https://media.example.com:443/small.wav", True),
                    ("https://plain.example.com/small.wav", False), ("https://media.example.com:444/small.wav", False)):
        check(m.load(url), f"{url} plays")
        got = take_all()
        check(got["tls"] and (mine(got["tls"], VALUE) if ok else none(got["tls"])), f"{url}: {'has it' if ok else 'has none'}")
        check(got["proxy"] and none(got["proxy"]), f"{url}: the proxy's own request has none")
    m.load("http://media.example.com:443/small.wav")
    got = take_all()
    check(got["proxy"] and none(got["proxy"]), "http on https's port is another server")
    m.close()


def for_one_file():
    m = Mpv()
    two = ",".join(x.replace(",", "\\,") for x in (item(A), item(A, ODD, "X-Odd"), item(B, FOR_B, "X-B")))
    check(m.load(A.url("/small.wav"), {"http-origin-headers": two}), "with a file's own options")
    check(m.cmd("sub-add", B.url("/t.srt"), "select") >= 0 and m.seek(50), "and a subtitle of the other server")
    got = take_all()
    check(got["a"] and mine(got["a"], VALUE) and all(r.get("X-Odd") == [ODD] and not r.get("X-B") for r in got["a"]),
          "each server its own (home)")
    check(got["b"] and all(r.get("X-B") == [FOR_B] and not r.get(NAME) for r in got["b"]), "each server its own (away)")
    # The app's bridges write one string for loadfile, its parts by length.
    text = f"start=1,http-origin-headers=%{len(two.encode())}%{two}"
    m.started = False
    check(m.cmd("loadfile", A.url("/small.wav"), "replace", "-1", text) >= 0, "as one string")
    check(m.opened(), "plays")
    got = take_all()
    check(got["a"] and all(r.get("X-Odd") == [ODD] for r in got["a"]), "the same as one string")
    check(m.load(A.url("/small.wav")), "the next file")
    got = take_all()
    check(got["a"] and none(got["a"]), "has none of them")
    m.close()


def refusals():
    m = Mpv()
    bad = ["", "nightshade", A.origin(), A.origin() + " nightshade", A.origin() + " : nightshade",
           A.origin() + " X-A: ", A.origin() + " X-A: a\r\nX-B: nightshade", A.origin() + " X-A: a\nnightshade",
           A.origin() + " X A: nightshade", A.origin() + " Host: nightshade", A.origin() + " content-length: 7",
           A.origin() + " Range: nightshade", "ftp://x X-A: nightshade", "http:// X-A: nightshade",
           "http://a@b X-A: nightshade", "http://a/b X-A: nightshade"]
    for i in bad:
        for how in (lambda: m.set_list("http-origin-headers", [item(A), i]),
                    lambda: m.prop("http-origin-headers-append", i) if i else -1,
                    lambda: m.prop("options/http-origin-headers", i) if i else -1,
                    lambda: m.cmd("set", "http-origin-headers", i) if i else -1):
            check(how() < 0, f"refused: {i!r}")
    check(m.load(A.url("/small.wav")), "plays after all that")
    got = take_all()
    check(got["a"] and none(got["a"]), "with nothing sent")
    # Commands as text, whole and broken.
    lib.mpv_command_string(m.h, f'set http-origin-headers "{item(A)}"'.encode())
    check(m.load(A.url("/small.wav")), "set by a command")
    check(mine(take_all()["a"], VALUE), "is sent")
    for text in (f'set http-origin-headers "{item(A)}', f"set http-origin-headers '{item(A)}",
                 f"set http-origin-headers {item(A)}", f'set http-origin-headers "\\y{item(A)}"',
                 f'change-list http-origin-headers append "{item(A)}"',
                 f'loadfile {A.url("/t.srt")} replace -1 "http-origin-headers={item(A)},x"',
                 f'loadfile {A.url("/t.srt")} replace -1 "http-origin-headers=[{item(A)}"',
                 f'loadfile {A.url("/t.srt")} replace -1 "http-origin-headers=[{item(A)}]y{item(A)}"'):
        lib.mpv_command_string(m.h, text.encode())
        m.pump(lambda: False, 0.2)
    conf = WORK / "conf"
    conf.write_text(f'http-origin-headers="{item(A)}" {VALUE}\nhttp-origin-headers="{VALUE}"\n'
                    f'http-origin-headers="{item(A)}"\n')
    lib.mpv_load_config_file(m.h, str(conf).encode())
    take_all()
    m.close()


def as_before():
    # Without the option, and beside it: the same bytes on the wire.
    def ask(headers, **o):
        m = Mpv(headers, **o)
        check(m.load(A.url("/small.wav")) and m.seek(50), "plays")
        m.load(A.url("/moved.wav"))
        m.close()
        got = take_all()
        return [r.raw for s in ("a", "b") for r in got[s]]
    plain = ask([])
    check(plain[0] == (f"GET /small.wav HTTP/1.1\r\nUser-Agent: libmpv\r\nAccept: */*\r\nRange: bytes=0-\r\n"
                       f"Connection: keep-alive\r\nHost: 127.0.0.1:{A.port}\r\nIcy-MetaData: 1\r\n\r\n").encode(),
          f"a request as it always was: {plain[0]!r}")
    beside = ask([item(B, FOR_B, "X-B").replace(str(B.port), "1")])
    check(sorted(plain) == sorted(beside), "with headers for another server: the same requests")
    own = ask([item(A)])
    check(sorted(r.replace(f"{NAME}: {VALUE}\r\n".encode(), b"") for r in own) == sorted(plain),
          "with this server's: the same but for its line")
    fields = ask([], http_header_fields="Origin: https://channel.example.com,X-Any: 1", referrer="https://channel.example.com/")
    check(len(fields) == len(plain) and all(b"Origin: https://channel.example.com\r\nX-Any: 1\r\n" in r and
                                            b"Referer: https://channel.example.com/\r\n" in r for r in fields),
          "--http-header-fields: to every address, as before")

    def here(raw):
        return f"Host: 127.0.0.1:{A.port}\r\n".encode() in raw
    both = ask([item(A)], http_header_fields="X-Any: 1")
    check(len(both) == len(plain) and all(b"X-Any: 1\r\n" in r and (NAME.encode() in r) == here(r) for r in both),
          "both: each its own way")
    agent = ask([item(A, "curl/8", "User-Agent")])
    check(len(agent) == len(plain) and all((b"User-Agent: curl/8\r\n" in r) == here(r) and
                                           r.count(b"User-Agent: ") == 1 for r in agent), "a server's own User-Agent takes the place of mpv's")


def logs():
    lines = 0
    for m in ALL_LOGS:
        text = "".join(m.log) + m.logfile.read_text("utf-8", "replace")
        lines += text.count("\n")
        for s in SECRETS:
            at = text.find(s)
            check(at < 0, f"a value in the log: {text[max(0, at - 200):at + 40]!r}")
    everything = "".join("".join(m.log) for m in ALL_LOGS)
    check("request: GET /small.wav" in everything and "Setting option 'http-origin-headers' = " in everything,
          "the log has the requests and the option all the same")
    print(f"no value in {lines} log lines")


for part in (direct, redirects, reconnects, segments, several_connections, for_one_file, refusals, as_before, logs):
    t = time.time()
    n = len(failures)
    take_all()
    part()
    print(f"{part.__name__}: {'ok' if len(failures) == n else 'FAILED'} ({time.time() - t:.1f} s)", flush=True)
shutil.rmtree(WORK, ignore_errors=True)
sys.exit(bool(failures))
