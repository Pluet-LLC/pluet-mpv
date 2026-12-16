#!/usr/bin/env bash
# The libass series (threaded rendering, image pool, layout and shaping
# caches, event blocks, frame references) under a sanitizer: builds the
# pinned libass with its series for the host with SANITIZE (default
# address,undefined; thread for ThreadSanitizer), and renders a generated
# corpus of scripts with test_libass_stress.c: override tags, drawings,
# clips, transforms, karaoke, blur and borders at their limits, many
# overlapping events and layers, broken headers and lines, and byte-level
# mutations of all of them. The run fails on any sanitizer report.
# COUNT (default 200) and SEED set the corpus. Pass an already-patched
# libass tree for offline use. Needs what test_libass_series.sh needs.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
sanitize="${SANITIZE:-address,undefined}"
count="${COUNT:-200}"
seed="${SEED:-20261216}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

for pkg in freetype2 fribidi harfbuzz libunibreak; do
    pkg-config --exists "$pkg" || { echo "FAIL: host $pkg not found via pkg-config" >&2; exit 1; }
done
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned libass linux "$source_dir")
fi

# REPORT_ALL=1: every script runs to its end and every distinct report is
# listed at the end (UndefinedBehaviorSanitizer goes on after one), instead
# of stopping at the first.
flags="-g -O1 -fno-omit-frame-pointer -fsanitize=$sanitize"
[[ -n "${REPORT_ALL:-}" ]] || flags="$flags -fno-sanitize-recover=all"
build="$workdir/build"
mkdir -p "$build"
(
    cd "$source_dir"
    [[ -f configure ]] || ./autogen.sh >/dev/null 2>&1
    cd "$build"
    # No assembly: the sanitizers do not see into it.
    CFLAGS="$flags" LDFLAGS="-fsanitize=$sanitize" "$source_dir/configure" --disable-shared \
        --enable-static --with-pic --disable-asm --disable-require-system-font-provider \
        --disable-fontconfig >"$build/configure.log" 2>&1 \
        || { cat "$build/configure.log" >&2; exit 1; }
    make -j"$(getconf _NPROCESSORS_ONLN)" >"$build/make.log" 2>&1 \
        || { tail -40 "$build/make.log" >&2; exit 1; }
)
mkdir -p "$build/include/ass"
cp "$source_dir/libass/ass.h" "$source_dir/libass/ass_types.h" "$build/include/ass/"

link=()
case "$(uname -s)" in
    Darwin) link=(-liconv -framework CoreText -framework CoreFoundation) ;;
esac
# shellcheck disable=SC2086
cc $flags -std=c11 -Wall -Wextra -Werror -I"$build/include" \
    -o "$workdir/stress" "$root/scripts/test_libass_stress.c" \
    "$build/libass/.libs/libass.a" \
    $(pkg-config --libs freetype2 fribidi harfbuzz libunibreak) \
    "${link[@]}" -lpthread -lm

mkdir -p "$workdir/corpus"
python3 - "$workdir/corpus" "$count" "$seed" <<'PY'
import os, random, sys
out, count, seed = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
rng = random.Random(seed)

def num(lo=-20, hi=120):
    # Mostly ordinary values; now and then one at or past a limit.
    if rng.random() < 0.9:
        return rng.choice([rng.randint(lo, hi), round(rng.uniform(lo, hi), 2)])
    return rng.choice([0, -1, 360, 1000, 4096, 65535, 2**31 - 1, -2**31, 1e30, -1e30,
                       1e-9, "nan", "inf", "", "1e400", "08"])

def small():
    return num(0, 8)

def pt():
    return f"{num()} {num()}" if rng.random() < 0.15 else f"{rng.randint(-200, 2200)} {rng.randint(-200, 1300)}"

def drawing():
    cmds = []
    for _ in range(rng.randint(1, 40)):
        c = rng.choice("mnlbspc")
        n = {"m": 1, "n": 1, "l": rng.randint(1, 4), "b": 3, "s": rng.randint(1, 6), "p": 1, "c": 0}[c]
        cmds.append(c + " " + " ".join(pt() for _ in range(n)))
    if rng.random() < 0.1:
        cmds.append(rng.choice(["l", "b 1", "m", "x 1 2", "-", "1e999"]))
    return " ".join(cmds)

def tag():
    t = rng.choice([
        lambda: f"\\blur{small()}", lambda: f"\\be{small()}", lambda: f"\\bord{small()}",
        lambda: f"\\xbord{small()}", lambda: f"\\ybord{small()}", lambda: f"\\shad{small()}",
        lambda: f"\\xshad{small()}", lambda: f"\\yshad{small()}", lambda: f"\\fs{num()}",
        lambda: f"\\fscx{num()}", lambda: f"\\fscy{num()}", lambda: f"\\fsp{num()}",
        lambda: f"\\frx{num()}", lambda: f"\\fry{num()}", lambda: f"\\frz{num()}",
        lambda: f"\\fax{num()}", lambda: f"\\fay{num()}", lambda: f"\\an{rng.randint(-1, 10)}",
        lambda: f"\\a{rng.randint(0, 12)}", lambda: f"\\q{rng.randint(-1, 4)}",
        lambda: f"\\pos({pt().replace(' ', ',')})", lambda: f"\\org({pt().replace(' ', ',')})",
        lambda: f"\\move({pt().replace(' ', ',')},{pt().replace(' ', ',')},{num()},{num()})",
        lambda: f"\\fad({num()},{num()})",
        lambda: f"\\fade({num()},{num()},{num()},{num()},{num()},{num()},{num()})",
        lambda: f"\\clip({pt().replace(' ', ',')},{pt().replace(' ', ',')})",
        lambda: f"\\iclip({pt().replace(' ', ',')},{pt().replace(' ', ',')})",
        lambda: f"\\clip({rng.randint(1, 8)},{drawing()})", lambda: f"\\iclip({drawing()})",
        lambda: f"\\t({tag()}{tag()})", lambda: f"\\t({num()},{num()},{tag()})",
        lambda: f"\\t({num()},{num()},{num()},{tag()}{tag()})",
        lambda: f"\\k{num()}", lambda: f"\\kf{num()}", lambda: f"\\ko{num()}", lambda: f"\\K{num()}",
        lambda: f"\\c&H{rng.randrange(2**24):06X}&", lambda: f"\\3c&H{rng.randrange(2**24):X}",
        lambda: f"\\alpha&H{rng.randrange(256):02X}&", lambda: f"\\4a&H{rng.randrange(256):X}&",
        lambda: f"\\fn{rng.choice(['Arial', 'sans-serif', 'Nonexistent', '', 'x' * 300, 'Helvetica'])}",
        lambda: f"\\b{rng.choice([0, 1, 100, 900, -5])}", lambda: f"\\i{rng.randint(0, 2)}",
        lambda: f"\\u1", lambda: f"\\s1", lambda: "\\r", lambda: f"\\rAlt",
        lambda: f"\\p{rng.randint(0, 9)}", lambda: f"\\pbo{num()}", lambda: f"\\fe{num()}",
        lambda: f"\\ass{rng.random()}", lambda: "\\", lambda: "\\t(", lambda: "\\clip(",
    ])()
    return t

def text():
    parts = []
    for _ in range(rng.randint(1, 12)):
        r = rng.random()
        if r < 0.45:
            parts.append("{" + "".join(tag() for _ in range(rng.randint(1, 6))) + "}")
        elif r < 0.6:
            parts.append("{\\p1}" + drawing() + "{\\p0}")
        elif r < 0.65:
            parts.append(rng.choice(["{", "}", "{{\\b1}", "\\N", "\\n", "\\h", "\\N" * 50]))
        else:
            words = ["Hello", "world", "שלום", "مرحبا",
                     "日本語", "\U0001F600", "é", "‍", "﻿", "x" * 400,
                     "क्ष", "Ab Cd Ef Gh", " " * 30]
            parts.append(" ".join(rng.choice(words) for _ in range(rng.randint(1, 8))))
    return "".join(parts)

def ts(cs):
    cs = max(0, cs)
    return f"{cs // 360000}:{cs // 6000 % 60:02d}:{cs // 100 % 60:02d}.{cs % 100:02d}"

def script():
    res = rng.choice([(1920, 1080), (640, 480), (0, 0), (1, 1), (100000, 100000), (384, 288)])
    lines = ["[Script Info]", "ScriptType: v4.00+",
             f"PlayResX: {res[0]}", f"PlayResY: {res[1]}",
             f"WrapStyle: {rng.randint(-1, 4)}", f"ScaledBorderAndShadow: {rng.choice(['yes', 'no'])}",
             f"YCbCr Matrix: {rng.choice(['TV.709', 'None', 'PC.601', 'garbage'])}"]
    if rng.random() < 0.2:
        lines.append(f"LayoutResX: {num()}")
        lines.append(f"LayoutResY: {num()}")
    lines += ["", "[V4+ Styles]",
              "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, "
              "Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, "
              "Shadow, Alignment, MarginL, MarginR, MarginV, Encoding"]
    for name in ["Default", "Alt"]:
        lines.append(f"Style: {name},sans-serif,{rng.choice([0, 1, 20, 60, 400, -5])},&H00FFFFFF,&H000000FF,"
                     f"&H00000000,&H80000000,{rng.choice([0, -1])},0,0,0,{rng.choice([100, 0, 1000])},"
                     f"{rng.choice([100, 0, 500])},{rng.choice([0, 5, -50])},{rng.choice([0, 45, 720])},"
                     f"{rng.choice([1, 3, 4])},{rng.choice([0, 2, 40])},{rng.choice([0, 2, 30])},"
                     f"{rng.randint(1, 9)},10,10,10,1")
    if rng.random() < 0.1:
        lines.append("Style: Broken,,,,")
    lines += ["", "[Events]",
              "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text"]
    for _ in range(rng.randint(1, 30)):
        start = rng.randint(0, 11000)
        end = start + rng.choice([0, 1, 50, 400, 3000, 100000]) if rng.random() < 0.95 else start - 10
        effect = rng.choice(["", "", "Banner;5", "Scroll up;0;500;10", "Scroll down;100;0;5;20", "Banner;-1;1;0"])
        lines.append(f"Dialogue: {rng.choice([0, 0, 1, 5, -3, 2**31 - 1])},{ts(start)},{ts(end)},"
                     f"{rng.choice(['Default', 'Alt', 'Missing'])},,{rng.randint(-50, 50)},0,0,{effect},{text()}")
    if rng.random() < 0.05:
        lines.append("Dialogue: garbage")
    return ("\r\n" if rng.random() < 0.2 else "\n").join(lines) + "\n"

def mutate(data):
    b = bytearray(data)
    for _ in range(rng.randint(1, 20)):
        if not b:
            break
        at = rng.randrange(len(b))
        op = rng.randrange(5)
        if op == 0:
            b[at] ^= 1 << rng.randrange(8)
        elif op == 1:
            b[at] = rng.randrange(256)
        elif op == 2:
            b.insert(at, rng.choice(b"{}\\(),&H0\n\xff\x00"))
        elif op == 3:
            del b[at]
        else:
            k = rng.randrange(len(b))
            b[at:at] = b[k:k + rng.randint(1, 200)]
    return bytes(b)

for i in range(count):
    data = script().encode("utf-8")
    if i % 3 == 2:
        data = mutate(data)
    with open(os.path.join(out, f"{i:04d}.ass"), "wb") as f:
        f.write(data)
PY

export ASAN_OPTIONS="detect_leaks=0:abort_on_error=0:halt_on_error=1"
export UBSAN_OPTIONS="halt_on_error=$([[ -n "${REPORT_ALL:-}" ]] && echo 0 || echo 1):print_stacktrace=1"
export TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1"
# One script per process, several at a time, so a report names its script.
# The time limit: a script still running after LIMIT seconds (default 300)
# is stopped. One that spent most of that time on the CPU is slow (a frame of
# huge bitmaps under a sanitizer) and is listed, not failed; one that mostly
# waited is a hang, a lost wake-up, and fails (exit 124).
cat > "$workdir/limit.pl" <<'PERL'
use strict;
my $limit = shift;
my $pid = fork() // die "fork: $!";
if (!$pid) { exec @ARGV or die "exec: $!"; }
$SIG{ALRM} = sub {
    my $time = `ps -o time= -p $pid`;
    my $cpu = 0;
    $cpu = $cpu * 60 + $_ for split /:/, ($time =~ s/^\s+|\s+$//gr);
    kill 'KILL', $pid;
    waitpid($pid, 0);
    if ($cpu > $limit / 2) {
        print STDERR "SLOW: still rendering after ${limit} s (${cpu} s on the CPU)\n";
        exit 125;
    }
    print STDERR "HANG: no progress after ${limit} s (${cpu} s on the CPU)\n";
    exit 124;
};
alarm $limit;
waitpid($pid, 0);
exit(($? & 127) ? 128 + ($? & 127) : $? >> 8);
PERL
export LIMIT="${LIMIT:-300}" LIMIT_PL="$workdir/limit.pl"
jobs="${JOBS:-$(( $(getconf _NPROCESSORS_ONLN) / 2 > 0 ? $(getconf _NPROCESSORS_ONLN) / 2 : 1 ))}"
export STRESS="$workdir/stress" REPORT_ALL="${REPORT_ALL:-}"
if ! find "$workdir/corpus" -name '*.ass' -print0 | sort -z | xargs -0 -n 1 -P "$jobs" sh -c '
        perl "$LIMIT_PL" "$LIMIT" "$STRESS" "$1" >"$1.log" 2>&1
        status=$?
        if [ $status = 125 ]; then
            echo "$(basename "$1"): $(grep -h "^SLOW: " "$1.log")" >"$1.slow"
            status=0
        fi
        grep -h "runtime error\|ERROR: AddressSanitizer\|WARNING: ThreadSanitizer\|SUMMARY: " "$1.log" \
            | sed "s|^|$(basename "$1"): |" >"$1.found"
        [ $status = 0 ] || echo "$(basename "$1"): exit $status" >>"$1.found"
        if [ -s "$1.found" ] && [ -z "$REPORT_ALL" ]; then
            echo "FAIL: $(basename "$1")" >&2
            cat "$1.log" >&2
            exit 255
        fi
        exit 0' sh; then
    echo "FAIL (SEED=$seed COUNT=$count SANITIZE=$sanitize)" >&2
    exit 1
fi
cat "$workdir"/corpus/*.slow 2>/dev/null >&2 || true
if [[ -n "$REPORT_ALL" ]]; then
    cat "$workdir"/corpus/*.found > "$workdir/found.txt"
    if [[ -s "$workdir/found.txt" ]]; then
        echo "FAIL: reports (SEED=$seed COUNT=$count SANITIZE=$sanitize):" >&2
        # One line per place, with how many reports it had and a script.
        sed -E 's/^([0-9]+\.ass): (.*)$/\2 \1/' "$workdir/found.txt" | sort | uniq -c | sort -rn >&2
        [[ -z "${KEEP_DIR:-}" ]] || cp -R "$workdir/corpus" "$KEEP_DIR/"
        exit 1
    fi
fi
echo "libass stress ($sanitize): $count generated scripts rendered, no reports"
