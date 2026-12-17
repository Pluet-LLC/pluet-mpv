#!/usr/bin/env bash
# mpv patch 0318 (stream/http_parallel.c): one http(s) file through several
# connections. Builds the patched FFmpeg's http and tcp protocols for the host
# (as test_http_persistent.sh does) and runs test_http_parallel.c against
# rate-limited HTTP/1.1 servers on loopback; prints the measured speedup.
# Then builds it again with ThreadSanitizer and runs a walk of seeks with it:
# a worker's connection and where it stands, which the other workers and a
# seek read under the lock, must change under it too. The flags interrupt
# callbacks poll without the lock (volatile, as FFmpeg's interrupt callbacks
# are everywhere in mpv) are left out of that check.
# Usage: test_http_parallel.sh [patched-mpv] [patched-ffmpeg]
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
mpv_dir="${1:-}"
ffmpeg_dir="${2:-}"
if [[ -z "$mpv_dir" ]]; then
    mpv_dir="$workdir/mpv"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$mpv_dir")
fi
if [[ -z "$ffmpeg_dir" ]]; then
    ffmpeg_dir="$workdir/ffmpeg"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg apple "$ffmpeg_dir")
fi
ffmpeg_dir="$(cd "$ffmpeg_dir" && pwd)"
build="$workdir/build"
mkdir -p "$build"
(cd "$build" && "$ffmpeg_dir/configure" --disable-everything --disable-programs --disable-doc \
    --disable-autodetect --disable-asm --disable-avdevice --disable-avfilter \
    --disable-swscale --disable-swresample \
    --enable-protocol=http --enable-protocol=tcp >"$workdir/configure.log" 2>&1) \
    || { cat "$workdir/configure.log"; exit 1; }
make -C "$build" -j"$(getconf _NPROCESSORS_ONLN)" libavformat/libavformat.a libavcodec/libavcodec.a \
    libavutil/libavutil.a >"$workdir/make.log" 2>&1 || { tail -50 "$workdir/make.log"; exit 1; }
cc -O2 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare -pthread \
    -I"$build" -I"$ffmpeg_dir" -I"$mpv_dir" -o "$workdir/test" "$root/scripts/test_http_parallel.c" \
    "$mpv_dir/stream/http_parallel.c" \
    "$build/libavformat/libavformat.a" "$build/libavcodec/libavcodec.a" "$build/libavutil/libavutil.a" \
    -lm -lpthread
perl -e 'alarm 900; exec @ARGV' "$workdir/test"
# check_stalls() on the state the silent server's read hung in (0416): what
# came in the ms a request was made is not heard after it.
cc -O2 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare -pthread \
    -I"$build" -I"$ffmpeg_dir" -I"$mpv_dir" -o "$workdir/test-heard" "$root/scripts/test_http_parallel_heard.c" \
    "$build/libavformat/libavformat.a" "$build/libavcodec/libavcodec.a" "$build/libavutil/libavutil.a" \
    -lm -lpthread
"$workdir/test-heard"
# fetch() on a connection turned down in the ms it asked in (0333): bytes of
# another connection count as sent meanwhile only when they came after the
# request.
cc -O2 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare -pthread \
    -I"$build" -I"$ffmpeg_dir" -I"$mpv_dir" -o "$workdir/test-refused" "$root/scripts/test_http_parallel_refused.c" \
    "$build/libavformat/libavformat.a" "$build/libavcodec/libavcodec.a" "$build/libavutil/libavutil.a" \
    -lm -lpthread
perl -e 'alarm 60; exec @ARGV' "$workdir/test-refused"
# The interrupt flags FFmpeg's I/O polls through these callbacks are left out
# of the check. clang leaves the callbacks uninstrumented and reports without
# symbols: on macOS the runtime symbolizes through atos, which can hang where
# it may not start one (it hung this run for good), and a suppression by
# function name needs the symbols. Elsewhere a suppression file does it.
tsan_flags=()
tsan_options="exitcode=66"
cat > "$workdir/tsan.supp" <<'SUPP'
race:worker_interrupt
race:primary_interrupt
race:cancelled_cb
SUPP
if cc --version 2>/dev/null | grep -qi clang; then
    cat > "$workdir/tsan.ignore" <<'IGNORE'
fun:worker_interrupt
fun:primary_interrupt
fun:cancelled_cb
IGNORE
    tsan_flags+=("-fsanitize-ignorelist=$workdir/tsan.ignore")
    tsan_options+=" symbolize=0"
else
    tsan_options+=" suppressions=$workdir/tsan.supp"
fi
cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare -pthread \
    -fsanitize=thread "${tsan_flags[@]}" -I"$build" -I"$ffmpeg_dir" -I"$mpv_dir" -o "$workdir/test-tsan" \
    "$root/scripts/test_http_parallel.c" "$mpv_dir/stream/http_parallel.c" \
    "$build/libavformat/libavformat.a" "$build/libavcodec/libavcodec.a" "$build/libavutil/libavutil.a" \
    -lm -lpthread
# Never without an end: a run that does not finish in ten minutes has failed.
TSAN_OPTIONS="$tsan_options" perl -e 'alarm 600; exec @ARGV' "$workdir/test-tsan" races \
    || { echo "FAIL: ThreadSanitizer found a race (or the walk failed or did not end)"; exit 1; }
echo "http parallel: no races"
