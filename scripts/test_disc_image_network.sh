#!/usr/bin/env bash
# A disc:// image from a server (mpv 0429). Compiles demux.c's data_stream()
# and demux_stream_failed() and disc_image_open()'s image_opened() out of the
# patched tree and checks that a disc read through a stream goes by that
# stream: its failure is the file's, and what playback has ahead is told to
# it; any other file goes by its own.
# Usage: test_disc_image_network.sh [patched-mpv]
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv linux "$source_dir")
fi
E="$root/scripts/extract.py"
python3 "$E" symbol "$source_dir/demux/demux.c" "$workdir/disc.inc" --fn data_stream
python3 "$E" range "$source_dir/demux/demux.c" "$workdir/failed.inc" \
    --first 'bool demux_stream_failed(struct demuxer *demuxer)' \
    --last 'bool demux_stream_is_selected(struct sh_stream *stream)'
python3 "$E" range "$source_dir/demux/demux.c" "$workdir/start.inc" \
    --first 'void demux_start_thread(struct demuxer *demuxer)' \
    --last 'void demux_stop_thread(struct demuxer *demuxer)'
python3 "$E" symbol "$source_dir/stream/stream_disc_image.c" "$workdir/disc.inc" --append --fn image_opened
cat > "$workdir/test.c" <<'C'
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
typedef struct stream {
    bool is_network, streaming;
    atomic_bool io_failed;
    struct stream *source;
    int (*has_ahead)(void *ctx, double *secs);
    void *has_ahead_ctx;
    double (*ahead_wanted)(void *ctx);
    double (*read_until)(void *ctx);
} stream_t;
struct demux_internal;
struct demuxer { struct stream *stream; struct demux_internal *in; };
struct demux_internal { struct demuxer *d_thread, *d_user; bool threading; int thread; };
enum { STREAM_OK = 1 };
#define mp_assert(x) ((void)(x))
static int stream_has_ahead(void *ctx, double *secs) { (void)ctx; (void)secs; return 1; }
static double stream_ahead_wanted(void *ctx) { (void)ctx; return 0; }
static double stream_read_until(void *ctx) { (void)ctx; return 0; }
static void demux_thread(void *ctx) { (void)ctx; }
static int mp_thread_create(int *t, void (*fn)(void *), void *ctx) { (void)t; (void)fn; (void)ctx; return 0; }
#include "disc.inc"
#include "failed.inc"
#include "start.inc"
static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
int main(void)
{
    // An image a server sends, inside a disc's stream.
    stream_t image = {.is_network = true, .streaming = true}, disc = {0};
    CHECK(image_opened(&disc, &image) == STREAM_OK);
    struct demuxer d = {.stream = &disc};
    struct demux_internal in = {.d_thread = &d, .d_user = &d};
    d.in = &in;
    CHECK(disc.streaming);
    demux_start_thread(&d);
    CHECK(image.has_ahead == stream_has_ahead && image.has_ahead_ctx == &in);
    CHECK(image.ahead_wanted && image.read_until);
    CHECK(!demux_stream_failed(&d));
    atomic_store(&image.io_failed, true);
    CHECK(demux_stream_failed(&d));

    // An image on this machine.
    stream_t local = {0}, disc2 = {0};
    image_opened(&disc2, &local);
    d.stream = &disc2;
    in.threading = false;
    demux_start_thread(&d);
    CHECK(!disc2.streaming && !local.has_ahead);

    // A plain file of a server's: its own stream, as before.
    stream_t file = {.is_network = true, .streaming = true};
    d.stream = &file;
    in.threading = false;
    demux_start_thread(&d);
    CHECK(file.has_ahead == stream_has_ahead);
    atomic_store(&file.io_failed, true);
    CHECK(demux_stream_failed(&d));
    d.stream = NULL;
    CHECK(!demux_stream_failed(&d));
    puts(failures ? "disc image network: FAILED" : "disc image network: passed");
    return failures != 0;
}
C
cc -std=c11 -Wall -Werror -I"$workdir" "$workdir/test.c" -o "$workdir/test"
"$workdir/test"
