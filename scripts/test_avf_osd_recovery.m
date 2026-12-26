// A subtitle change queued on the OSD layer when the layers are flushed to
// recover them (patch 0326): vo_avfoundation's own recover_display_layer(),
// display_layer_needs_recovery(), enqueue_osd_sample() and
// create_osd_sample_buffer(), compiled verbatim from the final Apple series by
// test_avf_osd_recovery.sh, with the layers replaced by queues. The render
// thread posts a list only when the OSD changes, so here each frame only asks
// for what is due, as flip_page() does.
#import <Foundation/Foundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>

#define MP_TIME_MS_TO_NS(x) ((int64_t)(x) * 1000000)

typedef NSInteger AVQueuedSampleBufferRenderingStatus;
enum { AVQueuedSampleBufferRenderingStatusFailed = 2 };

@interface AVSampleBufferDisplayLayer : NSObject {
@public
    bool failed, not_ready, flush_wanted;
    int queued[16], n, flushes;
}
@end
@implementation AVSampleBufferDisplayLayer
@end

struct vo { struct priv *priv; bool want_redraw; };
static void __attribute__((format(printf, 2, 3))) MP_WARN(struct vo *vo, const char *f, ...) { (void)vo; (void)f; }
static void __attribute__((format(printf, 2, 3))) MP_VERBOSE(struct vo *vo, const char *f, ...) { (void)vo; (void)f; }
struct priv {
    AVSampleBufferDisplayLayer *displayLayer, *osdLayer;
    int64_t last_display_recovery_ns, last_osd_recovery_ns, last_not_ready_drop_ns,
            last_video_enqueue_ns, osd_change_id;
    bool monotonic_told, timebase_anchor_valid, picture_due, osd_needs_enqueue, osd_layer_dirty, has_subtitle;
    int not_ready_drop_count;
    CMTimebaseRef timebase;
    CVPixelBufferRef cachedSubtitleBuffer;
    bool composite;
    struct { bool stopped; } host_clock;
};

static int64_t now_ns = 1000000000;
static int64_t mp_time_ns(void) { return now_ns; }
static int64_t cm_time_to_ns(CMTime t) { (void)t; return 0; }
static int64_t current_media_time_ns(struct priv *p) { (void)p; return 0; }
static AVQueuedSampleBufferRenderingStatus sample_buffer_renderer_status(AVSampleBufferDisplayLayer *l)
{ return l->failed ? AVQueuedSampleBufferRenderingStatusFailed : 1; }
static bool sample_buffer_renderer_requires_flush(AVSampleBufferDisplayLayer *l) { return l->flush_wanted; }
static bool sample_buffer_renderer_is_ready(AVSampleBufferDisplayLayer *l) { return !l->not_ready && !l->failed; }
static void sample_buffer_renderer_flush(AVSampleBufferDisplayLayer *l)
{ if (l) { l->n = 0; l->failed = l->flush_wanted = false; l->flushes++; } }
static void sample_buffer_renderer_enqueue(AVSampleBufferDisplayLayer *l, CMSampleBufferRef b)
{ l->queued[l->n++] = (int)(intptr_t)b; }
static bool subref_on(struct vo *vo) { (void)vo; return false; }
// 0397: a media-mode speed change still to come is dropped by a recovery.
static void rate_switch_cancel(struct priv *p) { (void)p; }
static void subref_note_osd(struct vo *vo, CMSampleBufferRef b, bool e, bool f)
{ (void)vo; (void)b; (void)e; (void)f; }
static bool should_use_inline_osd_layer(struct priv *p) { return !p->composite; }
// 0433: the frames handed over again (test_avf_presentation_resume.sh): none.
static int host_ring_hand_over(struct vo *vo) { (void)vo; return 0; }
// A sample is only its content here: the cached subtitle's number, 100 a clear.
static CVPixelBufferRef create_empty_osd_pixel_buffer(struct vo *vo)
{ (void)vo; return (CVPixelBufferRef)(intptr_t)100; }
static CMSampleBufferRef create_image_sample_buffer(struct vo *vo, CVPixelBufferRef b, int64_t t, bool i)
{ (void)vo; (void)t; (void)i; return (CMSampleBufferRef)b; }
#define CVPixelBufferRetain(b) (b)
#define CVPixelBufferRelease(b) ((void)0)

#include "avf_osd_recovery.inc"

static int failures, checks;
static void check(bool ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "FAIL: %s\n", what);
    }
}

// A frame's OSD part of flip_page(). Returns what was enqueued, 0 nothing.
static int frame(struct vo *vo)
{
    struct priv *p = vo->priv;
    bool needed;
    now_ns += 41708333;
    CMSampleBufferRef b = create_osd_sample_buffer(vo, 0, &needed);
    if (!b)
        return 0;
    bool subtitle = p->has_subtitle && p->cachedSubtitleBuffer;
    if (!enqueue_osd_sample(vo, b))
        return -1;
    p->osd_needs_enqueue = false;
    if (subtitle)
        p->osd_layer_dirty = true;
    return (int)(intptr_t)b;
}

// What present_inline_osd_list() leaves (0: the subtitle went).
static void post(struct priv *p, int line)
{
    p->has_subtitle = line != 0;
    p->cachedSubtitleBuffer = (CVPixelBufferRef)(intptr_t)line;
    p->osd_change_id = line;
    p->osd_needs_enqueue = true;
}

int main(void)
{
    @autoreleasepool {
        for (int why = 0; why < 2; why++) {
            struct priv p = {.displayLayer = [AVSampleBufferDisplayLayer new],
                             .osdLayer = [AVSampleBufferDisplayLayer new]};
            struct vo vo = {.priv = &p};
            check(frame(&vo) == 0, "no subtitle yet: nothing for the OSD layer");
            recover_display_layer(&vo, "test", true);
            check(frame(&vo) == 0, "a recovery before the first subtitle: still nothing");
            post(&p, 1);
            check(frame(&vo) == 1 && p.osdLayer->n == 1, "line 1 is queued");
            // Both ways in: the app active again, and a failed video layer.
            now_ns += 1000000000;
            p.displayLayer->failed = why == 1;
            vo.want_redraw = false;
            recover_display_layer(&vo, "test", why == 0);
            check(p.osdLayer->n == 0, "the flush took it");
            // 0396: nothing else would fill the layer again while paused.
            check(vo.want_redraw, "a recovery asks for the picture again");
            check(frame(&vo) == 1 && p.osdLayer->n == 1, "the next frame carries it again");
            check(frame(&vo) == 0, "once");
            post(&p, 0);
            check(frame(&vo) == 100, "the line goes: a clear is queued");
            recover_display_layer(&vo, "test", true);
            check(frame(&vo) == 100, "the clear is sent again");
            post(&p, 2);
            recover_display_layer(&vo, "test", true);
            check(frame(&vo) == 2, "a change not sent yet stays due");
            // The OSD layer alone fails.
            p.osdLayer->failed = true;
            post(&p, 3);
            check(frame(&vo) == 3 && p.osdLayer->queued[0] == 3, "a failed OSD layer is flushed and takes it");
            p.osdLayer->not_ready = true;
            post(&p, 4);
            check(frame(&vo) == -1 && p.osd_needs_enqueue, "one not ready keeps it due");
            p.osdLayer->not_ready = false;
            check(frame(&vo) == 4, "and gets it with the next frame");
            int flushes = p.osdLayer->flushes;
            for (int i = 0; i < 12; i++) {      // half a second of frames
                p.osdLayer->failed = true;
                p.osd_needs_enqueue = true;
                frame(&vo);
            }
            check(p.osdLayer->flushes - flushes <= 2, "a layer that keeps failing is flushed at most twice a second");
            // Drawn into the frames (PiP): no OSD samples.
            p.composite = true;
            p.osd_needs_enqueue = true;
            check(frame(&vo) == 0, "none while subtitles are drawn into the frames");
        }
    }
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("test_avf_osd_recovery: all %d checks passed\n", checks);
    return 0;
}
