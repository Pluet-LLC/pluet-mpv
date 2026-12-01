// See test_audio_gap.sh.
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define MP_NOPTS_VALUE (-0x1p+63)
#define MPMIN(a, b) ((a) > (b) ? (b) : (a))
#define MP_VERBOSE(...) ((void)0)
#define MP_ERR(...) ((void)0)
#define MP_INFO(...) ((void)0)

static int failures, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

enum playback_status { STATUS_SYNCING, STATUS_READY, STATUS_PLAYING, STATUS_DRAINING, STATUS_EOF };
enum mp_frame_type { MP_FRAME_NONE, MP_FRAME_AUDIO, MP_FRAME_VIDEO, MP_FRAME_EOF };
struct mp_frame { enum mp_frame_type type; void *data; };
#define MAKE_FRAME(t, d) ((struct mp_frame){t, d})
#define MP_NO_FRAME ((struct mp_frame){0})
enum { PCM = 1, BITSTREAM };

struct mp_aframe { int format, rate, samples; double pts; bool silence; };
struct mp_image { double pts; };
struct mp_pin { struct mp_frame data; };
struct mp_filter { struct mp_pin *pins[1]; void *priv, *packet_pool; };
struct mp_output_chain { struct mp_aframe *output_aformat; };
struct mp_async_queue { int frames; };
struct demuxer { bool ts_resets_possible; };
struct MPOpts { double audio_delay; };
struct vo_chain { bool is_coverart, is_sparse; };
struct MPContext;
struct ao_chain {
    struct MPContext *mpctx;
    struct mp_output_chain *filter;
    struct mp_async_queue *ao_queue;
    struct mp_filter *queue_filter;
    double last_out_pts;
    struct mp_aframe *gap_frame;
    bool gap_checked, gaps_unreliable;
    double jump_pts, jump_filled;
    bool jump_reset, jump_resync;
};
struct MPContext {
    struct ao_chain *ao_chain;
    struct vo_chain *vo_chain;
    struct demuxer *demuxer;
    struct MPOpts *opts;
    void *encode_lavc_ctx;
    enum playback_status audio_status, video_status;
    int play_dir, num_next_frames;
    struct mp_image *next_frames[2];
    double video_pts, delay, audio_speed;
    int64_t shown_aframes;
};

static bool af_fmt_is_pcm(int f) { return f == PCM; }
static int mp_aframe_get_format(struct mp_aframe *f) { return f->format; }
static double mp_aframe_get_pts(struct mp_aframe *f) { return f->pts; }
static void mp_aframe_set_pts(struct mp_aframe *f, double pts) { f->pts = pts; }
static double mp_aframe_get_rate(struct mp_aframe *f) { return f->rate; }
static double mp_aframe_get_effective_rate(struct mp_aframe *f) { return f->rate; }
static double mp_aframe_duration(struct mp_aframe *f) { return f->samples / (double)f->rate; }
static double mp_aframe_end_pts(struct mp_aframe *f) { return f->pts + mp_aframe_duration(f); }
static struct mp_aframe *mp_aframe_create(void) { return calloc(1, sizeof(struct mp_aframe)); }
static void mp_aframe_config_copy(struct mp_aframe *d, struct mp_aframe *s) { d->format = s->format; d->rate = s->rate; }
static bool mp_aframe_alloc_data(struct mp_aframe *f, int n) { f->samples = n; return true; }
static bool mp_aframe_set_silence(struct mp_aframe *f, int o, int n) { f->silence = true; return true; }
static void talloc_free(void *p) { free(p); }
static double written_audio_pts(struct MPContext *c) { return c->ao_chain->last_out_pts; }
static void update_throttle(struct MPContext *c) {}
static int wakeups;
static void mp_wakeup_core(struct MPContext *c) { wakeups++; }
static int mp_async_queue_get_frames(struct mp_async_queue *q) { return q->frames; }
static struct mp_frame mp_pin_out_read(struct mp_pin *p)
{
    struct mp_frame r = p->data;
    p->data = MP_NO_FRAME;
    return r;
}
static void mp_pin_out_unread(struct mp_pin *p, struct mp_frame f)
{
    CHECK(!p->data.type, "unread into a full pin");
    p->data = f;
}
static void mp_pin_in_write(struct mp_pin *p, struct mp_frame f)
{
    CHECK(!p->data.type, "two frames written at once");
    p->data = f;
}

#include "audio_gap.inc"

// --- ao_process(), as far as it matters, over a list of frames.

#define LEN 0.02
static struct {
    struct MPContext ctx;
    struct ao_chain ao;
    struct mp_pin in, out;
    struct mp_filter q;
    double silence;     // seconds written
    double jumped_at;   // the first frame's pts after a gap
    int frames;
} w;

static struct mp_aframe pcm = {PCM, 48000}, bits = {BITSTREAM, 48000};
static struct mp_output_chain chain;
static struct mp_async_queue queue;
static struct vo_chain voc;
static struct demuxer demux;
static struct MPOpts opts;
static struct mp_image img;

static void init(bool passthrough, bool resets)
{
    w = (typeof(w)){0};
    chain.output_aformat = passthrough ? &bits : &pcm;
    voc = (struct vo_chain){0};
    demux.ts_resets_possible = resets;
    queue.frames = 0;
    w.q.pins[0] = &w.out;
    w.ctx = (struct MPContext){
        .ao_chain = &w.ao, .vo_chain = &voc, .demuxer = &demux, .opts = &opts,
        .audio_status = STATUS_PLAYING, .video_status = STATUS_PLAYING,
        .play_dir = 1, .audio_speed = 1, .video_pts = 0,
    };
    w.ao = (struct ao_chain){.mpctx = &w.ctx, .filter = &chain, .ao_queue = &queue,
                             .queue_filter = &w.q, .last_out_pts = 0, .jump_pts = MP_NOPTS_VALUE};
}

// One call of ao_process(); returns whether a frame (not silence) was written.
static bool process(void)
{
    struct mp_frame f = read_audio_frame(&w.ao, &w.in);
    bool frame = false;
    if (f.type == MP_FRAME_AUDIO) {
        struct mp_aframe *af = f.data;
        if (handle_audio_gap(&w.ao, af)) {
            w.ao.gap_frame = af;
        } else {
            w.ao.gap_checked = false;
            w.ao.jump_pts = MP_NOPTS_VALUE;
            w.ctx.delay += mp_aframe_duration(af);
            w.ao.last_out_pts = mp_aframe_end_pts(af);
            if (w.ao.jump_resync && w.ctx.num_next_frames)
                audio_resync_at_jump(&w.ctx, w.ctx.next_frames[0]->pts);
            w.frames++;
            frame = true;
            free(af);
        }
    }
    if (w.out.data.type) {
        struct mp_aframe *s = w.out.data.data;
        CHECK(s->silence && s->samples > 0, "silence");
        w.silence += mp_aframe_duration(s);
        free(s);
        w.out.data = MP_NO_FRAME;
    }
    return frame;
}

// Plays frames with these timestamps; stops after max calls without a frame.
static void play(const double *pts, int num, int max)
{
    for (int n = 0, calls = 0; calls < max;) {
        if (!w.in.data.type && n < num) {
            struct mp_aframe *a = mp_aframe_create();
            *a = (struct mp_aframe){chain.output_aformat->format, 48000, 960, pts[n++]};
            w.in.data = MAKE_FRAME(MP_FRAME_AUDIO, a);
        }
        calls = process() ? 0 : calls + 1;
        if (n == num && !w.in.data.type && !w.ao.gap_frame)
            break;
        // The video is displayed as the sound is heard.
        if (!w.ao.jump_resync && w.ao.jump_pts == MP_NOPTS_VALUE)
            w.ctx.video_pts = w.ao.last_out_pts - 0.2;
        if (w.ao.jump_reset)
            break;
    }
}

static double list[1000];
static int fill(double gap_at, double gap)
{
    int n = 0;
    double t = 0;
    for (; n < 500; n++, t += LEN) {
        if (fabs(t - gap_at) < 1e-6)
            t += gap;
        list[n] = t;
    }
    return n;
}

static void done(void)
{
    free(w.ao.gap_frame);
    if (w.in.data.type)
        free(w.in.data.data);
}

static int decodes, fallbacks;
#include <stdint.h>
#define AVERROR(e) (-(e))
#define AVERROR_EOF (-1000)
#define AVERROR_UNKNOWN (-1001)
struct demux_packet { int dummy; };
typedef struct lavc_ctx {
    bool hwdec_failed, hw_probing, eof_sent, use_hwdec, hwdec_notified;
    struct demux_packet **sent_packets, **requeue_packets;
    int num_sent_packets, num_requeue_packets, num_delay_queue, max_delay_queue, hwdec_fail_count;
    struct mp_image_ **delay_queue;
    void *avctx, *hwdec_swpool;
    struct { bool copying; const char *method_name; } hwdec;
} vd_ffmpeg_ctx;
struct mp_image_ { void *hwctx; };
#define mp_image mp_image_
#define MP_TARRAY_APPEND(ctx, arr, num, ...) do { \
    (arr) = realloc(arr, ((num) + 1) * sizeof(*(arr))); (arr)[(num)++] = (__VA_ARGS__); } while (0)
#define MP_TARRAY_REMOVE_AT(arr, num, at) ((num)--)
static int decode_frame(struct mp_filter *vd) { decodes++; return AVERROR(EAGAIN); }
static void force_fallback(struct mp_filter *vd)
{
    vd_ffmpeg_ctx *c = vd->priv;
    fallbacks++;
    c->hwdec_failed = c->eof_sent = false; // init resets
    c->avctx = c;
}
static struct mp_image_ *mp_img_swap_to_native(struct mp_image_ *i) { return i; }
static struct mp_image_ *mp_image_hw_download(struct mp_image_ *i, void *p) { return i; }
static void mp_image_unrefp(struct mp_image_ **i) {}
static void handle_err(struct mp_filter *vd) {}
static void demux_packet_pool_push(void *pool, struct demux_packet *p) {}
#include "receive_frame.inc"

static void test_eof(void)
{
    for (int sent = 0; sent < 3; sent++) {
        for (int eof = 0; eof < 2; eof++) {
            struct demux_packet pkt;
            vd_ffmpeg_ctx c = {.hwdec_failed = true, .use_hwdec = true, .avctx = &c, .eof_sent = eof};
            for (int n = 0; n < sent; n++)
                MP_TARRAY_APPEND(&c, c.sent_packets, c.num_sent_packets, &pkt);
            // While probing, the end is among the packets kept for the new decoder.
            if (eof && sent == 2)
                MP_TARRAY_APPEND(&c, c.sent_packets, c.num_sent_packets, NULL);
            struct mp_filter vd = {.priv = &c};
            struct mp_frame f;
            int r = receive_frame(&vd, &f);
            CHECK(r == 0 && fallbacks, "fallback");
            CHECK(c.num_requeue_packets == sent + eof, "%d packets, eof %d: %d requeued", sent, eof, c.num_requeue_packets);
            CHECK(!eof || !c.requeue_packets[sent], "the end comes last");
            free(c.requeue_packets);
        }
    }
}

int main(void)
{
    // Holes: filled exactly, the sound stays with its timestamps.
    for (int k = 0; k < 5; k++) {
        double gap = (double[]){0.1001, 0.2, 2, 4.99, 12}[k];
        for (int resets = 0; resets < 2; resets++) {
            init(false, resets);
            int n = fill(2, gap);
            play(list, n, 1000);
            CHECK(fabs(w.silence - gap) < 0.002 && w.frames == n, "%.1f s hole (resets %d): %f s of silence, %d frames",
                  gap, resets, w.silence, w.frames);
            CHECK(fabs(w.ao.last_out_pts - (n * LEN + gap)) < 1e-6 && !w.ao.jump_reset && !w.ao.jump_resync, "%.1f s hole: ends at %f", gap, w.ao.last_out_pts);
            CHECK(fabs(w.ctx.delay - w.ao.last_out_pts) < 0.002, "delay");
            done();
        }
    }

    // Not for small gaps, passthrough, sound without a picture.
    for (int k = 0; k < 4; k++) {
        init(k == 1, false);
        voc.is_coverart = k == 2;
        w.ctx.video_status = k == 3 ? STATUS_EOF : STATUS_PLAYING;
        int n = fill(2, k ? 3 : 0.09);
        play(list, n, 50);
        CHECK(w.silence == 0 && w.frames == n, "case %d: %f s of silence, %d frames", k, w.silence, w.frames);
        done();
    }

    // One wrong timestamp.
    for (int k = 0; k < 4; k++) {
        double off = (double[]){2, 20, -1.5, -20}[k];
        init(false, k & 1);
        int n = fill(1e9, 0);
        list[300] += off;
        play(list, n, 50);
        CHECK(w.silence == 0 && w.frames == n && !w.ao.jump_reset && !w.ao.gaps_unreliable, "wrong timestamp %f: %f s of silence, %d frames", off, w.silence, w.frames);
        CHECK(fabs(w.ao.last_out_pts - n * LEN) < 1e-6, "wrong timestamp %f", off);
        done();
    }

    // Timestamps that go back for good: no reset for less than 5 s, and no
    // more filling.
    init(false, false);
    int n = fill(2, -1);
    play(list, n, 50);
    CHECK(w.silence == 0 && w.frames == n && w.ao.gaps_unreliable, "back by 1 s");
    done();

    // The sound only jumps back: a reset, as before.
    for (int resets = 0; resets < 2; resets++) {
        init(false, resets);
        n = fill(8, -7);
        play(list, n, 1000);
        CHECK(w.ao.jump_reset && fabs(w.silence - (resets ? 5 : 0)) < 0.06, "back by 7 s: %f s of silence", w.silence);
        done();
    }

    // The file's timestamps jump, and the video's with them: once the video is
    // there, the sound goes on, after what's queued.
    for (int k = 0; k < 2; k++) {
        double jump = k ? -7.5 : 5000;
        init(false, true);
        n = fill(8, jump);
        queue.frames = 4;
        w.ctx.video_pts = 7.8;
        play(list, 402, 50);
        CHECK(w.silence == 0 && w.ao.jump_pts != MP_NOPTS_VALUE && w.frames == 400, "waits: %f s of silence, %d frames", w.silence, w.frames);
        queue.frames = 0;
        process();
        CHECK(fabs(w.silence - 0.05) < 1e-6, "the queue is empty: silence");
        // The frame from after the jump is the second one queued.
        img.pts = 7.96;
        static struct { double pts; } after;
        after.pts = 8 + jump + 0.04;
        w.ctx.next_frames[0] = (void *)&img;
        w.ctx.next_frames[1] = (void *)&after;
        w.ctx.num_next_frames = 2;
        CHECK(process(), "the sound goes on");
        CHECK(w.ao.jump_resync && !w.ao.jump_reset, "the frame before the jump is still to come");
        CHECK(!audio_resync_at_jump(&w.ctx, 7.96) && w.ao.jump_resync, "a frame from before");
        CHECK(audio_resync_at_jump(&w.ctx, after.pts) && !w.ao.jump_resync, "a frame from after");
        CHECK(fabs(w.ctx.delay - (w.ao.last_out_pts - after.pts)) < 1e-9, "delay");
        done();
    }

    test_eof();
    printf("audio gap: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
