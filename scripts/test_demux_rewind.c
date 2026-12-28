// Built and run by test_demux_rewind.sh against a libmpv with patch 0426: a
// TV channel's rewind (an unseekable stream, --force-seekable, the cache on
// disk). The stream comes through a pipe; the video is stepped frame by frame
// and each picture hashed: it must be the one a plain decode of the clip gives
// at that time, whatever was pruned, written over or seeked in between.
//
//   test <clip.ts> <cachedir>             the tests
//   test - <cachedir> soak                a long channel, from stdin and as
//                                         fast as it goes: what it took
#define _GNU_SOURCE
#include <mpv/client.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#define MIB (1024.0 * 1024.0)
#define MAXF 20000
struct frames { int n; long long pts_ms[MAXF]; unsigned long long sum[MAXF]; char stepped[MAXF];
                unsigned long long end; };  // the picture it ended on
static struct frames ref, f;
static int read_errors, stopped;
static int failures;

static void check(int r, const char *what)
{
    if (r < 0) { fprintf(stderr, "%s: %s\n", what, mpv_error_string(r)); exit(2); }
}
static double now_s(void)
{
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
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
static void take_log(mpv_event *e)
{
    if (e->event_id != MPV_EVENT_LOG_MESSAGE) return;
    const char *text = ((struct mpv_event_log_message *)e->data)->text;
    if (strstr(text, "Failed to retrieve packet")) read_errors++;
    if (strstr(text, "stops growing")) stopped++;
}

struct state { double file, total, start, end; int low_seeks; };
static struct state cache_state(mpv_handle *h)
{
    struct state s = {-1, -1, -1, -1, 0};
    mpv_node n;
    if (mpv_get_property(h, "demuxer-cache-state", MPV_FORMAT_NODE, &n) < 0)
        return s;
    for (int i = 0; i < n.u.list->num; i++) {
        const char *k = n.u.list->keys[i];
        mpv_node *v = &n.u.list->values[i];
        if (!strcmp(k, "file-cache-bytes")) s.file = v->u.int64;
        if (!strcmp(k, "total-bytes")) s.total = v->u.int64;
        if (!strcmp(k, "debug-low-level-seeks")) s.low_seeks = v->u.int64;
        if (!strcmp(k, "seekable-ranges") && v->u.list->num) {
            mpv_node *r = &v->u.list->values[0];
            for (int j = 0; j < r->u.list->num; j++) {
                if (!strcmp(r->u.list->keys[j], "start")) s.start = r->u.list->values[j].u.double_;
                if (!strcmp(r->u.list->keys[j], "end")) s.end = r->u.list->values[j].u.double_;
            }
        }
    }
    mpv_free_node_contents(&n);
    return s;
}

// The channel: the clip through a pipe.
struct feed { const char *file; int fd; pthread_t thread; };
static void *feed_thread(void *arg)
{
    struct feed *fd = arg;
    static char buf[188 * 256];
    int in = open(fd->file, O_RDONLY);
    for (ssize_t r; (r = read(in, buf, sizeof(buf))) > 0;) {
        for (ssize_t w = 0; w < r;) {
            ssize_t x = write(fd->fd, buf + w, r - w);
            if (x <= 0) goto done;
            w += x;
        }
    }
done:
    close(in);
    close(fd->fd);
    return NULL;
}
static char url[32];
static struct feed channel;
static void tune(const char *file)
{
    int p[2];
    if (pipe(p)) exit(2);
    snprintf(url, sizeof url, "fdclose://%d", p[0]);
    channel = (struct feed){file, p[1]};
    pthread_create(&channel.thread, NULL, feed_thread, &channel);
}

static mpv_handle *make(const char *dir, const char *extra[][2])
{
    mpv_handle *h = mpv_create();
    sets(h, "vo", "null"); sets(h, "ao", "null"); sets(h, "hwdec", "no");
    sets(h, "untimed", "yes"); sets(h, "speed", "100"); sets(h, "ao-null-untimed", "yes");
    sets(h, "hr-seek", "yes"); sets(h, "keep-open", "yes"); sets(h, "pause", "yes");
    if (dir) {
        sets(h, "cache", "yes"); sets(h, "cache-on-disk", "yes");
        sets(h, "demuxer-cache-dir", dir);
        sets(h, "demuxer-seekable-cache", "yes"); sets(h, "force-seekable", "yes");
        sets(h, "cache-secs", "3"); sets(h, "demuxer-readahead-secs", "3");
    }
    for (int i = 0; extra && extra[i][0]; i++) {
        if (mpv_set_property_string(h, extra[i][0], extra[i][1]) < 0)
            printf("  (this engine has no --%s)\n", extra[i][0]);
    }
    check(mpv_initialize(h), "init");
    check(mpv_request_log_messages(h, getenv("LOG") ? "v" : "warn"), "log");
    return h;
}
static void load(mpv_handle *h, const char *file)
{
    const char *cmd[] = {"loadfile", file, NULL};
    check(mpv_command(h, cmd), "loadfile");
    for (;;) {
        mpv_event *e = mpv_wait_event(h, 5); take_log(e);
        if (e->event_id == MPV_EVENT_PLAYBACK_RESTART) break;
        if (e->event_id == MPV_EVENT_END_FILE) { fprintf(stderr, "load failed\n"); exit(2); }
    }
}
static unsigned long long frame_hash(mpv_handle *h)
{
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
    for (int64_t y = 0; data && y < hh; y++) {
        const unsigned char *row = (const unsigned char *)data->data + y * stride;
        for (int64_t i = 0; i < w * 4; i++) { x ^= row[i]; x *= 1099511628211ULL; }
    }
    mpv_free_node_contents(&res);
    return x;
}
static void record(mpv_handle *h, struct frames *fr)
{
    if (fr->n >= MAXF) return;
    fr->pts_ms[fr->n] = llround(getd(h, "time-pos", -1) * 1000);
    fr->sum[fr->n] = frame_hash(h);
    fr->n++;
}
static double most_file, most_total;
// Steps [n] frames, recording each. Returns 1 at the end.
static int step(mpv_handle *h, struct frames *fr, int n)
{
    for (int i = 0; i < n; i++) {
        double before = getd(h, "time-pos", -1);
        const char *cmd[] = {"frame-step", NULL};
        check(mpv_command(h, cmd), "frame-step");
        double t0 = now_s(); int moved = 0;
        while (now_s() - t0 < 5) {
            take_log(mpv_wait_event(h, 0.002));
            int eof = 0; mpv_get_property(h, "eof-reached", MPV_FORMAT_FLAG, &eof);
            double t = getd(h, "time-pos", -1);
            if (eof) { fr->end = frame_hash(h); return 1; }
            // Once the last picture has been shown mpv's time is the sound's,
            // until that ends too: the time moves with no new picture. A step
            // that showed one pauses again; past the last it runs on to the
            // end, or mpv pauses it with sound left (handle_sstep()). Its time
            // is then the last sound's less what is still to be heard, up to
            // 0.2 s, which at this speed are 20 s: anywhere (finish()).
            int paused = 0; mpv_get_property(h, "pause", MPV_FORMAT_FLAG, &paused);
            if (t == before || t < 0 || !paused) continue;
            // (Paused at the end, --keep-open, not by a picture.)
            mpv_get_property(h, "eof-reached", MPV_FORMAT_FLAG, &eof);
            if (eof) { fr->end = frame_hash(h); return 1; }
            moved = 1; break;
        }
        if (!moved) { fr->end = frame_hash(h); return 1; }
        record(h, fr);
        if (fr->n <= MAXF) fr->stepped[fr->n - 1] = 1;
        struct state s = cache_state(h);
        most_file = fmax(most_file, s.file); most_total = fmax(most_total, s.total);
    }
    return 0;
}
// Steps to the end: the clip's last picture is on the screen then. (Its time can
// still be the sound's, as above.)
static int step_to_end(mpv_handle *h, struct frames *fr)
{
    return step(h, fr, MAXF) && fr->end == ref.sum[ref.n - 1];
}
// The cache's state once it has a stretch to seek in. Where all of its sound has
// been read there is none, nor a start or an end to seek past, until more has
// played.
static struct state cache_stretch(mpv_handle *h, struct frames *fr)
{
    struct state s = cache_state(h);
    for (int i = 0; i < 250 && s.end < 0 && !step(h, fr, 1); i++) s = cache_state(h);
    expect(s.end > s.start && s.start >= 0, "the cache has a stretch to seek in");
    return s;
}
// Seeks and says where it came out; < 0: it didn't in 5 s.
static double seek(mpv_handle *h, struct frames *fr, double to)
{
    char s[32]; snprintf(s, sizeof s, "%.3f", to);
    const char *cmd[] = {"seek", s, "absolute+exact", NULL};
    check(mpv_command(h, cmd), "seek");
    for (double t0 = now_s(); now_s() - t0 < 5;) {
        mpv_event *e = mpv_wait_event(h, 0.05); take_log(e);
        if (e->event_id == MPV_EVENT_PLAYBACK_RESTART) {
            record(h, fr);
            return getd(h, "time-pos", -1);
        }
    }
    return -1;
}
static void pump(mpv_handle *h, double s)
{
    for (double t0 = now_s(); now_s() - t0 < s;) take_log(mpv_wait_event(h, 0.01));
}
static void begin(const char *name)
{
    printf("%s\n", name); fflush(stdout);
    memset(&f, 0, sizeof f); read_errors = stopped = 0; most_file = most_total = 0;
}
static void finish(mpv_handle *h, int min_frames)
{
    mpv_terminate_destroy(h);
    pthread_join(channel.thread, NULL);
    int bad = 0, found = 0, missing = 0, last = -1;
    for (int i = 0; i < f.n; i++) {
        int j; for (j = 0; j < ref.n; j++) if (llabs(ref.pts_ms[j] - f.pts_ms[i]) <= 1) break;
        // The last picture may be read with the sound's time (step()): it is
        // that one by its pixels, and nothing came after it.
        if (j == ref.n && i == f.n - 1 && f.sum[i] == ref.sum[ref.n - 1]) j = ref.n - 1;
        // Nor is a step past the last picture another one, whatever the time:
        // that was the picture before, and no other looks like it (main()).
        if (last == ref.n - 1 && f.sum[i] == ref.sum[ref.n - 1]) j = ref.n - 1;
        if (j == ref.n) {
            printf("  picture %d at %lld ms isn't one of the clip's\n", i, (long long)f.pts_ms[i]);
            continue;
        }
        found++;
        // One step, one picture on: none left out.
        if (f.stepped[i] && last >= 0 && j != last + 1 && !(j == last && j == ref.n - 1)) {
            printf("  picture %d at %lld ms: %d left out before it\n", i, (long long)f.pts_ms[i], j - last - 1);
            missing++;
        }
        last = j;
        if (ref.sum[j] != f.sum[i])
            printf("  picture %d at %lld ms isn't the clip's there\n", i, (long long)f.pts_ms[i]);
        bad += ref.sum[j] != f.sum[i];
    }
    // (The end can come with the last picture itself, not stepped to.)
    expect(last >= ref.n - 2 && f.end == ref.sum[ref.n - 1], "it ends on the clip's last picture");
    char what[160];
    snprintf(what, sizeof what, "%d pictures right, %d wrong, %d unknown, %d steps with one left out, %d read errors",
             found - bad, bad, f.n - found, missing, read_errors);
    expect(!bad && !missing && found == f.n && found >= min_frames && !read_errors, what);
}

static int soak(const char *dir)
{
    const char *x[][2] = {{"cache-on-disk-max-bytes", "64MiB"}, 
        {"vd-lavc-skipframe", "nonkey"}, {"demuxer-max-back-bytes", getenv("BACK") ? getenv("BACK") : "50MiB"},
        {"pause", "no"}, {NULL, NULL}};
    mpv_handle *h = make(dir, x);
    const char *cmd[] = {"loadfile", "fd://0", NULL};
    check(mpv_command(h, cmd), "loadfile");
    double at = 0;
    for (;;) {
        mpv_event *e = mpv_wait_event(h, 0.2); take_log(e);
        at = getd(h, "time-pos", at);
        if (getenv("LOG")) printf("%.1f %.1f %.1f\n", at, most_file / MIB, most_total / MIB);
        struct state t = cache_state(h);
        most_file = fmax(most_file, t.file); most_total = fmax(most_total, t.total);
        int eof = 0; mpv_get_property(h, "eof-reached", MPV_FORMAT_FLAG, &eof);
        if (eof || e->event_id == MPV_EVENT_END_FILE) break;
    }
    struct rusage u; getrusage(RUSAGE_SELF, &u);
#ifdef __APPLE__
    double rss = u.ru_maxrss / MIB;
#else
    double rss = u.ru_maxrss / 1024.0;
#endif
    printf("%.0f s of a channel: cache file %.1f MB at most, packets in memory %.1f MB at most, "
           "process %.0f MB\n", at, most_file / MIB, most_total / MIB, rss);
    mpv_terminate_destroy(h);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    const char *clip = argv[1], *dir = argv[2];
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 3) return soak(dir);

    // Without its sound, so that every time is a picture's own.
    const char *silent[][2] = {{"aid", "no"}, {NULL, NULL}};
    mpv_handle *h = make(NULL, silent);
    load(h, clip); record(h, &ref); step(h, &ref, MAXF);
    mpv_terminate_destroy(h);
    double t0 = ref.pts_ms[0] / 1000.0, dur = ref.pts_ms[ref.n - 1] / 1000.0;
    printf("reference: %d frames, %.2f to %.2f s\n", ref.n, t0, dur);
    expect(ref.n == 2500, "every picture of the clip once (100 s at 25 a second)");
    if (ref.n < 1000) return 1;
    int alike = 0;
    for (int i = 0; i < ref.n - 1; i++) alike += ref.sum[i] == ref.sum[ref.n - 1];
    expect(!alike, "no other picture looks like the last");

    {
        begin("a limit of 6 MiB: the file goes round, the last stretch can be seen again");
        // The sound output's usual 0.2 s are 20 s of the channel at this speed,
        // more than 6 MiB hold: the sound would be read that far ahead of the
        // picture and leave the cache no stretch to seek in.
        const char *x[][2] = {{"cache-on-disk-max-bytes", "6MiB"}, {"audio-buffer", "0.02"}, {NULL, NULL}};
        h = make(dir, x); tune(clip); load(h, url); record(h, &f);
        step(h, &f, 1200);
        struct state s = cache_state(h);
        double at = getd(h, "time-pos", -1);
        printf("  at %.1f s, kept %.1f to %.1f s, file %.2f MiB\n", at, s.start, s.end, s.file / MIB);
        expect(s.file > 4 * MIB && s.file <= 6 * MIB, "the file is within its limit and used");
        expect(at - s.start > 5, "what has just played is kept");
        double to = seek(h, &f, s.start + 1);
        expect(fabs(to - s.start - 1) < 0.1, "a seek back within it is exact");
        step(h, &f, 100);
        s = cache_stretch(h, &f);
        to = seek(h, &f, t0);
        expect(to >= s.start - 1 && to < s.start + 2, "a seek to before it goes to its start");
        step(h, &f, 50);
        s = cache_stretch(h, &f);
        to = seek(h, &f, s.end + 60);
        expect(to > s.end - 3 && to <= s.end + 3, "a seek past live goes to live");
        expect(step_to_end(h, &f), "the channel plays on to its end");
        expect(cache_state(h).low_seeks <= 1, "nothing was asked of the server again");
        expect(most_file <= 6 * MIB, "the file never went past its limit");
        finish(h, 1800);
    }
    {
        begin("paused for long: reading stops at the limit, nothing of it is lost");
        const char *x[][2] = {{"cache-on-disk-max-bytes", "6MiB"}, {"cache-secs", "1000"}, {NULL, NULL}};
        h = make(dir, x); tune(clip); load(h, url); record(h, &f);
        pump(h, 3);
        struct state s = cache_state(h);
        expect(s.file > 3 * MIB && s.file <= 6 * MIB, "read ahead to the limit, no further");
        expect(step_to_end(h, &f), "it plays on to the end");
        expect(most_file <= 6 * MIB, "the file never went past its limit");
        finish(h, ref.n - 2);
    }
    {
        begin("the storage gets full (8.5 MiB): the channel plays on, the file goes round");
        struct rlimit old, lim; getrlimit(RLIMIT_FSIZE, &old);
        signal(SIGXFSZ, SIG_IGN);
        lim = old; lim.rlim_cur = 8.5 * MIB; setrlimit(RLIMIT_FSIZE, &lim);
        const char *x[][2] = {{"cache-on-disk-max-bytes", "32MiB"}, {"demuxer-max-bytes", "3MiB"},
            {"demuxer-max-back-bytes", "1MiB"}, {"demuxer-donate-buffer", "no"}, {NULL, NULL}};
        h = make(dir, x); tune(clip); load(h, url); record(h, &f);
        step(h, &f, 900);
        expect(stopped == 1, "said once");
        step(h, &f, 900);
        struct state s = cache_state(h);
        double at = getd(h, "time-pos", -1);
        printf("  at %.1f s, kept %.1f to %.1f s, file %.2f MiB, in memory %.2f MiB\n",
               at, s.start, s.end, s.file / MIB, s.total / MIB);
        expect(at - s.start > 8, "what has just played is kept, more than memory holds");
        double to = seek(h, &f, s.start + 0.5);
        expect(fabs(to - s.start - 0.5) < 0.1, "a seek back within it is exact");
        expect(step_to_end(h, &f), "the channel plays on to its end");
        expect(most_total < 6 * MIB, "memory stays within its own limits");
        expect(stopped == 1, "said once only");
        setrlimit(RLIMIT_FSIZE, &old);
        finish(h, ref.n - 2);
    }
    {
        begin("no room at all from the start: the rewind is what memory holds");
        struct rlimit old, lim; getrlimit(RLIMIT_FSIZE, &old);
        lim = old; lim.rlim_cur = 0; setrlimit(RLIMIT_FSIZE, &lim);
        const char *x[][2] = {{"cache-on-disk-max-bytes", "32MiB"}, {"demuxer-max-bytes", "4MiB"},
            {"demuxer-max-back-bytes", "4MiB"}, {"demuxer-donate-buffer", "no"}, {NULL, NULL}};
        h = make(dir, x); tune(clip); load(h, url); record(h, &f);
        step(h, &f, 1000);
        struct state s = cache_state(h);
        expect(getd(h, "time-pos", -1) - s.start > 3, "what has just played is kept");
        double to = seek(h, &f, s.start + 0.5);
        expect(fabs(to - s.start - 0.5) < 0.1, "a seek back within it is exact");
        expect(step_to_end(h, &f), "the channel plays on to its end");
        expect(most_total < 9 * MIB, "memory stays within its own limits");
        setrlimit(RLIMIT_FSIZE, &old);
        finish(h, ref.n - 2);
    }
    printf("%s\n", failures ? "SOME FAILED" : "ALL PASSED");
    return failures != 0;
}
