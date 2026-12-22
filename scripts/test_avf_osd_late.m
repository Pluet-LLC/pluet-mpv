// A subtitle handed to the OSD layer after its time (patch 0441):
// vo_avfoundation's own hand-over (flip_enqueue_osd() and what it calls),
// compiled verbatim from the final Apple series by test_avf_osd_late.sh, with
// a real AVSampleBufferDisplayLayer in a window. What the layer shows is read
// back from it (copyDisplayedPixelBuffer). A large picture subtitle, or a slow
// or busy machine, hands a line over after its time; the first one after a
// start or a skip was never shown then.
#import <AVFoundation/AVFoundation.h>
#import <Cocoa/Cocoa.h>
#include <pthread.h>
#include <stdatomic.h>

#define MP_TIME_MS_TO_NS(x) ((int64_t)(x) * 1000000)
#define MPMAX(a, b) ((a) > (b) ? (a) : (b))
#define MPMIN(a, b) ((a) < (b) ? (a) : (b))
#define MP_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define MP_ERR(vo, ...) ((void)(vo), fprintf(stderr, __VA_ARGS__))
#define MP_WARN MP_ERR
#define MP_VERBOSE(vo, ...) ((void)(vo))

#ifdef OSD_CONFIRM
#include "avf_osd_look.inc"
#else
@class AVFOsdLook;
#endif
struct vo { struct priv *priv; };
struct avf_vsync_stats { int osd_enq, osd_marks; int64_t osd_enq_ns, osd_enq_max_ns, window_start_ns; double osd_at_s[4]; };
struct priv {
    AVSampleBufferDisplayLayer *osdLayer;
    bool osd_needs_enqueue, osd_layer_dirty, osd_after_clear, has_subtitle;
    CVPixelBufferRef cachedSubtitleBuffer;
    int64_t osd_confirm_ns;
    int osd_confirm_left;
    AVFOsdLook *osd_look;
    CMTimebaseRef timebase;
    CFDictionaryRef osd_color;
    int64_t last_osd_recovery_ns, vsync_osd_enqueue_ns, next_present_host_ns;
    struct { double osd_ms; } *rec_cur;
    struct { int enq_count, enq_drops; int64_t enqueue_ns, lead_min_ns, lead_sum_ns; } perf;
    struct avf_vsync_stats vsync_stats;
};

static int64_t mp_time_ns(void) { return (int64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static int64_t cm_time_to_ns(CMTime t) { return CMTimeConvertScale(t, 1000000000, kCMTimeRoundingMethod_Default).value; }
static CMTime cm_time_from_ns(int64_t ns) { return CMTimeMake(ns, 1000000000); }
static void avf_osd_color_apply(CFDictionaryRef c, CVPixelBufferRef b) { (void)c; (void)b; }
static bool display_layer_needs_recovery(AVSampleBufferDisplayLayer *l) { (void)l; return false; }
static void sample_buffer_renderer_flush(AVSampleBufferDisplayLayer *l) { [l.sampleBufferRenderer flush]; }
static bool sample_buffer_renderer_is_ready(AVSampleBufferDisplayLayer *l) { return l.sampleBufferRenderer.readyForMoreMediaData; }
static bool sample_buffer_renderer_requires_flush(AVSampleBufferDisplayLayer *l) { (void)l; return false; }
static void sample_buffer_renderer_enqueue(AVSampleBufferDisplayLayer *l, CMSampleBufferRef b) { [l.sampleBufferRenderer enqueueSampleBuffer:b]; }
static void wait_for_renderer_ready(struct priv *p, AVSampleBufferDisplayLayer *l, int64_t until)
{ (void)p; while (!sample_buffer_renderer_is_ready(l) && mp_time_ns() < until) usleep(200); }
static bool subref_on(struct vo *vo) { (void)vo; return false; }
static void subref_note_osd(struct vo *vo, CMSampleBufferRef b, bool e, bool f) { (void)vo; (void)b; (void)e; (void)f; }

static CVPixelBufferRef picture(uint8_t value)
{
    CVPixelBufferRef b = NULL;
    CVPixelBufferCreate(NULL, 320, 180, kCVPixelFormatType_32BGRA,
                        (CFDictionaryRef)@{(id)kCVPixelBufferIOSurfacePropertiesKey: @{}}, &b);
    CVPixelBufferLockBaseAddress(b, 0);
    memset(CVPixelBufferGetBaseAddress(b), value, CVPixelBufferGetBytesPerRow(b) * 180);
    CVPixelBufferUnlockBaseAddress(b, 0);
    return b;
}
static CVPixelBufferRef create_empty_osd_pixel_buffer(struct vo *vo) { (void)vo; return picture(0); }

#include "avf_osd_late.inc"
#ifndef OSD_CONFIRM
static void osd_confirm(struct vo *vo) { (void)vo; }
static void osd_layer_cleared(struct priv *p) { (void)p; }
#endif

static struct priv p;
static struct vo vo = {.priv = &p};
static CALayer *parent;
static int failures, checks;

// What the layer shows: its value, 0 a clear one, -1 nothing yet.
static int shown(void)
{
    CVPixelBufferRef b = [p.osdLayer.sampleBufferRenderer copyDisplayedPixelBuffer];
    if (!b)
        return -1;
    CVPixelBufferLockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
    int v = ((uint8_t *)CVPixelBufferGetBaseAddress(b))[7];
    CVPixelBufferUnlockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
    CVPixelBufferRelease(b);
    return v;
}

static void wait_s(double s)
{
    NSDate *until = [NSDate dateWithTimeIntervalSinceNow:s];
    while ([until timeIntervalSinceNow] > 0)
        [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
}

// Playback goes on for a while, a frame every 24th of a second.
static void frames(double s)
{
    int64_t until = mp_time_ns() + (int64_t)(s * 1e9);
    for (; mp_time_ns() < until;) {
        wait_s(MPMIN(1 / 24., (until - mp_time_ns()) / 1e9));
        osd_confirm(&vo);
    }
}

// A skip.
static void cleared(void)
{
    clear_osd_layer(&vo);
    osd_layer_cleared(&p);
}

static void new_layer(void)
{
    [p.osdLayer removeFromSuperlayer];
    CVPixelBufferRelease(p.cachedSubtitleBuffer);
    p = (struct priv){.timebase = p.timebase, .osdLayer = [[AVSampleBufferDisplayLayer alloc] init]};
    p.osdLayer.frame = parent.bounds;
    p.osdLayer.controlTimebase = p.timebase;
    [parent addSublayer:p.osdLayer];
    wait_s(0.3);
}

// A frame's OSD sample, due in lead seconds (the VO's create_osd_sample_buffer()).
// Right after a flush the layer may take none for a moment; the VO then hands
// the same subtitle over with its next frame.
static int refused;
static void hand_over(uint8_t value, double lead)
{
    CVPixelBufferRef b = picture(value);
    CMSampleBufferRef buf = create_image_sample_buffer(&vo, b, layer_time_ns(&p) + (int64_t)(lead * 1e9), false);
    CVPixelBufferRelease(p.cachedSubtitleBuffer);
    p.cachedSubtitleBuffer = value ? CVPixelBufferRetain(b) : NULL;
    p.has_subtitle = value != 0;
    CVPixelBufferRelease(b);
    bool taken = flip_enqueue_osd(&vo, buf, value != 0);
    CFRelease(buf);
    if (!taken) {
        refused++;
        wait_s(1 / 24.);
        hand_over(value, lead);
    }
}

static void check(int want, const char *what)
{
    int got = shown();
    checks++;
    failures += got != want;
    printf("%s: %s (%d, wanted %d)\n", got == want ? "ok" : "FAIL", what, got, want);
}

// Other work on the machine: threads that never rest.
static atomic_bool busy;
static void *spin(void *arg)
{
    (void)arg;
    for (volatile unsigned n = 0; atomic_load(&busy); n++) {}
    return NULL;
}

// Starts with a line ahead: a new layer, and the line's sample handed over
// lead ms before its time. How many of n never showed it?
static int starts(int n, double lead)
{
    int lost = 0;
    for (int k = 0; k < n; k++) {
        new_layer();
        hand_over(101 + k, lead / 1000);
        frames(lead / 1000 + 0.35);
        lost += shown() != 101 + k;
    }
    return lost;
}

int main(void)
{
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(60, 60, 320, 180)
                                                  styleMask:NSWindowStyleMaskBorderless
                                                    backing:NSBackingStoreBuffered defer:NO];
        w.level = NSStatusWindowLevel;
        w.contentView.wantsLayer = YES;
        parent = w.contentView.layer;
        [w orderFrontRegardless];
        CMTimebaseCreateWithSourceClock(NULL, CMClockGetHostTimeClock(), &p.timebase);
        CMTimebaseSetTime(p.timebase, CMTimeMake(100, 1));
        CMTimebaseSetRate(p.timebase, 1);

        // A window nobody can see (a locked or sleeping screen) shows nothing.
        new_layer();
        CMSampleBufferRef probe = create_image_sample_buffer(&vo, picture(50), layer_time_ns(&p), true);
        enqueue_osd_sample(&vo, probe);
        wait_s(1);
        if (shown() != 50) {
            printf("test_avf_osd_late: skipped, no screen shows a layer here (%d)\n", shown());
            return 77;
        }

        // The first line after a start, in time by little or much, on a quick
        // machine and on a busy one.
        // Forty of each, all shown.
        for (int load = 0; load < 2; load++) {
            pthread_t t[16];
            atomic_store(&busy, load);
            for (int n = 0; n < 16 && load; n++)
                pthread_create(&t[n], NULL, spin, NULL);
            static const double leads[] = {0.5, 2, 5, 10, 20, 40, 80, 130};
            for (int n = 0; n < 8; n++) {
                int lost = starts(40, leads[n]);
                checks++;
                failures += lost > 0;
                printf("%s: 40 starts%s, the line handed over %.1f ms ahead: %d lost\n",
                       lost ? "FAIL" : "ok", load ? " on a busy machine" : "", leads[n], lost);
            }
            atomic_store(&busy, false);
            for (int n = 0; n < 16 && load; n++)
                pthread_join(t[n], NULL);
        }

        // A flush (the layer's own, or one at a start) takes a line that waits.
        new_layer();
        hand_over(90, 0.3);
        wait_s(0.1);
        [p.osdLayer.sampleBufferRenderer flush];
        frames(0.8);
        check(90, "a line that a flush took");
        frames(0.5);
        checks++;
        failures += p.osd_confirm_ns != 0;
        printf("%s: once it shows, nothing more is asked or handed over\n", p.osd_confirm_ns ? "FAIL" : "ok");

        new_layer();
        hand_over(200, 0.4);
        wait_s(0.2);
        check(0, "the first line isn't early");
        wait_s(0.8);
        check(200, "the first line, in time");

        for (int n = 0; n < 3; n++) {
            double late[] = {-0.005, -0.05, -0.3};
            char what[80];
            new_layer();
            hand_over(200, late[n]);
            frames(0.6);
            snprintf(what, sizeof(what), "the first line, %.0f ms late", -late[n] * 1000);
            check(200, what);

            hand_over(0, 0.05);
            frames(0.3);
            check(0, "and gone at its end");
            hand_over(100, late[n]);
            frames(0.6);
            snprintf(what, sizeof(what), "the next line, %.0f ms late", -late[n] * 1000);
            check(100, what);

            cleared();
            hand_over(150, late[n]);
            frames(0.6);
            snprintf(what, sizeof(what), "the first line after a skip, %.0f ms late", -late[n] * 1000);
            check(150, what);
        }
        // The clear and a late line one right after the other, many times.
        int lost = 0, before = refused;
        for (int n = 0; n < 40; n++) {
            cleared();
            hand_over(101 + n, n % 2 ? -0.05 : 0.005);
            frames(0.35);
            lost += shown() != 101 + n;
        }
        checks++;
        failures += lost > 0;
        printf("%s: 40 skips onto a line just due or late, %d lost, %d refused at first\n",
               lost ? "FAIL" : "ok", lost, refused - before);

        cleared();
        wait_s(0.3);
        check(0, "a skip clears the line at once");
        hand_over(170, 0.3);
        wait_s(0.15);
        check(0, "the line after it isn't early");
        wait_s(0.5);
        check(170, "and in time");
    }
    printf("test_avf_osd_late: %d of %d failed\n", failures, checks);
    return failures != 0;
}
