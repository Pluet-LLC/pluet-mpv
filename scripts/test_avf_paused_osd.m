// The subtitles of a redraw while the media clock stands (patch 0424):
// vo_avfoundation's own flip_paused_osd(), osd_layer_take_at_once() and
// clear_osd_layer(), compiled verbatim from the final Apple series by
// test_avf_paused_osd.sh, with the OSD layer replaced by a queue. A layer
// whose clock stands at T does not show a second sample stamped T, so a
// paused redraw's subtitles must replace what the layer holds and be shown at
// once, also when the layer is slow to take samples after the flush; when
// nothing changed, the layer must be left alone. And host mode's
// flip_stopped_osd() (0442): a layer whose clock stands keeps every sample it
// was given and at some point takes no more; the subtitles must still arrive.
#import <Foundation/Foundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>

#define MP_TIME_MS_TO_NS(x) ((int64_t)(x) * 1000000)

@interface AVSampleBufferDisplayLayer : NSObject {
@public
    int queued[16], n, flushes, refuse, waits;
    bool not_ready_after_flush, not_ready;
    int room;   // host mode: what it still takes before it is full (0: any)
}
@end
@implementation AVSampleBufferDisplayLayer
@end

struct vo { struct priv *priv; };
struct priv {
    AVSampleBufferDisplayLayer *osdLayer;
    bool osd_needs_enqueue, osd_layer_dirty, has_subtitle, composite;
    CVPixelBufferRef cachedSubtitleBuffer;
    CMTimebaseRef timebase;
};

static int64_t mp_time_ns(void) { return 1000000000; }
static int64_t layer_time_ns(struct priv *p) { (void)p; return 0; }
static bool should_use_inline_osd_layer(struct priv *p) { return !p->composite; }
static void sample_buffer_renderer_flush(AVSampleBufferDisplayLayer *l)
{ if (l) { l->n = 0; l->flushes++; l->not_ready = l->not_ready_after_flush; } }
static bool sample_buffer_renderer_is_ready(AVSampleBufferDisplayLayer *l) { return !l->not_ready; }
static void wait_for_renderer_ready(struct priv *p, AVSampleBufferDisplayLayer *l, int64_t until)
{ (void)p; (void)until; l->waits++; l->not_ready = false; }
// A sample is its content (the subtitle's number, 100 a clear) plus 1000 when
// marked to show at once.
static CMSampleBufferRef create_image_sample_buffer(struct vo *vo, CVPixelBufferRef b, int64_t t,
                                                    bool now)
{ (void)vo; (void)t; return (CMSampleBufferRef)((intptr_t)b + (now ? 1000 : 0)); }
static CVPixelBufferRef create_empty_osd_pixel_buffer(struct vo *vo)
{ (void)vo; return (CVPixelBufferRef)(intptr_t)100; }
static bool enqueue_osd_sample(struct vo *vo, CMSampleBufferRef b)
{
    AVSampleBufferDisplayLayer *l = vo->priv->osdLayer;
    if (l->refuse) {
        l->refuse--;
        return false;
    }
    l->queued[l->n++] = (int)(intptr_t)b;
    if (l->room && l->n >= l->room)
        l->not_ready = true;
    return true;
}
static bool flip_enqueue_osd(struct vo *vo, CMSampleBufferRef b, bool has_subtitle)
{
    (void)has_subtitle;
    return !vo->priv->osdLayer->not_ready && enqueue_osd_sample(vo, b);
}
#define CVPixelBufferRetain(b) (b)
#define CVPixelBufferRelease(b) ((void)0)
#define CFRelease(b) ((void)0)

#include "avf_paused_osd.inc"

static int failures, checks;
static void check(bool ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "FAIL: %s\n", what);
    }
}

// What the OSD renderer leaves for the frame (0: no subtitle).
static void post(struct priv *p, int line)
{
    p->has_subtitle = line != 0;
    p->cachedSubtitleBuffer = (CVPixelBufferRef)(intptr_t)line;
    p->osd_needs_enqueue = true;
}

int main(void)
{
    @autoreleasepool {
        struct priv p = {.osdLayer = [AVSampleBufferDisplayLayer new]};
        struct vo vo = {.priv = &p};
        AVSampleBufferDisplayLayer *l = p.osdLayer;
        bool needed = true;

        check(!flip_paused_osd(&vo, &needed) && !needed && !l->flushes,
              "nothing changed: the layer is left alone");

        post(&p, 1);
        check(flip_paused_osd(&vo, &needed) && needed, "line 1 is taken");
        check(l->flushes == 1 && l->n == 1 && l->queued[0] == 1001,
              "what the layer held is dropped, line 1 goes at once");
        check(!p.osd_needs_enqueue && p.osd_layer_dirty, "and is no longer due");

        // The second redraw of the same paused frame: the case that stood.
        post(&p, 2);
        check(flip_paused_osd(&vo, &needed) && l->flushes == 2 && l->n == 1 &&
              l->queued[0] == 1002, "a second redraw's line goes at once too");

        post(&p, 0);
        check(flip_paused_osd(&vo, &needed) && l->n == 1 && l->queued[0] == 1100,
              "a subtitle gone while paused: a clear at once");

        l->not_ready_after_flush = true;
        post(&p, 3);
        check(flip_paused_osd(&vo, &needed) && l->waits == 1 && l->queued[0] == 1003,
              "a layer slow after the flush is waited for, not skipped");
        l->not_ready_after_flush = false;

        l->refuse = 1;
        post(&p, 4);
        check(!flip_paused_osd(&vo, &needed) && needed && p.osd_needs_enqueue,
              "a refused line stays due");
        check(flip_paused_osd(&vo, &needed) && l->queued[0] == 1004, "and goes with the next redraw");

        p.composite = true;
        post(&p, 5);
        int flushes = l->flushes;
        check(!flip_paused_osd(&vo, &needed) && !needed && l->flushes == flushes,
              "subtitles drawn into the frames: the OSD layer is not touched");
        p.composite = false;

        // A seek's clear, which shares the hand-over at once.
        p.osd_layer_dirty = true;
        p.osd_needs_enqueue = false;
        clear_osd_layer(&vo);
        check(l->n == 1 && l->queued[0] == 1100 && p.osd_needs_enqueue,
              "a seek's clear goes at once and a timed one stays due");
        p.osd_layer_dirty = false;
        flushes = l->flushes;
        clear_osd_layer(&vo);
        check(l->flushes == flushes + 1 && l->n == 0, "a clean layer is only flushed");

        // Host mode, the clock standing: more changes than the layer has room for.
        l->room = 4;
        flushes = l->flushes;
        int shown = 0;
        for (int line = 1; line <= 40; line++) {
            if (flip_stopped_osd(&vo, (CMSampleBufferRef)(intptr_t)line, true) &&
                l->queued[l->n - 1] == line)
                shown++;
            if (line == 3)
                check(l->flushes == flushes, "a layer with room is not emptied");
        }
        check(shown == 40, "every change of a long pause reaches the OSD layer");
        l->not_ready_after_flush = true;
        l->waits = 0;
        check(flip_stopped_osd(&vo, (CMSampleBufferRef)(intptr_t)41, true) && l->waits == 1,
              "also when it is slow after it was emptied");
    }
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("test_avf_paused_osd: all %d checks passed\n", checks);
    return 0;
}
