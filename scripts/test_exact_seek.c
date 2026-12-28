// See test_exact_seek.sh.
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MP_NOPTS_VALUE (-0x1p+63)
#define MP_PTS_OR_DEF(a, def) ((a) == MP_NOPTS_VALUE ? (def) : (a))
#define MPMAX(a, b) ((a) > (b) ? (a) : (b))
#define MPMIN(a, b) ((a) > (b) ? (b) : (a))
#define MPCLAMP(a, min, max) (((a) < (min)) ? (min) : (((a) > (max)) ? (max) : (a)))
#define MP_PTS_MAX(a, b) MPMAX(a, b)
#define MP_PTS_MIN(a, b) ((a) == MP_NOPTS_VALUE ? (b) : (b) == MP_NOPTS_VALUE ? (a) : MPMIN(a, b))
#define MP_VERBOSE(...) ((void)0)
#define MP_TARRAY_APPEND(ctx, arr, num, ...) do { \
    (arr) = realloc(arr, ((num) + 1) * sizeof(*(arr))); (arr)[(num)++] = (__VA_ARGS__); } while (0)
#define MP_TARRAY_REMOVE_AT(arr, num, at) do { \
    memmove(&(arr)[at], &(arr)[(at) + 1], ((num) - (at) - 1) * sizeof(*(arr))); (num)--; } while (0)

static int failures, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

enum { STREAM_VIDEO, STREAM_AUDIO };
enum { SEEK_FACTOR = 1 << 1, SEEK_FORWARD = 1 << 2, SEEK_HR = 1 << 5 };
#define AV_TIME_BASE 1000000
#define AV_NOPTS_VALUE INT64_MIN
#define AVSEEK_FLAG_BACKWARD 1
#define AVSEEK_FLAG_BYTE 2
#define AVFMT_NO_BYTE_SEEK 1
#define AV_CODEC_ID_H264 27
#define AV_CODEC_ID_HEVC 173
#define AV_HWDEVICE_TYPE_VIDEOTOOLBOX 5

// (0449: the packets an entry of the cache stands for besides its own.)
struct demux_packet_run { double min_ts, max_ts; };
struct demux_packet {
    struct demux_packet_run *run;
    double pts, dts, start, end;
    int64_t pos;
    int stream;
    bool keyframe, segmented;
    struct demux_packet *next;
};

#include "keyframe_times.inc"
#include "step_back_types.inc"

// --- a file: its packets in the order they are stored in.

struct sh_stream { int type; bool image, attached_picture, dependent_track; };
struct stream_info { struct sh_stream *sh; };
struct stream { int dummy; };
typedef struct AVFormatContext { int64_t start_time, duration; } AVFormatContext;
typedef struct lavf_priv {
    struct stream *stream;
    int avif_flags;
    AVFormatContext *avfc;
    struct stream_info **streams;
    int num_streams;
    struct step_back_state sb;
    double last_key_ts, key_distance;
} lavf_priv_t;
typedef struct demuxer { lavf_priv_t *priv; } demuxer_t;

static struct demux_packet file[100000];
static int num_file, cur, seeks, reads;
static bool by_dts; // MP4: seeks go to a keyframe by dts
static int64_t file_size;
static struct sh_stream vsh = {.type = STREAM_VIDEO}, ash = {.type = STREAM_AUDIO};

static void talloc_free(void *p) { free(p); }
static bool demux_stream_is_selected(struct sh_stream *sh) { return true; }
static struct sh_stream *demux_get_stream(demuxer_t *d, int n) { return n ? &ash : &vsh; }
static bool demux_read_interrupted(demuxer_t *d) { return false; }
static int64_t stream_get_size(struct stream *s) { return file_size; }
static void reset_dovi_split_state(demuxer_t *d) {}
static int av_strerror(int e, char *buf, size_t s) { return 0; }

static int av_seek_frame(AVFormatContext *c, int stream, int64_t ts, int flags)
{
    seeks++;
    if (flags & AVSEEK_FLAG_BYTE) {
        for (cur = 0; cur < num_file && file[cur].pos < ts; cur++) {}
        return 0;
    }
    int res = -1, first = -1;
    for (int n = 0; n < num_file; n++) {
        if (file[n].stream || (by_dts && !file[n].keyframe))
            continue;
        if (first < 0)
            first = n;
        if (file[n].dts <= ts / 1e6)
            res = n;
    }
    cur = res >= 0 ? res : first;
    return 0;
}

static bool read_packet(demuxer_t *d, struct demux_packet **out);
#include "step_back.inc"

static bool read_packet(demuxer_t *d, struct demux_packet **out)
{
    if (cur >= num_file)
        return false;
    reads++;
    *out = malloc(sizeof(**out));
    **out = file[cur++];
    return true;
}

// 24 fps; a GOP is gop frames in I B B P... order, shown reorder frames later.
// Open GOPs: the keyframe's last two frames in decode order are shown before
// it. Audio packets in between.
static double start_time;
static void make_file(double start, int frames, int gop, bool open, int64_t frame_size)
{
    num_file = 0;
    start_time = start;
    int64_t pos = 1000;
    double f = 1 / 24.0;

    for (int n = 0; n < frames; n++) {
        int g = n % gop;
    
        // decode order of display positions: 0, 3 1 2, 6 4 5...; open GOPs
        // start with the pictures of the last mini GOP before the keyframe
        int d;
        if (open) {
            // keyframe is the third displayed of its GOP: decode K(2) 0 1 5 3 4 8 6 7
            int m = g / 3, r = g % 3;
            d = m * 3 + (r == 0 ? 2 : r - 1);
        } else {
            int m = (g + 2) / 3, r = (g + 2) % 3;
            d = g == 0 ? 0 : (m - 1) * 3 + (r == 0 ? 3 : r);
        }
        d = MPMIN(d, gop - 1);
        file[num_file++] = (struct demux_packet){
            .pts = start + (n - g + d + 2) * f, .dts = start + n * f, .pos = pos,
            .keyframe = g == 0, .stream = 0,
        };
        pos += frame_size;
        file[num_file++] = (struct demux_packet){
            .pts = start + n * f, .dts = start + n * f, .pos = pos, .keyframe = true, .stream = 1,
        };
        pos += 100;
    }
    file_size = pos;
}

// A seek, and whether what's returned starts right. Return the position of
// the first video packet.
static int run_seek(demuxer_t *d, double target, int flags, bool *done)
{
    lavf_priv_t *p = d->priv;
    seeks = reads = 0;
    *done = step_back_start(d, target, flags);
    if (!*done)
        av_seek_frame(p->avfc, -1, seek_ts(target), AVSEEK_FLAG_BACKWARD);
    int first = -1;
    double last_pos = -1;
    for (int n = 0; n < 400000; n++) {
        struct demux_packet *pkt = NULL;
        if (!demux_lavf_read_packet(d, &pkt))
            break;
        if (!pkt)
            continue;
        CHECK(pkt->pos > last_pos, "packets in order");
        last_pos = pkt->pos;
        if (pkt->stream == 0 && first < 0) {
            for (first = 0; file[first].pos != pkt->pos; first++) {}
            free(pkt);
            break;
        }
        free(pkt);
    }
    return first;
}

static void check_file(enum step_back mode, const char *what, double start, int frames,
                       int gop, bool open, double most_seeks, bool know_start, bool played)
{
    by_dts = mode == STEP_BACK_DTS;
    make_file(start, frames, gop, open, 20000);
    AVFormatContext avfc = {know_start ? start * 1e6 : AV_NOPTS_VALUE, frames / 24.0 * 1e6};
    struct stream_info vi = {&vsh}, ai = {&ash}, *si[] = {&vi, &ai};
    struct stream s;
    lavf_priv_t p = {.stream = &s, .avfc = &avfc, .streams = si, .num_streams = 2};
    p.sb.mode = mode;
    p.sb.target = p.last_key_ts = MP_NOPTS_VALUE;
    demuxer_t d = {&p};
    if (played)
        update_key_distance(&p, gop / 24.0);
    double total = 0, worst_lead = 0;
    int n = 0;
    for (double t = start; t < start + frames / 24.0; t += 0.0371, n++) {
        bool done;
        int got = run_seek(&d, t, SEEK_HR, &done);
        CHECK(done, "%s: an exact seek is handled", what);
        CHECK(got >= 0, "%s: %f found nothing", what, t);
        if (got < 0)
            continue;
        int firstkey = 0;
        CHECK(file[got].keyframe, "%s: %f starts at a keyframe", what, t);
        // At or before the target, unless there's none.
        CHECK(file[got].pts <= t || got == firstkey, "%s: %f starts at %f", what, t, file[got].pts);
        worst_lead = MPMAX(worst_lead, t - file[got].pts);
        total += seeks;
    }
    printf("%-28s %4d seeks, %.2f low level ones each, starts %.2f s before at most, knows a GOP is %.2f s\n",
           what, n, total / n, worst_lead, p.key_distance);
    CHECK(total / n <= most_seeks, "%s: %f low level seeks each", what, total / n);
    // Never more than needed: half of the steps were too little.
    CHECK(worst_lead < MPMAX(gop / 24.0 * (mode == STEP_BACK_DTS ? 2 : 3), 2.6), "%s: %f s before", what, worst_lead);
    free(p.sb.held);
}

static void test_step_back(void)
{
    check_file(STEP_BACK_SEARCH, "TS, 0.5 s GOPs", 1.4, 24 * 60, 12, false, 1.01, true, false);
    check_file(STEP_BACK_SEARCH, "TS, 1 s GOPs (Blu-ray)", 10, 24 * 60, 24, false, 1.05, true, false);
    check_file(STEP_BACK_SEARCH, "TS, 1 s open GOPs", 10, 24 * 60, 24, true, 1.15, true, false);
    check_file(STEP_BACK_SEARCH, "TS, 5 s GOPs", 1.4, 24 * 120, 120, false, 2.6, true, false);
    check_file(STEP_BACK_SEARCH, "TS, 10 s GOPs", 1.4, 24 * 120, 240, false, 3.6, true, false);
    check_file(STEP_BACK_SEARCH, "TS, 5 s GOPs, played before", 1.4, 24 * 120, 120, false, 1.1, true, true);
    check_file(STEP_BACK_DTS, "MP4, 2 s GOPs", 0, 24 * 60, 48, false, 1.1, true, false);
    check_file(STEP_BACK_DTS, "MP4, 2 s open GOPs", 0, 24 * 60, 48, true, 1.1, false, false);

    // No keyframe in reach: back to where libavformat thinks is right, in a
    // few steps. Ordinary seeks, and those of other formats: untouched.
    by_dts = false;
    make_file(0, 24 * 120, 24 * 120, false, 20000);
    AVFormatContext avfc = {0, 120e6};
    struct stream_info vi = {&vsh}, *si[] = {&vi};
    struct stream s;
    lavf_priv_t p = {.stream = &s, .avfc = &avfc, .streams = si, .num_streams = 1};
    p.sb.mode = STEP_BACK_SEARCH;
    p.sb.target = p.last_key_ts = MP_NOPTS_VALUE;
    demuxer_t d = {&p};
    bool done;
    int got = run_seek(&d, 100, SEEK_HR, &done);
    CHECK(got >= 0 && fabs(file[got].dts - 100) < 0.1 && seeks <= 9, "no keyframe: %d, %d seeks", got, seeks);
    got = run_seek(&d, 100, SEEK_HR | SEEK_FORWARD, &done);
    CHECK(!done && seeks == 1, "forward");
    got = run_seek(&d, 100, 0, &done);
    CHECK(!done && seeks == 1, "not exact");
    p.sb.mode = STEP_BACK_NONE;
    got = run_seek(&d, 100, SEEK_HR, &done);
    CHECK(!done && seeks == 1, "other formats");
    free(p.sb.held);
}

static double kf_min(struct demux_packet *l, int n, double *max, struct demux_packet **next)
{
    for (int i = 0; i + 1 < n; i++)
        l[i].next = &l[i + 1];
    double m;
    *next = compute_keyframe_times(l, &m, max);
    return m;
}

static void test_keyframe_times(void)
{
#define P(p, d, k) {.pts = p, .dts = d, .keyframe = k}
#define N MP_NOPTS_VALUE
    double max;
    struct demux_packet *next;
    // An open GOP starts at its keyframe, not at the pictures shown before it.
    struct demux_packet open[] = {P(10.0, 9.8, 1), P(9.92, 9.84, 0), P(9.96, 9.88, 0), P(10.12, 9.92, 0), P(12, 11.8, 1)};
    CHECK(kf_min(open, 5, &max, &next) == 10.0 && max == 10.12 && next == &open[4], "open GOP");
    // Closed ones, audio, and streams without timestamps on keyframes: as before.
    struct demux_packet closed[] = {P(10.0, 9.8, 1), P(10.12, 9.84, 0), P(10.04, 9.88, 0)};
    CHECK(kf_min(closed, 3, &max, &next) == 10.0 && max == 10.12 && !next, "closed GOP");
    struct demux_packet audio[] = {P(3, 3, 1), P(3.02, 3.02, 1)};
    CHECK(kf_min(audio, 2, &max, &next) == 3 && max == 3 && next == &audio[1], "audio");
    struct demux_packet none[] = {P(N, N, 1), P(5, N, 0), P(4.9, N, 0)};
    CHECK(kf_min(none, 3, &max, &next) == 4.9 && max == 5, "no timestamp on the keyframe");
    struct demux_packet dts[] = {P(N, 1.0, 1), P(N, 1.04, 0), P(N, 1.08, 0)};
    CHECK(kf_min(dts, 3, &max, &next) == 1.0, "dts only");
    // A program stream without pts where it's later than the dts.
    struct demux_packet ps[] = {P(N, 0.9, 1), P(0.94, 0.94, 0), P(0.98, 0.98, 0), P(N, 1.02, 0), P(1.06, 1.06, 0)};
    CHECK(kf_min(ps, 5, &max, &next) == 1.02, "missing pts");
    struct demux_packet seg[] = {P(10, 9.8, 1), P(10.04, 9.84, 0), P(10.08, 9.88, 0)};
    for (int n = 0; n < 3; n++) {
        seg[n].segmented = true;
        seg[n].start = 10.03;
        seg[n].end = 10.06;
    }
    CHECK(kf_min(seg, 3, &max, &next) == 10.04 && max == 10.04, "segment start");
    // The same open GOP with all but its keyframe kept in that one's entry.
    struct demux_packet_run gop = {9.92, 10.12};
    struct demux_packet run[] = {P(10.0, 9.8, 1), P(12, 11.8, 1)};
    run[0].run = &gop;
    CHECK(kf_min(run, 2, &max, &next) == 10.0 && max == 10.12 && next == &run[1], "open GOP in one entry");
    run[0].pts = run[0].dts = N;
    CHECK(kf_min(run, 2, &max, &next) == 9.92 && max == 10.12, "no timestamp on the keyframe of an entry");
}

typedef struct lavc_ctx {
    struct { int codec_id; } *avctx;
    bool use_hwdec, skip_leading;
    void *codec;
    struct { int lavc_device; } hwdec;
    double leading_pts;
    int hwdec_fail_count;
} vd_ffmpeg_ctx;
#include "leading.inc"

static void feed(vd_ffmpeg_ctx *c, double pts, bool key, bool dropped, const char *what)
{
    struct demux_packet p = {.pts = pts, .keyframe = key};
    bool r = is_skipped_leading(c, &p);
    CHECK(r == dropped, "%s: %f %s", what, pts, r ? "dropped" : "kept");
}

static void test_leading(void)
{
    __typeof__(*((vd_ffmpeg_ctx *)0)->avctx) av = {AV_CODEC_ID_H264};
    vd_ffmpeg_ctx c = {.avctx = &av, .use_hwdec = true, .codec = &c,
                       .hwdec = {AV_HWDEVICE_TYPE_VIDEOTOOLBOX}};
    start_skip_leading(&c);
    feed(&c, 10.00, true, false, "first keyframe");
    feed(&c, 9.92, false, true, "leading");
    feed(&c, 9.96, false, true, "leading");
    feed(&c, 10.12, false, false, "trailing");
    feed(&c, 10.04, false, false, "trailing B");
    feed(&c, 9.98, false, true, "late leading");
    feed(&c, MP_NOPTS_VALUE, false, false, "no pts");
    feed(&c, 1.0, false, false, "timestamps jumped");
    feed(&c, 12.00, true, false, "next keyframe");
    feed(&c, 11.96, false, false, "its leading pictures have their references");
    // Both fields of the keyframe marked as one.
    start_skip_leading(&c);
    feed(&c, 10.00, true, false, "first field");
    feed(&c, 10.02, true, false, "second field");
    feed(&c, 9.96, false, true, "leading");
    // After a burst of decode errors.
    c.hwdec_fail_count = 5;
    feed(&c, 14.00, true, false, "keyframe in a burst");
    feed(&c, 13.96, false, true, "leading");
    c.hwdec_fail_count = 0;
    feed(&c, 14.04, false, false, "trailing");
    feed(&c, 16.00, true, false, "next keyframe");
    feed(&c, 15.96, false, false, "leading, recovered");
    c.hwdec_fail_count = 3;
    feed(&c, 18.00, true, false, "keyframe in a burst");
    feed(&c, 17.96, false, true, "leading");
    feed(&c, 20.00, true, false, "keyframe, the burst goes on");
    feed(&c, 19.96, false, true, "leading");
    c.hwdec_fail_count = 0;
    // Other codecs, decoders and software: nothing.
    av.codec_id = AV_CODEC_ID_HEVC;
    start_skip_leading(&c);
    feed(&c, 10, true, false, "HEVC");
    feed(&c, 9.96, false, false, "HEVC");
    av.codec_id = AV_CODEC_ID_H264;
    c.hwdec.lavc_device = 1;
    start_skip_leading(&c);
    feed(&c, 10, true, false, "other hwdec");
    feed(&c, 9.96, false, false, "other hwdec");
    c.hwdec.lavc_device = AV_HWDEVICE_TYPE_VIDEOTOOLBOX;
    c.use_hwdec = false;
    start_skip_leading(&c);
    feed(&c, 10, true, false, "software");
    feed(&c, 9.96, false, false, "software");
}

int main(void)
{
    test_keyframe_times();
    test_step_back();
    test_leading();
    printf("exact seek: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
