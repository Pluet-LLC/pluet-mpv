// FFmpeg 0322: ff_configure_buffers_for_index()'s walk over the index, as the
// patch writes it (index_walk.inc, cut from the patched seek.c), against the
// n8.0.1 walk kept here as the reference, on generated indexes of every shape,
// with allocation failures, and on the index of a real file when one is given.
//
//   test_index_buffer_size [index.txt]
//
// index.txt: "tb <stream> <num> <den>" lines, then "<stream> <dts> <size> <pos>"
// lines (the order the file stores them in); timed against the reference.
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct AVRational { int num, den; } AVRational;
typedef struct AVIndexEntry {
    int64_t pos;
    int64_t timestamp;
    int flags:2;
    int size:30;
    int min_distance;
} AVIndexEntry;
typedef struct FFStream { AVIndexEntry *index_entries; int nb_index_entries; } FFStream;
typedef struct AVStream { AVRational time_base; FFStream sti; } AVStream;
typedef struct AVFormatContext { unsigned nb_streams; AVStream **streams; } AVFormatContext;

#define AV_TIME_BASE 1000000
#define AV_TIME_BASE_Q ((AVRational){1, AV_TIME_BASE})
#define av_always_inline inline __attribute__((always_inline))
#define av_assert2(c) ((void)0)
#define FFABS(a) ((a) >= 0 ? (a) : (-(a)))
#define FFMAX(a, b) ((a) > (b) ? (a) : (b))
#define ffstream(st) (&(st)->sti)
#define cffstream(st) ((const FFStream *)&(st)->sti)
enum AVRounding { AV_ROUND_ZERO = 0, AV_ROUND_INF = 1, AV_ROUND_DOWN = 2, AV_ROUND_UP = 3,
                  AV_ROUND_NEAR_INF = 5, AV_ROUND_PASS_MINMAX = 8192 };

// av_rescale_rnd(), cut from the same tree's libavutil/mathematics.c.
#include "rescale.inc"

static int64_t av_rescale_q(int64_t a, AVRational bq, AVRational cq)
{
    return av_rescale_rnd(a, bq.num * (int64_t)cq.den, cq.num * (int64_t)bq.den, AV_ROUND_NEAR_INF);
}

// Allocation that fails on request: fail_at counts allocations down to 0.
static int fail_at = -1;
static void *t_alloc(size_t n, size_t size, int zero)
{
    if (fail_at >= 0 && fail_at-- == 0)
        return NULL;
    if (size && n > SIZE_MAX / size)
        return NULL;
    return zero ? calloc(n ? n : 1, size) : malloc(n * size != 0 ? n * size : 1);
}
#define av_calloc(n, s) t_alloc((n), (s), 1)
#define av_malloc_array(n, s) t_alloc((n), (s), 0)
#define av_free(p) free(p)
#define av_freep(pp) (free(*(pp)), *(pp) = NULL)

#include "index_walk.inc"

// n8.0.1's walk and its entry sizes, as they were.
static void reference(AVFormatContext *s, int64_t time_tolerance, int64_t *pos_delta_out, int64_t *skip_out)
{
    int64_t pos_delta = 0;
    int64_t skip = 0;
    for (unsigned ist1 = 0; ist1 < s->nb_streams; ist1++) {
        AVStream *const st1  = s->streams[ist1];
        FFStream *const sti1 = ffstream(st1);
        for (unsigned ist2 = 0; ist2 < s->nb_streams; ist2++) {
            AVStream *const st2  = s->streams[ist2];
            FFStream *const sti2 = ffstream(st2);

            if (ist1 == ist2)
                continue;

            for (int i1 = 0, i2 = 0; i1 < sti1->nb_index_entries; i1++) {
                const AVIndexEntry *const e1 = &sti1->index_entries[i1];
                int64_t e1_pts = av_rescale_q(e1->timestamp, st1->time_base, AV_TIME_BASE_Q);

                if (e1->size < (1 << 23))
                    skip = FFMAX(skip, e1->size);

                for (; i2 < sti2->nb_index_entries; i2++) {
                    const AVIndexEntry *const e2 = &sti2->index_entries[i2];
                    int64_t e2_pts = av_rescale_q(e2->timestamp, st2->time_base, AV_TIME_BASE_Q);
                    int64_t cur_delta;
                    if (e2_pts < e1_pts || e2_pts - (uint64_t)e1_pts < time_tolerance)
                        continue;
                    cur_delta = FFABS(e1->pos - e2->pos);
                    if (cur_delta < (1 << 23))
                        pos_delta = FFMAX(pos_delta, cur_delta);
                    break;
                }
            }
        }
    }
    *pos_delta_out = pos_delta;
    *skip_out = skip;
}

// The patched function's two numbers, as its body computes them.
static void patched(AVFormatContext *s, int64_t time_tolerance, int64_t *pos_delta, int64_t *skip)
{
    *skip = 0;
    if (s->nb_streams > 1)
        for (unsigned i = 0; i < s->nb_streams; i++) {
            const FFStream *const sti = cffstream(s->streams[i]);
            for (int j = 0; j < sti->nb_index_entries; j++)
                if (sti->index_entries[j].size < (1 << 23))
                    *skip = FFMAX(*skip, sti->index_entries[j].size);
        }
    *pos_delta = index_pos_delta(s, time_tolerance);
}

static uint64_t rng = 0x9e3779b97f4a7c15u;
static uint64_t next(void)
{
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return rng;
}
static int64_t below(int64_t n) { return n > 0 ? (int64_t)(next() % (uint64_t)n) : 0; }

static const AVRational bases[] = {
    {1, 1000}, {1, 90000}, {1, 48000}, {1, 44100}, {1, 24000}, {1001, 30000},
    {1, 600}, {1, 1000000}, {3, 7}, {5000, 3}, {1, INT_MAX}, {INT_MAX, 1}, {2, 1},
};

static int64_t pick_ts(int shape, int64_t prev, int i)
{
    switch (shape) {
    case 0: return prev + below(3000);                    // forward
    case 1: return i ? prev + 1001 : 0;                   // even steps
    case 2: return below(1000000);                        // any order
    case 3: return prev + (below(4) == 0 ? -below(5000) : below(5000)); // mostly forward
    case 4: { // the ends of int64_t
        static const int64_t ends[] = { INT64_MIN, INT64_MIN + 1, -1, 0, 1, INT64_MAX - 1, INT64_MAX,
                                        INT64_MAX / 2, INT64_MIN / 2 };
        return ends[below(9)];
    }
    default: return (prev < INT64_MAX / 4 ? INT64_MAX / 4 : prev) + below(1 << 20); // forward, past the fast range
    }
}

static int64_t pick_pos(int shape, int64_t prev)
{
    switch (shape) {
    case 0: return prev + below(1 << 21);
    case 1: return below(1 << 25);
    case 2: { // around the 8 MiB edges
        static const int64_t d[] = { 0, 1, (1 << 23) - 1, 1 << 23, (1 << 23) + 1 };
        return prev + (below(2) ? d[below(5)] : -d[below(5)]);
    }
    default: { // ends of int64_t, where n8.0.1's difference is still defined
        static const int64_t p[] = { 0, INT64_MAX, INT64_MAX - 5, INT64_MAX / 2, 1 << 22 };
        return p[below(5)];
    }
    }
}

static void free_ctx(AVFormatContext *s)
{
    for (unsigned i = 0; i < s->nb_streams; i++) {
        free(s->streams[i]->sti.index_entries);
        free(s->streams[i]);
    }
    free(s->streams);
}

// n8.0.1 takes |p - q| of int64_t: undefined when it overflows. Those cases
// are left out (the patched walk measures them without overflow).
static int positions_defined(const AVFormatContext *s)
{
    int64_t lo = INT64_MAX, hi = INT64_MIN;
    for (unsigned i = 0; i < s->nb_streams; i++)
        for (int j = 0; j < s->streams[i]->sti.nb_index_entries; j++) {
            int64_t p = s->streams[i]->sti.index_entries[j].pos;
            lo = p < lo ? p : lo;
            hi = p > hi ? p : hi;
        }
    return lo > hi || (lo >= 0 || hi < 0 || hi <= INT64_MAX + lo);
}

static int failures;

static void compare(AVFormatContext *s, int64_t tol, const char *what)
{
    int64_t rd, rs, pd, ps;
    reference(s, tol, &rd, &rs);
    patched(s, tol, &pd, &ps);
    if (rd != pd || rs != ps) {
        if (failures++ < 10)
            fprintf(stderr, "FAIL %s: %u streams, tolerance %" PRId64 ": delta %" PRId64 " (n8.0.1 %" PRId64
                    "), size %" PRId64 " (n8.0.1 %" PRId64 ")\n", what, s->nb_streams, tol, pd, rd, ps, rs);
    }
}

static void random_cases(int runs)
{
    static const int64_t tols[] = { 0, 1, 1000, AV_TIME_BASE, 2 * AV_TIME_BASE, INT64_MAX / 2, INT64_MAX };
    for (int run = 0; run < runs; run++) {
        AVFormatContext s = { 0 };
        int ts_shape = (int)below(6), pos_shape = (int)below(4);
        s.nb_streams = (unsigned)below(run % 50 == 0 ? 70 : 9);
        s.streams = calloc(s.nb_streams ? s.nb_streams : 1, sizeof(*s.streams));
        for (unsigned i = 0; i < s.nb_streams; i++) {
            AVStream *st = calloc(1, sizeof(*st));
            int n = below(5) == 0 ? 0 : (int)below(below(3) ? 40 : 400);
            int64_t ts = below(2) ? 0 : below(100000), pos = below(1 << 24);
            st->time_base = bases[below(sizeof(bases) / sizeof(bases[0]))];
            st->sti.index_entries = calloc(n ? n : 1, sizeof(AVIndexEntry));
            st->sti.nb_index_entries = n;
            for (int j = 0; j < n; j++) {
                AVIndexEntry *e = &st->sti.index_entries[j];
                ts = pick_ts(ts_shape, ts, j);
                pos = pick_pos(pos_shape, pos);
                e->timestamp = ts;
                e->pos = pos;
                e->size = (int)(below(3) ? below(1 << 16) : (1 << 23) - 2 + below(4));
                if (below(50) == 0)
                    e->size = -(int)below(1000);
            }
            s.streams[i] = st;
        }
        if (positions_defined(&s)) {
            int64_t tol = below(3) ? AV_TIME_BASE : tols[below(7)];
            compare(&s, tol, "generated");
            if (run % 7 == 0) { // every allocation in turn fails
                for (int f = 0; f < 4; f++) {
                    fail_at = f;
                    compare(&s, tol, "allocation failed");
                    fail_at = -1;
                }
            }
        }
        free_ctx(&s);
    }
}

// index_rescale() against av_rescale_q() value for value.
static void rescale_cases(int runs)
{
    int64_t ts[64], want;
    AVIndexEntry e[64];
    for (int run = 0; run < runs; run++) {
        AVRational tb = below(4) ? bases[below(sizeof(bases) / sizeof(bases[0]))]
                                 : (AVRational){ (int)below(INT_MAX) - 3, (int)below(INT_MAX) - 3 };
        int shape = (int)below(6), forward = 1;
        int64_t t = below(2) ? 0 : below(1 << 30);
        for (int i = 0; i < 64; i++) {
            t = pick_ts(shape, t, i);
            e[i].timestamp = t;
        }
        int got_forward = index_rescale(e, 64, tb, ts);
        for (int i = 0; i < 64; i++) {
            want = av_rescale_q(e[i].timestamp, tb, AV_TIME_BASE_Q);
            if (ts[i] != want && failures++ < 10)
                fprintf(stderr, "FAIL rescale %" PRId64 " * %d/%d: %" PRId64 ", av_rescale_q %" PRId64 "\n",
                        e[i].timestamp, tb.num, tb.den, ts[i], want);
            if (i && want < av_rescale_q(e[i - 1].timestamp, tb, AV_TIME_BASE_Q))
                forward = 0;
        }
        if (got_forward != forward && failures++ < 10)
            fprintf(stderr, "FAIL rescale: forward %d, should be %d\n", got_forward, forward);
    }
}

static double seconds(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static int real_index(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[256];
    AVFormatContext s = { 0 };
    int caps[1024] = { 0 };
    int64_t rd, rs, pd, ps, entries = 0;
    double t0, t1, t2;
    if (!f) {
        perror(path);
        return 1;
    }
    s.streams = calloc(1024, sizeof(*s.streams));
    while (fgets(line, sizeof(line), f)) {
        unsigned idx;
        int num, den, size;
        int64_t dts, pos;
        if (sscanf(line, "tb %u %d %d", &idx, &num, &den) == 3 && idx < 1024) {
            AVStream *st = calloc(1, sizeof(*st));
            st->time_base = (AVRational){ num, den };
            s.streams[idx] = st;
            if (idx >= s.nb_streams)
                s.nb_streams = idx + 1;
        } else if (sscanf(line, "%u %" SCNd64 " %d %" SCNd64, &idx, &dts, &size, &pos) == 4 &&
                   idx < s.nb_streams && s.streams[idx]) {
            FFStream *sti = &s.streams[idx]->sti;
            if (sti->nb_index_entries == caps[idx]) {
                caps[idx] = caps[idx] ? 2 * caps[idx] : 1024;
                sti->index_entries = realloc(sti->index_entries, caps[idx] * sizeof(AVIndexEntry));
            }
            sti->index_entries[sti->nb_index_entries++] =
                (AVIndexEntry){ .pos = pos, .timestamp = dts, .size = size };
            entries++;
        }
    }
    fclose(f);
    t0 = seconds();
    reference(&s, AV_TIME_BASE, &rd, &rs);
    t1 = seconds();
    patched(&s, AV_TIME_BASE, &pd, &ps);
    t2 = seconds();
    printf("%s: %u streams, %" PRId64 " entries: n8.0.1 %.1f ms, patched %.1f ms; delta %" PRId64
           " / %" PRId64 ", size %" PRId64 " / %" PRId64 "\n",
           path, s.nb_streams, entries, (t1 - t0) * 1e3, (t2 - t1) * 1e3, rd, pd, rs, ps);
    if (rd != pd || rs != ps) {
        fprintf(stderr, "FAIL %s: the patched walk differs\n", path);
        failures++;
    }
    free_ctx(&s);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1)
        return real_index(argv[1]) || failures;
    rescale_cases(200000);
    random_cases(60000);
    if (failures) {
        fprintf(stderr, "%d failures\n", failures);
        return 1;
    }
    printf("test_index_buffer_size: ok\n");
    return 0;
}
