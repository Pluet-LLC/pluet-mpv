// Subtitles drawn into the frames for Picture in Picture (patch 0329):
// vo_avfoundation's composite_frame() and composite_yuv_frame(), compiled
// verbatim from the final Apple series by test_avf_pip_composite.sh, on real
// pixel buffers with a subtitle laid out on the frame's own grid (frame-space
// OSD, as in PiP). What is checked is the pixels.
#import <Foundation/Foundation.h>
#include <CoreVideo/CoreVideo.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>

#define MPMAX(a, b) ((a) > (b) ? (a) : (b))
#define MPMIN(a, b) ((a) < (b) ? (a) : (b))
#define MPCLAMP(v, lo, hi) MPMIN(MPMAX(v, lo), hi)
#define MP_ARRAY_SIZE(a) ((int)(sizeof(a) / sizeof((a)[0])))
static void __attribute__((format(printf, 2, 3))) MP_ERR(void *vo, const char *f, ...) { (void)vo; (void)f; }

struct mp_rect { int x0, y0, x1, y1; };
struct mp_osd_res { int w, h, mt, mb, ml, mr; double display_par; };
struct avf_render_geometry { int w, h; struct mp_rect src, dst; struct mp_osd_res osd_res; };
struct priv {
    CVPixelBufferRef cachedSubtitleBuffer;
    CGImageRef cachedSubtitleImage;
    CVPixelBufferPoolRef outputPool;
    int subtitle_x0, subtitle_y0, subtitle_x1, subtitle_y1, osd_hdr_kind;
    double osd_hdr_table[256];
    bool has_subtitle;
    atomic_bool app_inactive;
};
struct vo { struct priv *priv; };

static bool create_output_pool(struct vo *vo, int w, int h, OSType format)
{
    if (!vo->priv->outputPool)
        CVPixelBufferPoolCreate(NULL, NULL, (CFDictionaryRef)@{
            (id)kCVPixelBufferWidthKey: @(w), (id)kCVPixelBufferHeightKey: @(h),
            (id)kCVPixelBufferPixelFormatTypeKey: @(format),
            (id)kCVPixelBufferIOSurfacePropertiesKey: @{}}, &vo->priv->outputPool);
    return vo->priv->outputPool;
}
static struct avf_render_geometry avf_frame_space_geometry(int, int, int, int);
static struct avf_render_geometry get_render_geometry(struct vo *vo, int w, int h)
{ (void)vo; return avf_frame_space_geometry(w, h, 1, 1); }
static int ci_calls;
static CVPixelBufferRef render_video_geometry_frame(struct vo *vo, CVPixelBufferRef b, bool s)
{ (void)vo; (void)b; (void)s; ci_calls++; return NULL; }

#include "avf_pip_composite.inc"

static int failures, checks;
static void check(bool ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "FAIL: %s\n", what);
    }
}

static CVPixelBufferRef buffer(OSType format, int w, int h)
{
    CVPixelBufferRef b = NULL;
    CVPixelBufferCreate(NULL, w, h, format, (CFDictionaryRef)@{
        (id)kCVPixelBufferIOSurfacePropertiesKey: @{}}, &b);
    return b;
}

static void fill(CVPixelBufferRef b, int y, int c)
{
    CVPixelBufferLockBaseAddress(b, 0);
    bool ten = CVPixelBufferGetPixelFormatType(b) == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange;
    for (int p = 0; p < 2; p++) {
        uint8_t *at = CVPixelBufferGetBaseAddressOfPlane(b, p);
        size_t n = CVPixelBufferGetBytesPerRowOfPlane(b, p) * CVPixelBufferGetHeightOfPlane(b, p);
        for (size_t i = 0; i < n / (ten ? 2 : 1); i++) {
            if (ten)
                ((uint16_t *)at)[i] = (uint16_t)((p ? c : y) << 6);
            else
                at[i] = (uint8_t)(p ? c : y);
        }
    }
    CVPixelBufferUnlockBaseAddress(b, 0);
}

static int luma(CVPixelBufferRef b, int x, int y)
{
    CVPixelBufferLockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
    const uint8_t *row = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(b, 0) +
                         y * CVPixelBufferGetBytesPerRowOfPlane(b, 0);
    bool ten = CVPixelBufferGetPixelFormatType(b) == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange;
    int v = ten ? ((const uint16_t *)row)[x] >> 6 : row[x];
    CVPixelBufferUnlockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
    return v;
}

int main(void)
{
    @autoreleasepool {
        static const struct {
            const char *name;
            OSType format;
            CFStringRef const *transfer;
            int w, h, black, white;
        } cases[] = {
            {"SDR 8 bit", kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
             &kCVImageBufferTransferFunction_ITU_R_709_2, 1920, 1080, 16, 235},
            {"SDR 10 bit", kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange,
             &kCVImageBufferTransferFunction_ITU_R_709_2, 1920, 1080, 64, 940},
            {"PQ", kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange,
             &kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ, 3840, 2160, 64, 573},
            {"HLG", kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange,
             &kCVImageBufferTransferFunction_ITU_R_2100_HLG, 3840, 2160, 64, 721},
        };
        for (int i = 0; i < MP_ARRAY_SIZE(cases); i++) {
            int w = cases[i].w, h = cases[i].h;
            CVPixelBufferRef video = buffer(cases[i].format, w, h);
            fill(video, cases[i].black, cases[i].black * 8);
            CVBufferSetAttachment(video, kCVImageBufferTransferFunctionKey, *cases[i].transfer,
                                  kCVAttachmentMode_ShouldPropagate);
            // A white line across the lower part of the frame's own grid.
            CVPixelBufferRef sub = buffer(kCVPixelFormatType_32BGRA, w, h);
            CVPixelBufferLockBaseAddress(sub, 0);
            uint8_t *base = CVPixelBufferGetBaseAddress(sub);
            size_t stride = CVPixelBufferGetBytesPerRow(sub);
            memset(base, 0, stride * h);
            for (int y = h * 8 / 10; y < h * 9 / 10; y++)
                memset(base + y * stride + w / 4 * 4, 255, w / 2 * 4);
            CVPixelBufferUnlockBaseAddress(sub, 0);
            struct priv p = {.cachedSubtitleBuffer = sub, .has_subtitle = true,
                .subtitle_x0 = w / 4, .subtitle_x1 = w * 3 / 4,
                .subtitle_y0 = h * 8 / 10, .subtitle_y1 = h * 9 / 10};
            struct vo vo = {&p};
            char what[200];
            int x = w / 2, y = h * 85 / 100;
            CFAbsoluteTime t = CFAbsoluteTimeGetCurrent();
            CVPixelBufferRef out = composite_frame(&vo, video, false);
            double ms = (CFAbsoluteTimeGetCurrent() - t) * 1000;
            int got = out ? luma(out, x, y) : -1;
            printf("%-10s %dx%d: subtitle white %d (want %d), %.1f ms here\n", cases[i].name, w, h,
                   got, cases[i].white, ms);
            snprintf(what, sizeof(what), "%s: the subtitle is in the frame at its level", cases[i].name);
            check(out && out != video && abs(got - cases[i].white) <= 1, what);
            snprintf(what, sizeof(what), "%s: the picture beside it is as it was", cases[i].name);
            check(out && luma(out, 5, 5) == cases[i].black && luma(out, x, h / 2) == cases[i].black, what);
            snprintf(what, sizeof(what), "%s: the decoder's own buffer is not drawn into", cases[i].name);
            check(luma(video, x, y) == cases[i].black, what);
            snprintf(what, sizeof(what), "%s: the frame keeps its size and colour", cases[i].name);
            check(out && (int)CVPixelBufferGetWidth(out) == w && (int)CVPixelBufferGetHeight(out) == h &&
                  CFEqual(CVBufferGetAttachment(out, kCVImageBufferTransferFunctionKey, NULL),
                          *cases[i].transfer), what);
            if (out)
                CVPixelBufferRelease(out);
            // This VO's own upload is drawn into as before.
            out = composite_frame(&vo, video, true);
            snprintf(what, sizeof(what), "%s: this VO's own upload is drawn into", cases[i].name);
            check(out == video && abs(luma(video, x, y) - cases[i].white) <= 1, what);
            if (out)
                CVPixelBufferRelease(out);
            p.has_subtitle = false;
            check(!composite_frame(&vo, video, false), "no subtitle: the frame itself goes out");
            // Nothing the CPU can draw into, in the background: no GPU work.
            CVPixelBufferRef rgb = buffer(kCVPixelFormatType_32BGRA, 64, 64);
            p.has_subtitle = true;
            p.cachedSubtitleImage = (CGImageRef)(intptr_t)1;
            atomic_store(&p.app_inactive, true);
            ci_calls = 0;
            check(!composite_frame(&vo, rgb, false) && !ci_calls, "no GPU work in the background");
            atomic_store(&p.app_inactive, false);
            composite_frame(&vo, rgb, false);
            check(ci_calls == 1, "Core Image in the foreground, as before");
            CVPixelBufferRelease(rgb);
            CVPixelBufferRelease(sub);
            CVPixelBufferRelease(video);
            CVPixelBufferPoolRelease(p.outputPool);
        }
    }
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("test_avf_pip_composite: all %d checks passed\n", checks);
    return 0;
}
