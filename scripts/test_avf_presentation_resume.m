// See test_avf_presentation_resume.sh.
#import <Foundation/Foundation.h>
#include <CoreMedia/CoreMedia.h>

#define MP_TIME_MS_TO_NS(x) ((int64_t)(x) * 1000000)
#define MS(x) ((int64_t)((x) * 1e6))
typedef NSInteger AVQueuedSampleBufferRenderingStatus;
enum { AVQueuedSampleBufferRenderingStatusFailed = 2 };
@interface AVSampleBufferDisplayLayer : NSObject {
@public
    bool failed;
    CMSampleBufferRef queued[64];
    int n;
}
@end
@implementation AVSampleBufferDisplayLayer
@end
struct mp_image { int refs; };
static int live_images;
static struct mp_image *mp_image_new_ref(struct mp_image *i) { i->refs++; live_images++; return i; }
static void mp_image_unrefp(struct mp_image **i) { if (*i) { (*i)->refs--; live_images--; } *i = NULL; }
struct vo { struct priv *priv; bool want_redraw; };
static void __attribute__((format(printf, 2, 3))) MP_WARN(struct vo *vo, const char *f, ...) { (void)vo; (void)f; }

#include "clock.inc"
#define RING 16
struct priv {
    AVSampleBufferDisplayLayer *displayLayer, *osdLayer;
    int64_t last_display_recovery_ns, last_not_ready_drop_ns, last_video_enqueue_ns, osd_change_id;
    bool monotonic_told, timebase_anchor_valid, picture_due, osd_needs_enqueue, osd_layer_dirty, presentation_host,
         playback_paused;
    int not_ready_drop_count;
    CMTimebaseRef timebase;
    struct avf_host_clock host_clock;
    struct { struct mp_image *img; int64_t stamp_ns; CMSampleBufferRef buf; } host_ring[RING];
    int host_ring_n;
};
static int64_t now_ns;
static int64_t mp_time_ns(void) { return now_ns; }
static int64_t cm_time_to_ns(CMTime t) { return CMTimeConvertScale(t, 1000000000, kCMTimeRoundingMethod_Default).value; }
static int64_t current_media_time_ns(struct priv *p) { (void)p; return 0; }
static AVQueuedSampleBufferRenderingStatus sample_buffer_renderer_status(AVSampleBufferDisplayLayer *l)
{ return l->failed ? AVQueuedSampleBufferRenderingStatusFailed : 1; }
static bool sample_buffer_renderer_requires_flush(AVSampleBufferDisplayLayer *l) { (void)l; return false; }
static bool sample_buffer_renderer_is_ready(AVSampleBufferDisplayLayer *l) { return !l->failed; }
static void sample_buffer_renderer_flush(AVSampleBufferDisplayLayer *l) { if (l) { l->n = 0; l->failed = false; } }
static void sample_buffer_renderer_enqueue(AVSampleBufferDisplayLayer *l, CMSampleBufferRef b) { l->queued[l->n++] = b; }
static void rate_switch_cancel(struct priv *p) { (void)p; }
#include "ring.inc"
_Static_assert(AVF_HOST_RING == RING, "the ring's size");

static int failures;
static void check(bool ok, const char *what) { if (!ok) { failures++; printf("FAIL: %s\n", what); } }

static const int64_t frame_ns = 41708333;
static struct mp_image image;
static CMSampleBufferRef sample(int64_t stamp)
{
    CMSampleTimingInfo t = {.duration = kCMTimeInvalid, .decodeTimeStamp = kCMTimeInvalid,
                            .presentationTimeStamp = CMTimeMake(stamp, 1000000000)};
    CMSampleBufferRef b = NULL;
    CMSampleBufferCreate(NULL, NULL, true, NULL, NULL, NULL, 0, 1, &t, 0, NULL, &b);
    return b;
}
// The frames of a 24p film, handed over 128 ms ahead, to the time now_ns.
static int64_t play(struct priv *p, int64_t last)
{
    while (last + frame_ns <= now_ns + p->host_clock.shift_ns + MS(128)) {
        last += frame_ns;
        CMSampleBufferRef b = sample(last);
        sample_buffer_renderer_enqueue(p->displayLayer, b);
        host_ring_push(p, &image, last, b);
        CFRelease(b);
        // The layer lets go of what it has shown.
        if (p->displayLayer->n > 8) {
            memmove(p->displayLayer->queued, p->displayLayer->queued + 1, 8 * sizeof(CMSampleBufferRef));
            p->displayLayer->n--;
        }
    }
    return last;
}
// The time (ms) from the clock's now for which the layer has no frame due when
// one is: the picture would stand.
static double gap(struct priv *p, int64_t last)
{
    int64_t t = host_clock_now(p), stand = 0;
    for (int64_t due = last; due > t; due -= frame_ns) {
        bool there = false;
        for (int i = 0; i < p->displayLayer->n; i++)
            there |= cm_time_to_ns(CMSampleBufferGetPresentationTimeStamp(p->displayLayer->queued[i])) == due;
        stand += there ? 0 : frame_ns;
    }
    return stand / 1e6;
}

int main(void)
{
    @autoreleasepool {
        struct priv p = {.presentation_host = true, .displayLayer = [AVSampleBufferDisplayLayer new],
                         .osdLayer = [AVSampleBufferDisplayLayer new]};
        struct vo vo = {&p, false};
        now_ns = MS(100000);
        int64_t last = now_ns;
        for (int n = 0; n < 200; n++) { now_ns += MS(10); last = play(&p, last); }

        // Playing: nothing of what is due is missing, and no redraw comes between.
        recover_display_layer(&vo, "presentation resume", true);
        double g = gap(&p, last);
        printf("Control Center closed while playing: the picture stands %.0f ms\n", g);
        check(g == 0, "the frames queued go on");
        check(p.displayLayer->n >= 3 && cm_time_to_ns(CMSampleBufferGetPresentationTimeStamp(p.displayLayer->queued[0]))
              <= now_ns, "the frame on screen goes first");
        check(!vo.want_redraw, "no redraw between them");
        for (int n = 0; n < 100; n++) { now_ns += MS(10); last = play(&p, last); }
        check(gap(&p, last) == 0, "and it plays on");

        // Paused: what the clock counts as queued is there for the resume.
        p.host_clock.stopped = true;
        p.host_clock.stopped_ns = now_ns;
        recover_display_layer(&vo, "presentation resume", true);
        g = gap(&p, last);
        printf("and while paused: %.0f ms of the next Play\n", g);
        check(g == 0, "the frames queued at the pause are there for the resume");
        check(vo.want_redraw, "a paused picture is asked for again");
        p.host_clock.stopped = false;

        // A layer that failed gets none of what it may have failed over.
        p.last_display_recovery_ns = 0;
        p.displayLayer->failed = true;
        recover_display_layer(&vo, "layer recovery request", false);
        check(p.displayLayer->n == 0, "nothing handed back after a failure");
        p.displayLayer->failed = true;
        recover_display_layer(&vo, "presentation resume", true);
        check(p.displayLayer->n == 0, "nor when the app comes back to one");

        host_ring_clear(&p);
        check(!live_images && !p.host_ring_n, "nothing is held after the end");
        puts(failures ? "presentation resume: FAILED" : "presentation resume: all passed");
    }
    return failures != 0;
}
