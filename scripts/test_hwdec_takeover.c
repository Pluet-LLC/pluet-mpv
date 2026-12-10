// See test_hwdec_recovery.sh. The decoder that takes over from a hardware
// decoder which failed mid-stream (patch 0373): send_packet(), handle_err(),
// receive_frame() and the hwdec_gop_*() functions of video/decode/vd_lavc.c
// compiled VERBATIM, around a model of FFmpeg's decoders: a hardware one that
// fails where it is told to, and on every picture after that up to the next
// keyframe, and a software one that decodes whatever starts with a keyframe.
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define MP_NOPTS_VALUE (-0x1p+63)
#define MP_WARN(...) ((void)0)
#define MP_ERR(...) ((void)0)
#define MP_INFO(...) ((void)0)
#define MP_VERBOSE(...) ((void)0)
#define MP_DBG(...) ((void)0)
#define mp_assert(x) do { if (!(x)) abort(); } while (0)
#define AVERROR(e) (-(e))
#define AVERROR_EOF (-1000)
#define AVERROR_UNKNOWN (-1001)
#define AVERROR_INVALIDDATA (-1002)
#define EAGAIN 35
enum { AVDISCARD_DEFAULT = 0, AVDISCARD_ALL = 48 };
#define MP_TARRAY_GROW(ctx, arr, idx) ((arr) = realloc(arr, ((idx) + 1) * sizeof(*(arr))))
#define MP_TARRAY_APPEND(ctx, arr, num, ...) do { \
    MP_TARRAY_GROW(ctx, arr, num); (arr)[(num)++] = (__VA_ARGS__); } while (0)
#define MP_TARRAY_REMOVE_AT(arr, num, at) do { \
    memmove((arr) + (at), (arr) + (at) + 1, ((num) - (at) - 1) * sizeof(*(arr))); (num)--; } while (0)

struct demux_packet { double pts, dts; bool keyframe; size_t len; int index; };
static int live_packets;
static void talloc_free(void *p) { if (p) live_packets--; free(p); }
static struct demux_packet *demux_copy_packet(void *pool, struct demux_packet *pkt)
{
    struct demux_packet *copy = malloc(sizeof(*copy));
    *copy = *pkt;
    live_packets++;
    return copy;
}
static void demux_packet_pool_push(void *pool, struct demux_packet *p) { talloc_free(p); }

struct hwdec_opts {
    int software_fallback;
    int recover_keyframes;
    int recover_max_frames;
    double recover_max_time;
};
struct mp_image_ { void *hwctx; double pts; int index; bool garbage; };
#define mp_image mp_image_
typedef struct { int skip_frame; } AVCodecContext;
typedef struct lavc_ctx {
    struct hwdec_opts *hwdec_opts;
    AVCodecContext *avctx;
    void *avpkt, *hwdec_swpool;
    int codec_timebase;
    bool use_hwdec, hwdec_notified, hwdec_failed, hw_probing, eof_sent, intra_only;
    int hwdec_fail_count, hwdec_err_keyframes, wait_for_keyframe;
    double hwdec_err_start, hwdec_pkt_time, hwdec_pkt_pts, hwdec_err_key_pts;
    struct demux_packet **sent_packets, **requeue_packets, **gop_packets;
    int num_sent_packets, num_requeue_packets, num_gop_packets;
    size_t gop_bytes;
    bool gop_complete;
    double decoded_pts;
    bool skip_requeued;
    double skip_before, skip_upto;
    struct mp_image_ **delay_queue;
    int num_delay_queue, max_delay_queue;
    struct { bool copying; const char *method_name; } hwdec;
} vd_ffmpeg_ctx;
struct mp_filter { void *priv; void *packet_pool; };
struct mp_frame { int type; void *data; };
#define MP_FRAME_VIDEO 1
#define MAKE_FRAME(t, d) ((struct mp_frame){(t), (d)})

// --- The model of FFmpeg's decoders.
static AVCodecContext hw_avctx, sw_avctx;
// The hardware fails on the pictures from fail_from on, up to (not
// including) heal_at, and on what refers to a failed one. The pictures of an
// open GOP shown before its keyframe refer to the GOP before.
static int fail_from, heal_at;
static bool hw_broken;      // a picture failed since the last good keyframe
static bool hw_prev_broken; // the GOP before had a failed picture
static bool sw_started;     // the software decoder has had a keyframe
static double sw_key_pts;
static struct demux_packet *pending; // sent, not decoded yet
static bool pending_set, eof_pending;
static int fallbacks, hw_errors;

static void prepare_decoding(struct mp_filter *vd) {}
static bool is_skipped_leading(vd_ffmpeg_ctx *ctx, struct demux_packet *pkt) { return false; }
static struct demux_packet *to_send;
static void mp_set_av_packet(void *avpkt, struct demux_packet *pkt, int *tb) { to_send = pkt; }
static int avcodec_send_packet(AVCodecContext *avctx, void *avpkt)
{
    if (pending_set)
        return AVERROR(EAGAIN);
    if (!avpkt) {
        eof_pending = true;
        return 0;
    }
    static struct demux_packet held;
    held = *to_send;
    pending = &held;
    pending_set = true;
    return 0;
}

static void handle_err(struct mp_filter *vd);
static bool hwdec_skip_requeued(vd_ffmpeg_ctx *ctx, double pts);
static void send_queued_packet(struct mp_filter *vd);

// A decoded picture, as decode_frame() of vd_lavc.c takes it.
static void put(vd_ffmpeg_ctx *ctx, struct demux_packet p, bool garbage)
{
    struct mp_image_ *mpi = calloc(1, sizeof(*mpi));
    ctx->hwdec_fail_count = 0;
    ctx->hwdec_err_keyframes = 0;
    mpi->pts = p.pts;
    mpi->index = abs(p.index);
    mpi->garbage = garbage;
    if (hwdec_skip_requeued(ctx, mpi->pts)) {
        free(mpi);
        return;
    }
    ctx->decoded_pts = mpi->pts;
    MP_TARRAY_APPEND(ctx, ctx->delay_queue, ctx->num_delay_queue, mpi);
}

// An open GOP's keyframe comes out after the pictures shown before it, as
// decoders put pictures out in the order they are shown.
static struct demux_packet held;
static int held_for;       // leading pictures still to come before it
static bool held_garbage, held_due;

// decode_frame() of vd_lavc.c, with the model's avcodec_receive_frame().
static int decode_frame(struct mp_filter *vd)
{
    vd_ffmpeg_ctx *ctx = vd->priv;
    if (!ctx->avctx)
        return AVERROR_EOF;
    if (ctx->num_requeue_packets)
        send_queued_packet(vd);
    if (held_due) {
        held_due = false;
        put(ctx, held, held_garbage);
        return 0;
    }
    if (!pending_set)
        return eof_pending ? AVERROR_EOF : AVERROR(EAGAIN);
    struct demux_packet p = *pending;
    pending_set = false;
    bool garbage = false, failed = false;
    bool leading = p.index < 0;
    if (ctx->avctx == &hw_avctx) {
        if (p.keyframe) {
            hw_prev_broken = hw_broken;
            hw_broken = false;
        }
        if ((p.index >= fail_from && p.index < heal_at) || hw_broken) {
            hw_broken = true;
            failed = true;
        } else if (leading && hw_prev_broken) {
            failed = true;
        }
    } else {
        if (p.keyframe && !sw_started) {
            sw_started = true;
            sw_key_pts = p.pts;
        }
        // Without a keyframe first, or shown before the first one: nothing
        // that could be looked at.
        garbage = !sw_started || p.pts < sw_key_pts;
    }
    if (failed) {
        hw_errors++;
        handle_err(vd);
    } else if (p.keyframe && p.pts > p.dts) {
        held = p;
        held_garbage = garbage;
        held_for = 2;
        return AVERROR(EAGAIN);
    } else {
        put(ctx, p, garbage);
    }
    if (leading && held_for > 0 && --held_for == 0) {
        // (After an error the keyframe comes with the next call.)
        if (failed) {
            held_due = !ctx->hwdec_failed;
        } else {
            put(ctx, held, held_garbage);
        }
    }
    return failed ? AVERROR_INVALIDDATA : 0;
}

static void hwdec_gop_drop(vd_ffmpeg_ctx *ctx);
// force_fallback() of vd_lavc.c: uninit_avctx() (flush_all()), then the next
// decoder, which here is the software one.
static void force_fallback(struct mp_filter *vd)
{
    vd_ffmpeg_ctx *ctx = vd->priv;
    fallbacks++;
    for (int n = 0; n < ctx->num_delay_queue; n++)
        free(ctx->delay_queue[n]);
    ctx->num_delay_queue = 0;
    for (int n = 0; n < ctx->num_sent_packets; n++)
        talloc_free(ctx->sent_packets[n]);
    ctx->num_sent_packets = 0;
    for (int n = 0; n < ctx->num_requeue_packets; n++)
        talloc_free(ctx->requeue_packets[n]);
    ctx->num_requeue_packets = 0;
    hwdec_gop_drop(ctx);
    ctx->decoded_pts = MP_NOPTS_VALUE;
    ctx->hwdec_err_start = ctx->hwdec_pkt_time = MP_NOPTS_VALUE;
    ctx->hwdec_pkt_pts = ctx->hwdec_err_key_pts = MP_NOPTS_VALUE;
    ctx->eof_sent = false;
    ctx->hwdec_failed = false;
    ctx->hwdec_fail_count = ctx->hwdec_err_keyframes = 0;
    ctx->max_delay_queue = 0;
    ctx->hw_probing = false;
    ctx->use_hwdec = false;
    ctx->avctx = &sw_avctx;
    pending_set = eof_pending = false;
    sw_started = false;
    held_for = 0;
    held_due = false;
}
static struct mp_image_ *mp_img_swap_to_native(struct mp_image_ *i) { return i; }
static struct mp_image_ *mp_image_hw_download(struct mp_image_ *i, void *p) { return i; }
static void mp_image_unrefp(struct mp_image_ **i) {}

#include "hwdec_takeover_defs.inc"
#include "hwdec_takeover.inc"
#include "recover_defaults.inc"

static const struct hwdec_opts defaults = {
#include "defaults.inc"
};

// --- The stream, and mpv's side (lavc_process()).
#define FPS 24
struct stream {
    int frames, gop;
    bool open_gop;    // each keyframe but the first is followed by two
                      // pictures that are shown before it
    size_t packet_len;
    int delay;        // max_delay_queue of the hardware decoder
    bool unprobed;    // fails before it delivered anything
};

// Packet n in decoding order. A negative index marks a leading picture.
static struct demux_packet packet(const struct stream *s, int n)
{
    struct demux_packet p = { .pts = n / (double)FPS, .dts = n / (double)FPS, .len = s->packet_len,
                              .index = n, .keyframe = n % s->gop == 0 };
    if (s->open_gop && n >= 2 * s->gop && n % s->gop == 0) {
        p.pts = (n + 2) / (double)FPS;
    } else if (s->open_gop && n >= 2 * s->gop && (n % s->gop == 1 || n % s->gop == 2)) {
        p.pts = (n - 1) / (double)FPS;
        p.index = -n;
    }
    return p;
}

#define MAX_FRAMES 2000
struct result {
    int count, garbage, repeats, backwards, fallbacks, hw_errors, first_sw;
    bool shown[MAX_FRAMES];
    bool hw_at_end;
    int most_kept;
};

static struct result play(struct stream s, struct hwdec_opts opts)
{
    vd_ffmpeg_ctx ctx = { .hwdec_opts = &opts, .avctx = &hw_avctx, .avpkt = &to_send, .use_hwdec = true,
                          .hw_probing = true, .max_delay_queue = s.delay,
                          .hwdec_err_start = MP_NOPTS_VALUE, .hwdec_pkt_time = MP_NOPTS_VALUE,
                          .hwdec_pkt_pts = MP_NOPTS_VALUE, .hwdec_err_key_pts = MP_NOPTS_VALUE,
                          .decoded_pts = MP_NOPTS_VALUE };
    struct mp_filter vd = { .priv = &ctx };
    struct result r = { .first_sw = -1 };
    hw_broken = hw_prev_broken = sw_started = pending_set = eof_pending = false;
    held_for = 0;
    held_due = false;
    fallbacks = hw_errors = 0;
    if (s.unprobed)
        fail_from = 0;
    int next = 0;
    bool eof_given = false;
    double last_pts = MP_NOPTS_VALUE;
    for (int steps = 0; steps < 100000; steps++) {
        struct mp_frame f = {0};
        int ret = receive_frame(&vd, &f);
        if (ctx.num_gop_packets > r.most_kept)
            r.most_kept = ctx.num_gop_packets;
        if (f.type) {
            struct mp_image_ *i = f.data;
            r.count++;
            r.garbage += i->garbage;
            r.repeats += r.shown[i->index];
            r.backwards += last_pts != MP_NOPTS_VALUE && i->pts <= last_pts;
            r.shown[i->index] = true;
            if (ctx.avctx == &sw_avctx && r.first_sw < 0)
                r.first_sw = i->index;
            last_pts = i->pts;
            free(i);
        } else if (ret == AVERROR_EOF) {
            break;
        } else if (ret == AVERROR(EAGAIN)) {
            if (next < s.frames) {
                struct demux_packet p = packet(&s, next);
                if (send_packet(&vd, &p) != AVERROR(EAGAIN))
                    next++;
            } else if (!eof_given) {
                if (send_packet(&vd, NULL) != AVERROR(EAGAIN))
                    eof_given = true;
            } else {
                break;
            }
        }
    }
    r.fallbacks = fallbacks;
    r.hw_errors = hw_errors;
    r.hw_at_end = ctx.avctx == &hw_avctx;
    // What flush_all() frees.
    for (int n = 0; n < ctx.num_delay_queue; n++)
        free(ctx.delay_queue[n]);
    for (int n = 0; n < ctx.num_sent_packets; n++)
        talloc_free(ctx.sent_packets[n]);
    for (int n = 0; n < ctx.num_requeue_packets; n++)
        talloc_free(ctx.requeue_packets[n]);
    hwdec_gop_drop(&ctx);
    free(ctx.delay_queue);
    free(ctx.sent_packets);
    free(ctx.requeue_packets);
    free(ctx.gop_packets);
    CHECK(live_packets == 0, "%d packets were not freed", live_packets);
    live_packets = 0;
    return r;
}

// The pictures of [from, to) that were not shown, and whether all the others
// of the stream were.
static int missing(const struct result *r, int from, int to)
{
    int n = 0;
    for (int i = from; i < to; i++)
        n += !r->shown[i];
    return n;
}
static bool clean(const struct result *r)
{
    return r->garbage == 0 && r->repeats == 0 && r->backwards == 0;
}

// 0411: with Apple's defaults (test_hwdec_recovery.sh builds them with
// -DHWDEC_TEST_APPLE) the hardware is given two keyframes, however far they
// are; the decoder that takes over still starts at a keyframe.
static int apple_main(void)
{
    CHECK(defaults.software_fallback == 3 && defaults.recover_keyframes == 2 &&
          defaults.recover_max_frames == 240 && defaults.recover_max_time == 0,
          "Apple's defaults are 3 errors, 2 keyframes, 240 frames, no limit of time");
    struct stream film = { .frames = 480, .gop = 48, .packet_len = 100000 };
    struct result r;

    // One picture the hardware refuses: over at the next keyframe.
    fail_from = 100, heal_at = 101;
    r = play(film, defaults);
    CHECK(r.fallbacks == 0 && r.hw_at_end && clean(&r) && missing(&r, 0, 480) == 44,
          "Apple: one refused picture is no fallback (%d missing)", missing(&r, 0, 480));
    // A keyframe that fails once and a hardware decoder that is whole again
    // at the next: it stays (one keyframe gave it up for the rest of the file).
    fail_from = 100, heal_at = 150;
    r = play(film, defaults);
    CHECK(r.fallbacks == 0 && r.hw_at_end && clean(&r) && missing(&r, 0, 480) == 192 - 100,
          "Apple: a failed keyframe is not the end of the hardware decoder (%d fallbacks, %d missing)",
          r.fallbacks, missing(&r, 0, 480));
    // It fails for good: given up at the second keyframe, where the software
    // decoder starts, with that keyframe.
    fail_from = 100, heal_at = INT_MAX;
    r = play(film, defaults);
    CHECK(r.fallbacks == 1 && !r.hw_at_end && clean(&r) && r.first_sw == 192 && r.hw_errors == 93 &&
          missing(&r, 192, 480) == 0,
          "Apple: given up at the second keyframe, which the software decoder shows (first %d, %d errors)",
          r.first_sw, r.hw_errors);
    // A keyframe every 10 seconds: it is waited for (no 2 seconds), and one
    // refused picture is no fallback there either.
    struct stream sparse = { .frames = 720, .gop = 240, .packet_len = 100000 };
    fail_from = 300, heal_at = 301;
    r = play(sparse, defaults);
    CHECK(r.fallbacks == 0 && r.hw_at_end && missing(&r, 0, 720) == 180,
          "Apple: a far keyframe is waited for (%d fallbacks, %d missing)", r.fallbacks, missing(&r, 0, 720));
    // With no keyframe in reach, --hwdec-recover-max-frames; the software
    // decoder then starts at the keyframe before, and nothing is missing.
    struct stream sparser = { .frames = 960, .gop = 480, .packet_len = 100000 };
    fail_from = 100, heal_at = INT_MAX;
    r = play(sparser, defaults);
    CHECK(r.fallbacks == 1 && r.hw_errors == 240 && r.count == 960 && clean(&r),
          "Apple: then --hwdec-recover-max-frames (%d errors, %d shown)", r.hw_errors, r.count);
    // No more than 64 MiB is kept for the decoder that takes over.
    struct stream huge = { .frames = 720, .gop = 240, .packet_len = 2u << 20 };
    fail_from = heal_at = INT_MAX;
    r = play(huge, defaults);
    CHECK(HWDEC_GOP_MAX_BYTES == 64u << 20 && r.most_kept == 32 && r.count == 720,
          "at most 64 MiB of packets are kept (%d packets of 2 MiB)", r.most_kept);

    printf(failures ? "%d FAILED\n" : "hwdec takeover (Apple's defaults): all checks passed\n", failures);
    return failures ? 1 : 0;
}

int main(void)
{
#ifdef HWDEC_TEST_APPLE
    return apple_main();
#endif
    CHECK(defaults.software_fallback == 3 && defaults.recover_keyframes == 1 &&
          defaults.recover_max_frames == 240 && defaults.recover_max_time == 2.0,
          "the defaults are 3 errors, 1 keyframe, 240 frames, 2 seconds");
    struct stream film = { .frames = 480, .gop = 48, .packet_len = 100000 };
    struct result r;

    // Nothing fails: all of it, from the hardware, with no more kept than
    // the packets since the last keyframe.
    fail_from = heal_at = INT_MAX;
    r = play(film, defaults);
    CHECK(r.count == 480 && clean(&r) && r.fallbacks == 0 && r.hw_at_end, "a stream without errors (%d)", r.count);
    CHECK(r.most_kept == 48, "keeps one keyframe interval of packets (%d)", r.most_kept);

    // One picture the hardware refuses (and what refers to it): it is over
    // at the next keyframe, and the hardware stays.
    fail_from = 100, heal_at = 101;
    r = play(film, defaults);
    CHECK(r.fallbacks == 0 && r.hw_at_end && clean(&r), "one refused picture is no fallback");
    CHECK(missing(&r, 0, 480) == 144 - 100 && missing(&r, 100, 144) == 44,
          "and costs the pictures up to the next keyframe (%d)", missing(&r, 0, 480));

    // The hardware fails for good: the keyframe it fails on is where the
    // software decoder starts, with that keyframe. (It started a keyframe
    // later, and lost that one too.)
    fail_from = 100, heal_at = INT_MAX;
    r = play(film, defaults);
    CHECK(r.fallbacks == 1 && !r.hw_at_end && clean(&r), "a hardware decoder that fails for good is given up");
    CHECK(r.first_sw == 144 && missing(&r, 0, 480) == 44 && missing(&r, 100, 144) == 44,
          "and the software decoder shows the next keyframe and all after it (first %d, %d missing)",
          r.first_sw, missing(&r, 0, 480));
    CHECK(r.hw_errors == 45, "at the keyframe's own failure (%d errors)", r.hw_errors);

    // The same with pictures decoded but not put out yet at that time: they
    // are the next decoder's to put out, once.
    struct stream delayed = film;
    delayed.delay = 3;
    fail_from = 100, heal_at = INT_MAX;
    r = play(delayed, defaults);
    CHECK(r.fallbacks == 1 && clean(&r) && r.first_sw <= 144 && missing(&r, 0, 96) == 0 && missing(&r, 144, 480) == 0,
          "pictures the hardware had not put out yet are not lost or repeated (first %d)", r.first_sw);

    // A keyframe every 10 seconds: the picture stands still for 2 seconds
    // of the stream, no longer, and then nothing at all is missing: the
    // software decoder starts at the keyframe before, and puts out what was
    // not shown.
    struct stream sparse = { .frames = 720, .gop = 240, .packet_len = 100000 };
    fail_from = 300, heal_at = INT_MAX;
    r = play(sparse, defaults);
    CHECK(r.fallbacks == 1 && clean(&r), "a far keyframe is not waited for");
    CHECK(r.hw_errors == 2 * FPS + 1, "but 2 seconds of the stream (%d errors)", r.hw_errors);
    CHECK(r.count == 720 && missing(&r, 0, 720) == 0 && r.first_sw == 300,
          "and no picture is missing after it (%d of 720, first %d)", r.count, r.first_sw);
    // One refused picture there: the same.
    fail_from = 300, heal_at = 301;
    r = play(sparse, defaults);
    CHECK(r.fallbacks == 1 && clean(&r) && r.count == 720, "one refused picture far from a keyframe (%d)", r.count);
    // --hwdec-recover-max-time=0: the keyframe is waited for, or 240 frames.
    struct hwdec_opts untimed = defaults;
    untimed.recover_max_time = 0;
    fail_from = 300, heal_at = 301;
    r = play(sparse, untimed);
    CHECK(r.fallbacks == 0 && missing(&r, 0, 720) == 180, "--hwdec-recover-max-time=0 (%d missing)", missing(&r, 0, 720));
    struct stream sparser = { .frames = 960, .gop = 480, .packet_len = 100000 };
    fail_from = 100, heal_at = INT_MAX;
    r = play(sparser, untimed);
    CHECK(r.fallbacks == 1 && r.hw_errors == 240 && r.count == 960 && clean(&r),
          "then --hwdec-recover-max-frames (%d errors, %d shown)", r.hw_errors, r.count);

    // An open GOP: the pictures before its keyframe refer to the failed
    // ones, and fail too. That is not the keyframe's failure,
    struct stream open = { .frames = 480, .gop = 48, .packet_len = 100000, .open_gop = true };
    fail_from = 100, heal_at = 101;
    r = play(open, defaults);
    CHECK(r.fallbacks == 0 && r.hw_at_end && clean(&r), "an open GOP leading pictures failing is no fallback (%d fallbacks, %d garbage, %d repeats, %d backwards)", r.fallbacks, r.garbage, r.repeats, r.backwards);
    CHECK(missing(&r, 0, 480) == 46, "(%d missing)", missing(&r, 0, 480));
    // and when the keyframe fails, the software decoder does not put them
    // out: it has nothing they refer to.
    fail_from = 100, heal_at = INT_MAX;
    r = play(open, defaults);
    CHECK(r.fallbacks == 1 && clean(&r) && r.first_sw == 144, "an open GOP keyframe failing (first %d; %d fallbacks, %d garbage, %d repeats, %d backwards)", r.first_sw, r.fallbacks, r.garbage, r.repeats, r.backwards);
    CHECK(missing(&r, 147, 480) == 0 && !r.shown[145] && !r.shown[146],
          "its leading pictures are not shown, all after it are");

    // --hwdec-recover-keyframes=2 waits for a second keyframe, as it did.
    struct hwdec_opts two = defaults;
    two.recover_keyframes = 2;
    two.recover_max_time = 0;
    fail_from = 100, heal_at = INT_MAX;
    r = play(film, two);
    CHECK(r.fallbacks == 1 && clean(&r) && r.first_sw == 192 && r.hw_errors == 93,
          "--hwdec-recover-keyframes=2 (first %d, %d errors)", r.first_sw, r.hw_errors);
    // =0 is upstream mpv's count of errors; the software decoder is still
    // given the pictures since the keyframe, so nothing is missing.
    struct hwdec_opts upstream = defaults;
    upstream.recover_keyframes = 0;
    r = play(film, upstream);
    CHECK(r.fallbacks == 1 && r.hw_errors == 3 && r.count == 480 && clean(&r),
          "--hwdec-recover-keyframes=0 (%d errors, %d shown)", r.hw_errors, r.count);

    // A hardware decoder that never delivered anything: the packets from the
    // start go to the next one, as before.
    struct stream unprobed = film;
    unprobed.unprobed = true;
    heal_at = INT_MAX;
    r = play(unprobed, defaults);
    CHECK(r.fallbacks == 1 && r.hw_errors == 3 && r.count == 480 && clean(&r) && r.first_sw == 0,
          "a decoder that fails from the start (%d shown)", r.count);

    // More since the keyframe than is kept (64 MiB since 0411, 192 MiB
    // before; 4096 packets): the next decoder waits for a keyframe, as it
    // did before.
    struct stream huge = { .frames = 720, .gop = 240, .packet_len = 2u << 20 };
    fail_from = 300, heal_at = INT_MAX;
    r = play(huge, defaults);
    CHECK(r.fallbacks == 1 && r.garbage > 0 && r.most_kept == 32 && !r.shown[300] && r.shown[480],
          "too much to keep (%d packets kept at most)", r.most_kept);
    struct stream endless = { .frames = 5000 < MAX_FRAMES ? 5000 : MAX_FRAMES, .gop = 100000, .packet_len = 100 };
    fail_from = heal_at = INT_MAX;
    r = play(endless, defaults);
    CHECK(r.count == endless.frames && r.most_kept <= 4096, "a stream with one keyframe (%d kept)", r.most_kept);

    printf(failures ? "%d FAILED\n" : "hwdec takeover: all checks passed\n", failures);
    return failures ? 1 : 0;
}
