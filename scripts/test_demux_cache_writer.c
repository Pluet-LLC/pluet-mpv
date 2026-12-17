// Built and run by test_demux_cache_writer.sh against a libmpv with patch 0420.
// Shared bits of the cache-writer harnesses (libmpv client API).
// clock_gettime, CLOCK_MONOTONIC, SIGXFSZ and RLIMIT_FSIZE under -std=c11 on glibc.
#define _GNU_SOURCE
#include <mpv/client.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void check(int r, const char *what) {
    if (r < 0) { fprintf(stderr, "%s: %s\n", what, mpv_error_string(r)); exit(2); }
}
static double now_s(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}
static double getd(mpv_handle *h, const char *p, double def) {
    double v; return mpv_get_property(h, p, MPV_FORMAT_DOUBLE, &v) >= 0 ? v : def;
}
static int64_t geti(mpv_handle *h, const char *p, int64_t def) {
    int64_t v; return mpv_get_property(h, p, MPV_FORMAT_INT64, &v) >= 0 ? v : def;
}
static void sets(mpv_handle *h, const char *p, const char *v) {
    check(mpv_set_property_string(h, p, v), p);
}
// Regression tests for pluet-mpv 0420 (the demuxer's cache file written and
// read outside the demuxer lock): seeks into the cache, pruning, the disk
// cache turned off mid-file, a full storage, and the end of the file. The
// video is stepped frame by frame and each frame's picture hashed
// (screenshot-raw): every frame must be the one a plain decode with no cache
// gives at that time.
//
//   tests <clip> <cachedir> [0420]
#include <math.h>
#include <signal.h>
#include <sys/resource.h>

#define MAXF 20000
struct frames { int n; long long pts_ms[MAXF]; unsigned long long sum[MAXF]; };
static struct frames ref, f;
static int errors_retrieve, cache_stopped;

static void take_log(mpv_event *e) {
    if (e->event_id != MPV_EVENT_LOG_MESSAGE) return;
    struct mpv_event_log_message *m = e->data;
    if (strstr(m->text, "Failed to retrieve packet")) errors_retrieve++;
    if (strstr(m->text, "stops growing")) cache_stopped++;
}
static void pump(mpv_handle *h, double s) {
    double t0 = now_s();
    while (now_s() - t0 < s) take_log(mpv_wait_event(h, 0.01));
}
static mpv_handle *make(const char *cachedir, int disk, const char *extra[][2]) {
    mpv_handle *h = mpv_create();
    sets(h, "vo", "null"); sets(h, "ao", "null"); sets(h, "aid", "no");
    sets(h, "hwdec", "no"); sets(h, "hr-seek", "yes"); sets(h, "keep-open", "yes");
    sets(h, "pause", "yes");
    sets(h, "cache", disk >= 0 ? "yes" : "no");
    if (disk >= 0) {
        sets(h, "cache-on-disk", disk ? "yes" : "no");
        sets(h, "demuxer-cache-dir", cachedir);
    }
    for (int i = 0; extra && extra[i][0]; i++) sets(h, extra[i][0], extra[i][1]);
    check(mpv_initialize(h), "init");
    check(mpv_request_log_messages(h, "v"), "log");
    return h;
}
static void load(mpv_handle *h, const char *file) {
    const char *cmd[] = {"loadfile", file, NULL};
    check(mpv_command(h, cmd), "loadfile");
    for (;;) { mpv_event *e = mpv_wait_event(h, 5); take_log(e);
        if (e->event_id == MPV_EVENT_PLAYBACK_RESTART) break;
        if (e->event_id == MPV_EVENT_END_FILE) { fprintf(stderr, "load failed\n"); exit(2); } }
}
static unsigned long long frame_hash(mpv_handle *h) {
    const char *cmd[] = {"screenshot-raw", "video", NULL};
    mpv_node res;
    if (mpv_command_ret(h, cmd, &res) < 0) return 0;
    unsigned long long x = 1469598103934665603ULL;
    int64_t w = 0, hh = 0, stride = 0; struct mpv_byte_array *data = NULL;
    for (int i = 0; i < res.u.list->num; i++) {
        const char *k = res.u.list->keys[i]; mpv_node *v = &res.u.list->values[i];
        if (!strcmp(k, "w")) w = v->u.int64;
        else if (!strcmp(k, "h")) hh = v->u.int64;
        else if (!strcmp(k, "stride")) stride = v->u.int64;
        else if (!strcmp(k, "data")) data = v->u.ba;
    }
    if (data)
        for (int64_t y = 0; y < hh; y++) {
            const unsigned char *row = (const unsigned char *)data->data + y * stride;
            for (int64_t i = 0; i < w * 4; i++) { x ^= row[i]; x *= 1099511628211ULL; }
        }
    mpv_free_node_contents(&res);
    return x;
}
static void record(mpv_handle *h, struct frames *fr) {
    if (fr->n >= MAXF) return;
    fr->pts_ms[fr->n] = llround(getd(h, "time-pos", -1) * 1000);
    fr->sum[fr->n] = frame_hash(h);
    fr->n++;
}
// Steps [n] frames (or to the end), recording each. Returns 1 at the end.
static int step(mpv_handle *h, struct frames *fr, int n) {
    for (int i = 0; i < n; i++) {
        double before = getd(h, "time-pos", -1);
        const char *cmd[] = {"frame-step", NULL};
        check(mpv_command(h, cmd), "frame-step");
        double t0 = now_s(); int moved = 0;
        while (now_s() - t0 < 5) {
            take_log(mpv_wait_event(h, 0.005));
            int eof = 0; mpv_get_property(h, "eof-reached", MPV_FORMAT_FLAG, &eof);
            double t = getd(h, "time-pos", -1);
            if (t != before && t >= 0) { moved = 1; break; }
            if (eof) return 1;
        }
        if (!moved) return 1;
        record(h, fr);
    }
    return 0;
}
static void seek(mpv_handle *h, struct frames *fr, double to) {
    char s[32]; snprintf(s, sizeof s, "%.3f", to);
    const char *cmd[] = {"seek", s, "absolute+exact", NULL};
    check(mpv_command(h, cmd), "seek");
    for (double t0 = now_s(); now_s() - t0 < 10;) {
        mpv_event *e = mpv_wait_event(h, 0.05); take_log(e);
        if (e->event_id == MPV_EVENT_PLAYBACK_RESTART) break;
    }
    record(h, fr);
}
static int compare(const char *name, struct frames *fr, int min_frames) {
    int bad = 0, found = 0;
    for (int i = 0; i < fr->n; i++) {
        int j; for (j = 0; j < ref.n; j++) if (llabs(ref.pts_ms[j] - fr->pts_ms[i]) <= 1) break;
        if (j == ref.n) continue;
        found++;
        if (ref.sum[j] != fr->sum[i]) { if (bad < 5) fprintf(stderr, "  %s: frame at %lld ms differs\n", name, fr->pts_ms[i]); bad++; }
    }
    int ok = !bad && found >= min_frames && found == fr->n && !errors_retrieve;
    printf("%-26s %s  (%d frames checked, %d wrong, %d unmatched, %d cache read errors)\n",
           name, ok ? "PASS" : "FAIL", found, bad, fr->n - found, errors_retrieve);
    return ok;
}
static int64_t cache_file_bytes(mpv_handle *h) {
    mpv_node n; int64_t fc = -1;
    if (mpv_get_property(h, "demuxer-cache-state", MPV_FORMAT_NODE, &n) >= 0) {
        for (int i = 0; i < n.u.list->num; i++)
            if (!strcmp(n.u.list->keys[i], "file-cache-bytes")) fc = n.u.list->values[i].u.int64;
        mpv_free_node_contents(&n);
    }
    return fc;
}
static void begin(void) { memset(&f, 0, sizeof f); errors_retrieve = 0; cache_stopped = 0; }

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "tests <clip> <cachedir> [0420]\n"); return 2; }
    const char *file = argv[1], *dir = argv[2];
    int patched = argc > 3 && !strcmp(argv[3], "0420");
    int ok = 1;

    // Reference: every frame of the clip, no cache.
    mpv_handle *h = make(dir, -1, NULL);
    load(h, file); record(h, &ref); step(h, &ref, MAXF);
    mpv_terminate_destroy(h);
    double dur = ref.n ? ref.pts_ms[ref.n - 1] / 1000.0 : 0;
    printf("reference: %d frames, last at %.2f s\n", ref.n, dur);
    if (ref.n < 1000) { printf("FAIL: no reference\n"); return 1; }

    // 1. Seeks into the cache and the end: the whole clip read ahead into the
    // cache file, seeks back and forward inside it, stepping on to the end.
    {
        const char *x[][2] = {{"demuxer-readahead-secs", "1000"}, {"cache-secs", "1000"}, {NULL, NULL}};
        begin(); h = make(dir, 1, x); load(h, file);
        for (double t0 = now_s(); now_s() - t0 < 30 && getd(h, "demuxer-cache-time", 0) < dur - 0.5;) pump(h, 0.05);
        int64_t fc = cache_file_bytes(h);
        step(h, &f, 150); seek(h, &f, 3); step(h, &f, 100); seek(h, &f, 100.52); int end = step(h, &f, 1000);
        seek(h, &f, 50); step(h, &f, 60);
        mpv_terminate_destroy(h);
        printf("  cache file %lld bytes; stepped to the end: %s\n", (long long)fc, end ? "yes" : "no");
        ok &= compare("seek into the cache + EOF", &f, 500) && fc > 0 && end;
    }
    // 2. Pruning: limits so small that what is behind is dropped as it plays;
    // seeks back past it read the file again.
    {
        const char *x[][2] = {{"demuxer-readahead-secs", "20"}, {"cache-secs", "20"},
                              {"demuxer-max-bytes", "64KiB"}, {"demuxer-max-back-bytes", "16KiB"}, {NULL, NULL}};
        begin(); h = make(dir, 1, x); load(h, file);
        step(h, &f, 600); seek(h, &f, 2); step(h, &f, 100); seek(h, &f, 60); step(h, &f, 200);
        seek(h, &f, 58); step(h, &f, 100);
        mpv_terminate_destroy(h);
        ok &= compare("prune", &f, 500);
    }
    // 3. The cache on disk turned off mid-file: what was written stays
    // readable, what comes after is kept in memory.
    {
        const char *x[][2] = {{"demuxer-readahead-secs", "15"}, {"cache-secs", "15"}, {NULL, NULL}};
        begin(); h = make(dir, 1, x); load(h, file);
        pump(h, 0.5); step(h, &f, 250);
        int64_t before = cache_file_bytes(h);
        sets(h, "cache-on-disk", "no");
        step(h, &f, 500); seek(h, &f, 5); step(h, &f, 100); seek(h, &f, 25); step(h, &f, 100);
        seek(h, &f, 12); step(h, &f, 100);
        int64_t after = cache_file_bytes(h);
        mpv_terminate_destroy(h);
        printf("  cache file %lld bytes when turned off, %lld after\n", (long long)before, (long long)after);
        ok &= compare("disk cache off mid-file", &f, 500) && before > 0;
    }
    // 4. A full storage: the cache file may not grow past 512 KiB (the system
    // refuses the write, EFBIG). The file stops growing, once, and the video
    // plays on to the end, seeks back into what was written included.
    {
        struct rlimit old, lim; getrlimit(RLIMIT_FSIZE, &old);
        signal(SIGXFSZ, SIG_IGN);
        lim = old; lim.rlim_cur = 512 * 1024; setrlimit(RLIMIT_FSIZE, &lim);
        const char *x[][2] = {{"demuxer-readahead-secs", "1000"}, {"cache-secs", "1000"}, {NULL, NULL}};
        begin(); h = make(dir, 1, x); load(h, file);
        pump(h, 1); step(h, &f, 200); seek(h, &f, 1); step(h, &f, 100);
        seek(h, &f, 110); int end = step(h, &f, 1000);
        int64_t fc = cache_file_bytes(h);
        mpv_terminate_destroy(h);
        setrlimit(RLIMIT_FSIZE, &old);
        printf("  cache file %lld bytes; 'stops growing' logged %d time(s); stepped to the end: %s\n",
               (long long)fc, cache_stopped, end ? "yes" : "no");
        ok &= compare("full storage", &f, 300) && end && (!patched || cache_stopped == 1);
    }
    printf("%s\n", ok ? "ALL PASSED" : "SOME FAILED");
    return ok ? 0 : 1;
}
