// See test_avf_layer_failures.sh.
#import <Foundation/Foundation.h>
#include <CoreMedia/CoreMedia.h>
#include <math.h>
#include <stdatomic.h>

#define MP_TIME_MS_TO_NS(x) ((int64_t)(x) * 1000000)
#define MS(x) ((int64_t)(x) * 1000000)
typedef NSInteger AVQueuedSampleBufferRenderingStatus;
enum { AVQueuedSampleBufferRenderingStatusFailed = 2 };
@interface Renderer : NSObject
@property(readonly) NSError *error;
@end
@implementation Renderer
- (NSError *)error { return [NSError errorWithDomain:@"test" code:-1 userInfo:nil]; }
@end
// A layer that fails `fails_after` after it took a frame (-1: never).
@interface AVSampleBufferDisplayLayer : NSObject {
@public
    int64_t took_ns, fails_after, shown;
    int flushes;
}
@property(readonly) Renderer *sampleBufferRenderer;
@end
@implementation AVSampleBufferDisplayLayer
- (Renderer *)sampleBufferRenderer { return [[Renderer new] autorelease]; }
@end

static int64_t now_ns;
static int64_t mp_time_ns(void) { return now_ns; }
struct vo { struct priv *priv; bool want_redraw; };
static void __attribute__((format(printf, 2, 3))) MP_WARN(struct vo *vo, const char *f, ...) { (void)vo; (void)f; }
#define MP_VERBOSE MP_WARN
#define MP_ERR MP_WARN
enum { VO_EVENT_REOPEN_DECODER = 1 << 8, VO_EVENT_PICTURE_FAILED = 1 << 9 };
static int reopens, give_ups;
static void vo_event(struct vo *vo, int event)
{
    (void)vo;
    reopens += event == VO_EVENT_REOPEN_DECODER;
    give_ups += event == VO_EVENT_PICTURE_FAILED;
}
#include "clock.inc"
#include "region.inc"
struct priv {
    AVSampleBufferDisplayLayer *displayLayer, *osdLayer;
    int64_t last_display_recovery_ns, last_not_ready_drop_ns, last_video_enqueue_ns, osd_change_id;
    bool monotonic_told, timebase_anchor_valid, picture_due, osd_needs_enqueue, osd_layer_dirty;
    int not_ready_drop_count, diag_wait_count, diag_drop_count;
    int64_t diag_wait_total_ns;
    CMTimebaseRef timebase;
    struct avf_host_clock host_clock;
    atomic_bool app_inactive;
#ifdef HAVE_LAYER_FAILURES
    struct avf_layer_failures layer_failures;
#endif
};
static bool failed(AVSampleBufferDisplayLayer *l)
{ return l->took_ns && l->fails_after >= 0 && now_ns - l->took_ns >= l->fails_after; }
static AVQueuedSampleBufferRenderingStatus sample_buffer_renderer_status(AVSampleBufferDisplayLayer *l)
{ return failed(l) ? AVQueuedSampleBufferRenderingStatusFailed : 1; }
static bool sample_buffer_renderer_requires_flush(AVSampleBufferDisplayLayer *l) { (void)l; return false; }
static bool sample_buffer_renderer_is_ready(AVSampleBufferDisplayLayer *l) { return !failed(l); }
static void sample_buffer_renderer_flush(AVSampleBufferDisplayLayer *l) { if (l) { l->took_ns = 0; l->flushes++; } }
static int64_t cm_time_to_ns(CMTime t) { return CMTimeConvertScale(t, 1000000000, kCMTimeRoundingMethod_Default).value; }
static int64_t current_media_time_ns(struct priv *p) { (void)p; return 0; }
static void rate_switch_cancel(struct priv *p) { (void)p; }
static int host_ring_hand_over(struct vo *vo) { (void)vo; return 0; }
static void vo_increment_drop_count(struct vo *vo, int64_t n) { (void)vo; (void)n; }
static void wait_for_renderer_ready(struct priv *p, AVSampleBufferDisplayLayer *l, int64_t until)
{ (void)p; (void)l; now_ns = until; }
#include "vo.inc"

static int failures;
static void check(bool ok, const char *what) { if (!ok) { failures++; printf("FAIL: %s\n", what); } }

// A 24p film for ms, each frame handed over 128 ms ahead. Returns how many the
// layer took.
static int play(struct vo *vo, int ms)
{
    struct priv *p = vo->priv;
    int took = 0;
    for (int64_t end = now_ns + MS(ms); now_ns < end; ) {
        int64_t next = now_ns + 41708333;
        if (wait_until_ready_for_more_media_data(vo, now_ns + MS(128), false)) {
            if (!p->displayLayer->took_ns)
                p->displayLayer->took_ns = now_ns;
            p->last_video_enqueue_ns = now_ns;
            took++;
        }
        now_ns = next > now_ns ? next : now_ns;
    }
    return took;
}

int main(void)
{
    @autoreleasepool {
        now_ns = MS(100000);
        struct priv p = {.displayLayer = [AVSampleBufferDisplayLayer new],
                         .osdLayer = [AVSampleBufferDisplayLayer new]};
        struct vo vo = {&p, false};
        AVSampleBufferDisplayLayer *layer = p.displayLayer;

        layer->fails_after = -1;
        play(&vo, 60000);
        check(!reopens && !give_ups && !layer->flushes, "a layer that is well is left alone");

        // One failure, and one now and then: a flush is all.
        for (int n = 0; n < 20; n++) {
            layer->fails_after = 0;
            play(&vo, 45);
            layer->fails_after = -1;
            play(&vo, 5000);
        }
        check(layer->flushes >= 20 && !reopens && !give_ups, "a layer that comes back is flushed, no more");

        // The frames themselves: each time the layer takes one it fails.
        layer->fails_after = MS(30);
        int64_t from = now_ns;
        while (!reopens && now_ns - from < MS(20000))
            play(&vo, 50);
        printf("fails each time: the decoder is opened again after %.1f s\n", (now_ns - from) / 1e9);
        check(reopens == 1 && now_ns - from < MS(4000), "a layer that keeps failing asks for the decoder");

        // It helps: that was all.
        layer->fails_after = -1;
        play(&vo, 120000);
        check(reopens == 1 && !give_ups, "the picture is back");

        // It does not: the video cannot be shown, which is told once more only
        // after the decoder's turn.
        layer->fails_after = MS(30);
        play(&vo, 2500);
        check(reopens == 2 && !give_ups, "again, later: the decoder first");
        from = now_ns;
        while (!give_ups && now_ns - from < MS(20000))
            play(&vo, 50);
        printf("and still: given up after %.1f s more\n", (now_ns - from) / 1e9);
        check(reopens == 2 && give_ups == 1 && now_ns - from < MS(4000), "then the video is given up");

        // While the app is not active the system may take the layer away.
        reopens = give_ups = 0;
        now_ns += MS(100000);
        atomic_store(&p.app_inactive, true);
        play(&vo, 60000);
        check(!reopens && !give_ups, "nothing is said while the app is not active");
    }
    puts(failures ? "layer failures: FAILED" : "layer failures: all passed");
    return failures != 0;
}
