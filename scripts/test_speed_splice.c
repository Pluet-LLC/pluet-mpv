// See test_speed_splice.sh.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CLOSE(a, b) CHECK(fabs((a) - (b)) < 1e-6)

#define MP_NOPTS_VALUE (-0x1p+63)
#define MPMAX(a, b) ((a) > (b) ? (a) : (b))
#define MPMIN(a, b) ((a) > (b) ? (b) : (a))
#define MP_VERBOSE(...) ((void)0)
#define MP_TARRAY_APPEND(ctx, p, idx, ...) do { \
        (p) = realloc((p), ((idx) + 1) * sizeof((p)[0])); \
        (p)[(idx)++] = (__VA_ARGS__); \
    } while (0)

enum mp_frame_type { MP_FRAME_NONE, MP_FRAME_AUDIO, MP_FRAME_EOF };
struct mp_frame { enum mp_frame_type type; void *data; };
#define MP_NO_FRAME ((struct mp_frame){0})

// An audio frame: samples of output at rate, made at speed (one sample takes
// speed / rate media seconds), as mp_aframe's effective rate has it.
struct mp_aframe { double pts; int samples; double rate, speed; };
static double eff_rate(struct mp_aframe *a) { return a->rate / a->speed; }
static double mp_aframe_get_pts(struct mp_aframe *a) { return a->pts; }
static int mp_aframe_get_size(struct mp_aframe *a) { return a->samples; }
static double mp_aframe_end_pts(struct mp_aframe *a)
{
    return a->pts + a->samples / eff_rate(a);
}
// As audio/aframe.c (start only).
static void mp_aframe_clip_timestamps(struct mp_aframe *f, double start, double end)
{
    (void)end;
    double f_end = mp_aframe_end_pts(f);
    if (start != MP_NOPTS_VALUE && f->pts < start) {
        if (f_end <= start) {
            f->samples = 0;
            f->pts = f_end;
        } else {
            int skip = (start - f->pts) * eff_rate(f);
            f->pts += skip / eff_rate(f);
            f->samples -= skip;
        }
    }
}

static int unrefs;
static void mp_frame_unref(struct mp_frame *frame)
{
    if (frame->data)
        unrefs++;
    free(frame->data);
    *frame = MP_NO_FRAME;
}

#include "speed_splice_types.inc"
#include "speed_splice_defs.inc"

struct ao { double delay; double cut_ok_from, cut_ok_to; int cuts; double keep_min, keep_max; };
struct MPContext {
    double audio_speed, video_speed, delay;
    int video_status;
    struct ao *ao;
    struct ao_chain *ao_chain;
};
struct mp_pin { struct mp_frame queue[256]; int num; };
struct mp_filter { struct mp_pin *ppins[1]; int progress; };

static double ao_get_delay(struct ao *ao) { return ao->delay; }
// The output keeps the first point in [cut_ok_from, cut_ok_to] the window
// allows (a buffer start that far ahead), dropping all after it.
static double ao_cut(struct ao *ao, double keep_min, double keep_max)
{
    ao->cuts++;
    ao->keep_min = keep_min;
    ao->keep_max = keep_max;
    double at = MPMAX(keep_min, ao->cut_ok_from);
    if (at > keep_max || at > ao->cut_ok_to)
        return -1;
    double dropped = ao->delay - at;
    ao->delay = at;
    return dropped;
}
static bool mp_pin_out_request_data(struct mp_pin *p) { return p->num > 0; }
static struct mp_frame mp_pin_out_read(struct mp_pin *p)
{
    if (!p->num)
        return MP_NO_FRAME;
    struct mp_frame f = p->queue[0];
    memmove(p->queue, p->queue + 1, (--p->num) * sizeof(p->queue[0]));
    return f;
}
static void mp_filter_internal_mark_progress(struct mp_filter *f) { f->progress++; }

#include "speed_splice.inc"

static struct mp_frame aframe(double pts, int samples, double speed)
{
    struct mp_aframe *a = malloc(sizeof(*a));
    *a = (struct mp_aframe){ pts, samples, 48000, speed };
    return (struct mp_frame){ MP_FRAME_AUDIO, a };
}

// The output time of the queue, from the playing point to the written pts,
// is the sum of its parts at their speeds; the two walks are each other's
// inverse.
static void speed_points(void)
{
    struct ao_chain c = { .last_out_pts = 20 };
    // Before 10 at 1x, 10..14 at 2x, after 14 at 0.5x (the current speed).
    c.speed_seg[0] = (struct audio_speed_seg){ 10, 1 };
    c.speed_seg[1] = (struct audio_speed_seg){ 14, 2 };
    c.num_speed_seg = 2;
    // 20..14 at 0.5x: 12 s of output; 14..10 at 2x: 2 s; then 1x.
    CLOSE(queued_out_back(&c, 0.5, 6), 12);
    CLOSE(queued_out_back(&c, 0.5, 8), 13);
    CLOSE(queued_out_back(&c, 0.5, 10), 14);
    CLOSE(queued_out_back(&c, 0.5, 11), 15);
    CLOSE(queued_media_back(&c, 0.5, 12), 6);
    CLOSE(queued_media_back(&c, 0.5, 13), 8);
    CLOSE(queued_media_back(&c, 0.5, 15), 11);
    for (double out = 0; out < 20; out += 0.37)
        CLOSE(queued_out_back(&c, 0.5, queued_media_back(&c, 0.5, out)), out);
    // The speed just before a pts.
    CLOSE(queued_speed_at(&c, 0.5, 9), 1);
    CLOSE(queued_speed_at(&c, 0.5, 10), 1);
    CLOSE(queued_speed_at(&c, 0.5, 12), 2);
    CLOSE(queued_speed_at(&c, 0.5, 15), 0.5);
    // Played points go; one not reached yet stays.
    queued_speed_prune(&c, 11);
    CHECK(c.num_speed_seg == 1 && c.speed_seg[0].pts == 14);
    queued_speed_prune(&c, 14);
    CHECK(c.num_speed_seg == 0);
    // None: one speed, as before.
    CLOSE(queued_media_back(&c, 0.5, 4), 2);
    CLOSE(queued_out_back(&c, 0.5, 2), 4);
}

struct rig {
    struct MPContext mpctx;
    struct ao ao;
    struct ao_chain c;
    struct mp_pin pin;
    struct mp_filter f;
};

// 1x to 2x: the output holds 2.5 s at 1x up to pts 12.5, so 10.0 plays.
static void rig_init(struct rig *r)
{
    *r = (struct rig){ 0 };
    r->ao = (struct ao){ .delay = 2.5, .cut_ok_from = 0.3, .cut_ok_to = 2.5 };
    r->mpctx = (struct MPContext){ .audio_speed = 2, .delay = 2.5,
                                   .video_status = STATUS_PLAYING, .ao = &r->ao };
    r->c = (struct ao_chain){ .mpctx = &r->mpctx, .ao = &r->ao,
                              .last_out_pts = 12.5, .splice_pending = true,
                              .splice_end = 12.5, .splice_tried = MP_NOPTS_VALUE };
    r->c.speed_seg[0] = (struct audio_speed_seg){ 12.5, 1 };
    r->c.num_speed_seg = 1;
    r->f.ppins[0] = &r->pin;
}

// What the chain makes again from 9.9 on at 2x, in frames of 0.02 s media.
static void feed(struct rig *r, double from, double to)
{
    for (double pts = from; pts < to - 1e-9; pts += 0.02)
        r->pin.queue[r->pin.num++] = aframe(pts, 480, 2);
}

static void run(struct rig *r, int times)
{
    for (int n = 0; n < times; n++)
        splice_process(&r->c, &r->f);
}

static double played_pts(struct rig *r)
{
    return r->c.last_out_pts - queued_media_back(&r->c, r->mpctx.audio_speed, r->ao.delay);
}

// The old sound plays on until what's held reaches a point the output can cut
// at; then the new sound follows it exactly there.
static void cut_in(void)
{
    struct rig r;
    rig_init(&r);
    CLOSE(played_pts(&r), 10);

    // Made up to 10.2: not to 10.3, the earliest cut (0.3 s at 1x).
    feed(&r, 9.9, 10.2);
    run(&r, 15);
    CHECK(r.c.splice_pending);
    CHECK(r.c.num_held == 15);
    CLOSE(played_pts(&r), 10);
    // A cut was asked for no further than what's held reaches.
    CHECK(r.ao.cuts >= 1);
    CHECK(r.ao.keep_max <= 0.2 + 1e-9);
    CHECK(r.ao.keep_min >= SPLICE_MIN_LEAD - 1e-9);

    // More: it reaches 10.3 and further.
    feed(&r, 10.2, 10.6);
    run(&r, 40);
    CHECK(!r.c.splice_pending);
    CHECK(r.c.refill_paced);
    // Cut at 10.3; the new sound starts there, to the sample.
    CLOSE(r.c.last_out_pts, 10.3);
    CLOSE(r.ao.delay, 0.3);
    struct mp_aframe *first = r.c.held[0].data;
    CHECK(fabs(first->pts - 10.3) < 2.0 / 24000);
    CHECK(first->pts <= 10.3 + 1e-9);
    // Nothing held starts before it; the frames before it went.
    for (int n = 0; n < r.c.num_held; n++)
        CHECK(((struct mp_aframe *)r.c.held[n].data)->pts >= 10.3 - 2.0 / 24000);
    // Up to 10.3 at 1x, on at 2x; the playing point didn't move.
    CHECK(r.c.num_speed_seg == 1);
    CLOSE(r.c.speed_seg[0].pts, 10.3);
    CLOSE(r.c.speed_seg[0].speed, 1);
    CLOSE(played_pts(&r), 10);
    // The video's account of the written audio lost what was dropped.
    CLOSE(r.mpctx.delay, 2.5 - (12.5 - 10.3));
    // The new sound once written: 0.1 s of output is 0.2 s media past 10.3,
    // and the playing point still 10.
    r.c.last_out_pts = 10.5;
    r.ao.delay = 0.4;
    CLOSE(played_pts(&r), 10);
    for (int n = 0; n < r.c.num_held; n++)
        mp_frame_unref(&r.c.held[n]);
    free(r.c.held);
    while (r.pin.num) {
        struct mp_frame fr = mp_pin_out_read(&r.pin);
        mp_frame_unref(&fr);
    }
}

// An output that can't cut (paused, or no point in reach): the new sound
// follows all of the old.
static void no_cut(void)
{
    struct rig r;
    rig_init(&r);
    r.ao.cut_ok_to = -1;
    feed(&r, 9.9, 12.7);
    run(&r, 400);
    CHECK(!r.c.splice_pending);
    CLOSE(r.c.last_out_pts, 12.5);
    CLOSE(r.ao.delay, 2.5);
    CLOSE(r.mpctx.delay, 2.5);
    struct mp_aframe *first = r.c.held[0].data;
    CHECK(first->pts <= 12.5 + 1e-9 && first->pts > 12.5 - 2.0 / 24000);
    CLOSE(played_pts(&r), 10);
    // Reading stopped once what's held reached the old end.
    CHECK(r.pin.num > 0);
    for (int n = 0; n < r.c.num_held; n++)
        mp_frame_unref(&r.c.held[n]);
    free(r.c.held);
    while (r.pin.num) {
        struct mp_frame fr = mp_pin_out_read(&r.pin);
        mp_frame_unref(&fr);
    }
}

// The end of the stream before the old sound's end: no cut, and the end is
// held too, to go out after what's held.
static void eof_while_pending(void)
{
    struct rig r;
    rig_init(&r);
    feed(&r, 9.9, 10.0);
    r.pin.queue[r.pin.num++] = (struct mp_frame){ MP_FRAME_EOF, NULL };
    r.ao.cut_ok_to = -1;
    run(&r, 20);
    CHECK(!r.c.splice_pending);
    CLOSE(r.c.last_out_pts, 12.5);
    // The frames before 12.5 went; the end stays.
    CHECK(r.c.num_held == 1 && r.c.held[0].type == MP_FRAME_EOF);
    free(r.c.held);
}

// The A/V difference takes the time until a frame is shown at the speed of
// the sound that plays in it: right after a change, the old one.
static void media_ahead(void)
{
    struct ao_chain c = { .last_out_pts = 20 };
    c.speed_seg[0] = (struct audio_speed_seg){ 10, 1 };
    c.speed_seg[1] = (struct audio_speed_seg){ 14, 2 };
    c.num_speed_seg = 2;
    struct ao ao = { .delay = 15 };
    struct MPContext mpctx = { .audio_speed = 0.5, .video_speed = 0.5,
                               .ao = &ao, .ao_chain = &c };
    // Playing 9 (1 s at 1x back from 10); the next 2 s of output play 1 s
    // at 1x and 1 s at 2x: 3 s of media, not 1 at the current speed.
    CLOSE(audio_media_ahead(&mpctx, 2), 3);
    // Past the whole queue nothing more is counted.
    CLOSE(audio_media_ahead(&mpctx, 20), 11);
    // Without speed points: the current speed.
    c.num_speed_seg = 0;
    CLOSE(audio_media_ahead(&mpctx, 2), 1);
}

int main(void)
{
    speed_points();
    media_ahead();
    cut_in();
    no_cut();
    eof_while_pending();
    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("test_speed_splice: ok\n");
    return 0;
}
