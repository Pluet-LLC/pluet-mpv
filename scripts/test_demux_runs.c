// Built and run by test_demux_runs.sh against a libmpv with patch 0449: packets
// that follow one another in the cache file are kept as one entry. What comes
// out must be the same, to the byte: the sound a clip gives through the cache
// (read ahead while paused, so nearly all of it is kept in runs), after seeks
// into it and across ranges that join, decoded and as a passthrough stream,
// against the same played without a cache.
//
//   test <clip> <dir> <codec for --audio-spdif, or -> <bytes, see same_end()>
//        <most KiB the clip may hold in memory> [whole: no seeks (TrueHD's
//        passthrough frames after a seek depend on what came before them)]
#define _DEFAULT_SOURCE // usleep
#include <mpv/client.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int failures;
static void check(int r, const char *what)
{
    if (r < 0) { fprintf(stderr, "%s: %s\n", what, mpv_error_string(r)); exit(2); }
}
static void sets(mpv_handle *h, const char *p, const char *v)
{
    check(mpv_set_property_string(h, p, v), p);
}
static double getd(mpv_handle *h, const char *p, double def)
{
    double v; return mpv_get_property(h, p, MPV_FORMAT_DOUBLE, &v) >= 0 ? v : def;
}
static void expect(int ok, const char *what)
{
    printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}
static int read_errors;
static int wait_for(mpv_handle *h, int id, double secs)
{
    time_t end = time(NULL) + (time_t)secs + 1;
    while (time(NULL) < end) {
        mpv_event *e = mpv_wait_event(h, 0.2);
        if (e->event_id == MPV_EVENT_LOG_MESSAGE &&
            strstr(((struct mpv_event_log_message *)e->data)->text, "Failed to retrieve"))
            read_errors++;
        if (e->event_id == id) return 1;
    }
    return 0;
}
struct state { double fw, total; int low_seeks, ranges; double end; };
static struct state state(mpv_handle *h)
{
    struct state s = {0};
    mpv_node n;
    if (mpv_get_property(h, "demuxer-cache-state", MPV_FORMAT_NODE, &n) < 0) return s;
    for (int i = 0; i < n.u.list->num; i++) {
        const char *k = n.u.list->keys[i];
        mpv_node *v = &n.u.list->values[i];
        if (!strcmp(k, "fw-bytes")) s.fw = v->u.int64;
        if (!strcmp(k, "total-bytes")) s.total = v->u.int64;
        if (!strcmp(k, "debug-low-level-seeks")) s.low_seeks = v->u.int64;
        if (!strcmp(k, "seekable-ranges")) s.ranges = v->u.list->num;
        if (!strcmp(k, "cache-end") && v->format == MPV_FORMAT_DOUBLE) s.end = v->u.double_;
    }
    mpv_free_node_contents(&n);
    return s;
}
static void cached_to(mpv_handle *h, double to)
{
    for (int i = 0; i < 60; i++) {
        mpv_event *e = mpv_wait_event(h, 0.1);
        for (; e->event_id; e = mpv_wait_event(h, 0)) {}
        if (getd(h, "demuxer-cache-time", 0) >= to) return;
    }
    fprintf(stderr, "the cache did not reach %.1f: %.1f\n", to,
            getd(h, "demuxer-cache-time", 0));
    fprintf(stderr, "%s\n", mpv_get_property_string(h, "demuxer-cache-state"));
    exit(2);
}
static mpv_handle *make(const char *pcm, const char *dir, const char *spdif, const char *end)
{
    mpv_handle *h = mpv_create();
    sets(h, "vo", "null"); sets(h, "hwdec", "no"); sets(h, "ao", "pcm");
    sets(h, "ao-pcm-file", pcm); sets(h, "ao-pcm-waveheader", "no");
    sets(h, "audio-channels", "5.1,stereo");
    sets(h, "untimed", "yes"); sets(h, "hr-seek", "yes"); sets(h, "pause", "yes");
    sets(h, "sid", "no"); sets(h, "keep-open", "no");
    if (strcmp(spdif, "-")) sets(h, "audio-spdif", spdif);
    if (end) sets(h, "end", end);
    if (dir) {
        sets(h, "cache", "yes"); sets(h, "cache-on-disk", "yes");
        sets(h, "demuxer-cache-dir", dir); sets(h, "cache-secs", "1000"); sets(h, "demuxer-readahead-secs", "1000");
        sets(h, "demuxer-seekable-cache", "yes");
    } else {
        sets(h, "cache", "no");
    }
    check(mpv_initialize(h), "init");
    check(mpv_request_log_messages(h, getenv("LOG") ? "v" : "warn"), "log");
    return h;
}
static void load(mpv_handle *h, const char *clip)
{
    const char *cmd[] = {"loadfile", clip, NULL};
    check(mpv_command(h, cmd), "loadfile");
    if (!wait_for(h, MPV_EVENT_PLAYBACK_RESTART, 20)) { fprintf(stderr, "no start\n"); exit(2); }
}
static void seek(mpv_handle *h, double to)
{
    char at[32]; snprintf(at, sizeof at, "%.6f", to);
    const char *cmd[] = {"seek", at, "absolute+exact", NULL};
    check(mpv_command(h, cmd), "seek");
    if (!wait_for(h, MPV_EVENT_PLAYBACK_RESTART, 20)) { fprintf(stderr, "no seek\n"); exit(2); }
}
static void play_out(mpv_handle *h)
{
    sets(h, "pause", "no");
    if (!wait_for(h, MPV_EVENT_END_FILE, 60)) { fprintf(stderr, "no end\n"); exit(2); }
    mpv_terminate_destroy(h);
}
static char *slurp(const char *f, size_t *len)
{
    struct stat st; if (stat(f, &st)) { perror(f); exit(2); }
    char *b = malloc(st.st_size + 1); FILE *in = fopen(f, "rb");
    *len = fread(b, 1, st.st_size, in); fclose(in);
    return b;
}
// The end of [got] is [want]: what was written before the last seek precedes it.
// Where a seek's sound is cut is a matter of the timestamps of the packet the
// decoding began with, which Matroska rounds to a millisecond: [slack] bytes at
// its start may be missing. Everything after it is the same.
static int same_end(const char *got, const char *want, size_t *n, size_t slack)
{
    size_t a, b, same = 0;
    char *x = slurp(got, &a), *y = slurp(want, &b);
    for (; same < a && same < b && x[a - 1 - same] == y[b - 1 - same]; same++) {}
    int ok = b > 1000 && same + slack >= b;
    if (!ok)
        printf("        (%zu bytes for %zu, the last %zu the same)\n", a, b, same);
    *n = same; free(x); free(y);
    return ok;
}

// What the cache file in [dir] takes there.
static double file_on_disk(const char *dir)
{
    double all = 0;
    struct dirent *e;
    DIR *d = opendir(dir);
    while (d && (e = readdir(d))) {
        char f[1200]; struct stat st;
        snprintf(f, sizeof f, "%s/%s", dir, e->d_name);
        if (strstr(e->d_name, "mpv-cache") && !stat(f, &st)) all += st.st_blocks * 512.0;
    }
    if (d) closedir(d);
    return all;
}

int main(int argc, char **argv)
{
    const char *clip = argv[1], *dir = argv[2], *spdif = argv[3];
    char ref[600], got[600], msg[200];
    snprintf(ref, sizeof ref, "%s/ref.pcm", dir);
    snprintf(got, sizeof got, "%s/got.pcm", dir);
    size_t n, slack = strtoul(argv[4], NULL, 10);

    // The whole clip.
    mpv_handle *h = make(ref, NULL, spdif, NULL); load(h, clip); play_out(h);
    h = make(got, dir, spdif, NULL); load(h, clip);
    double dur = getd(h, "duration", 0);
    cached_to(h, dur - 1);
    struct state s = state(h);
    play_out(h);
    int ok = same_end(got, ref, &n, 0);
    snprintf(msg, sizeof msg, "all of it, from the cache: %zu bytes (%.0f KiB held for %.0f s)",
             n, s.total / 1024, dur);
    expect(ok, msg);
    snprintf(msg, sizeof msg, "within %s KiB", argv[5]);
    expect(s.total <= strtod(argv[5], NULL) * 1024, msg);
    if (argc > 6)
        return failures != 0;

    // Seeks inside what is cached: exact ones, at places no packet begins.
    double at[] = {dur * 0.61 + 0.0137, dur * 0.2 + 0.1, dur * 0.83 + 0.0071, 1.2345};
    for (int i = 0; i < 4; i++) {
        h = make(ref, NULL, spdif, NULL); load(h, clip); seek(h, at[i]); play_out(h);
        h = make(got, dir, spdif, NULL); load(h, clip);
        cached_to(h, dur - 1);
        int before = state(h).low_seeks;
        seek(h, dur * 0.5); seek(h, at[i]);
        int in_cache = state(h).low_seeks == before;
        play_out(h);
        snprintf(msg, sizeof msg, "a seek to %.4f inside it", at[i]);
        expect(same_end(got, ref, &n, slack) && in_cache, msg);
    }

    // Two ranges that grow together: the end is cached first, then the start
    // up to it. Played through the seam. (How far each is read by the time of
    // the next seek is the machine's to say: again if they had not met.)
    h = make(ref, NULL, spdif, NULL); load(h, clip); seek(h, 2); play_out(h);
    int met = 0;
    for (int i = 0; i < 5 && !met; i++) {
        h = make(got, dir, spdif, NULL); sets(h, "cache-secs", "6"); sets(h, "demuxer-readahead-secs", "6"); load(h, clip);
        cached_to(h, 5);
        seek(h, dur * 0.6); cached_to(h, dur * 0.6 + 4);
        seek(h, 2);
        sets(h, "cache-secs", "1000"); sets(h, "demuxer-readahead-secs", "1000");
        cached_to(h, dur - 1);
        met = state(h).ranges == 1;
        play_out(h);
        ok = same_end(got, ref, &n, slack);
        snprintf(msg, sizeof msg, "through where two cached ranges %s", met ? "met" : "had not met yet");
        expect(ok, msg);
    }
    expect(met, "two ranges met");

    // All of it dropped (drop-buffers: the app is left alone): the file's
    // space goes back to the system, and playback goes on as if it was never
    // there, reading into the file again. While it reads and once it is done.
    for (int i = 0; i < 6; i++) {
        double to = dur * 0.3;
        h = make(ref, NULL, spdif, NULL); load(h, clip); seek(h, to); play_out(h);
        h = make(got, dir, spdif, NULL); sets(h, "demuxer-cache-unlink-files", "whendone"); load(h, clip);
        cached_to(h, i % 2 ? dur - 1 : 3);
        double was = file_on_disk(dir);
        sets(h, "cache-secs", "1"); sets(h, "demuxer-readahead-secs", "1");
        const char *drop[] = {"drop-buffers", NULL};
        check(mpv_command(h, drop), "drop-buffers");
        seek(h, to);
        for (int w = 0; w < 50 && i % 2 && file_on_disk(dir) > was / 3; w++) usleep(20000);
        double is = file_on_disk(dir);
        sets(h, "cache-secs", "1000"); sets(h, "demuxer-readahead-secs", "1000");
        cached_to(h, dur - 1);
        play_out(h);
        ok = same_end(got, ref, &n, slack);
        snprintf(msg, sizeof msg, "dropped %s: the file %.0f KiB, then %.0f; the same after it",
                 i % 2 ? "when all was read" : "while it reads", was / 1024, is / 1024);
        expect(ok && was > 0 && (i % 2 == 0 || is < was / 3), msg);
    }

    expect(read_errors == 0, "nothing of the file failed to be read");
    return failures != 0;
}
