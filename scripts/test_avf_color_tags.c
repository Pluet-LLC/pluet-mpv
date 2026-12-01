// What vo_avfoundation tags an uploaded frame with, compiled verbatim from the
// final Apple series by test_avf_color_tags.sh against the real CoreVideo: the
// SD and P3 primaries (patch 0327), the static HDR10 metadata (0328), and the
// level of a subtitle drawn into a PQ or HLG frame (0329).
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreVideo/CoreVideo.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum pl_color_primaries {
    PL_COLOR_PRIM_UNKNOWN, PL_COLOR_PRIM_BT_601_525, PL_COLOR_PRIM_BT_601_625,
    PL_COLOR_PRIM_BT_709, PL_COLOR_PRIM_EBU_3213, PL_COLOR_PRIM_BT_2020,
    PL_COLOR_PRIM_DCI_P3, PL_COLOR_PRIM_DISPLAY_P3, PL_COLOR_PRIM_BT_470M,
};

#include "avf_color_tags.inc"

static int failures, checks;

static void check(bool ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "FAIL: %s\n", what);
    }
}

// The colour space an uploaded frame gets: primaries with BT.709's transfer.
static CGColorSpaceRef space(enum pl_color_primaries primaries, CFStringRef matrix)
{
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 3,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFStringRef prim = get_cv_color_primaries(primaries);
    if (prim)
        CFDictionarySetValue(d, kCVImageBufferColorPrimariesKey, prim);
    CFDictionarySetValue(d, kCVImageBufferTransferFunctionKey,
                         kCVImageBufferTransferFunction_ITU_R_709_2);
    CFDictionarySetValue(d, kCVImageBufferYCbCrMatrixKey, matrix);
    CGColorSpaceRef s = CVImageBufferCreateColorSpaceFromAttachments(d);
    CFRelease(d);
    return s;
}

static void primaries_cases(void)
{
    static const enum pl_color_primaries all[] = {
        PL_COLOR_PRIM_BT_601_525, PL_COLOR_PRIM_BT_601_625, PL_COLOR_PRIM_EBU_3213,
        PL_COLOR_PRIM_BT_709, PL_COLOR_PRIM_BT_2020, PL_COLOR_PRIM_DCI_P3,
        PL_COLOR_PRIM_DISPLAY_P3,
    };
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        CGColorSpaceRef s = space(all[i], kCVImageBufferYCbCrMatrix_ITU_R_601_4);
        check(s, "every primaries mpv may give an SD or P3 frame makes a colour space");
        if (s)
            CGColorSpaceRelease(s);
    }
    check(!space(PL_COLOR_PRIM_UNKNOWN, kCVImageBufferYCbCrMatrix_ITU_R_601_4),
          "without primaries Core Video makes none (why they are mapped)");
    check(CFEqual(get_cv_color_primaries(PL_COLOR_PRIM_BT_601_525),
                  kCVImageBufferColorPrimaries_SMPTE_C) &&
          CFEqual(get_cv_color_primaries(PL_COLOR_PRIM_BT_601_625),
                  kCVImageBufferColorPrimaries_EBU_3213) &&
          CFEqual(get_cv_color_primaries(PL_COLOR_PRIM_BT_709),
                  kCVImageBufferColorPrimaries_ITU_R_709_2) &&
          !get_cv_color_primaries(PL_COLOR_PRIM_BT_470M),
          "525 lines are SMPTE C, 625 EBU; BT.709 as before; others stay untagged");
    // An NTSC disc's full red is inside BT.709's, and is shown so now.
    CGColorSpaceRef ntsc = space(PL_COLOR_PRIM_BT_601_525, kCVImageBufferYCbCrMatrix_ITU_R_601_4);
    CGColorSpaceRef hd = CGColorSpaceCreateWithName(kCGColorSpaceITUR_709);
    CGColorRef red = CGColorCreate(ntsc, (CGFloat[]){1, 0, 0, 1});
    CGColorRef as = CGColorCreateCopyByMatchingToColorSpace(hd,
        kCGRenderingIntentRelativeColorimetric, red, NULL);
    const CGFloat *c = CGColorGetComponents(as);
    printf("full NTSC red in BT.709: %.3f %.3f %.3f (without primaries: no colour space)\n",
           c[0], c[1], c[2]);
    check(c[0] < 0.99 && c[1] > 0.1, "NTSC red is converted");
}

static double be(const uint8_t *p, int n)
{
    double v = 0;
    while (n--)
        v = v * 256 + *p++;
    return v;
}

static void hdr10_cases(void)
{
    const float bt2020[8] = {0.708f, 0.292f, 0.170f, 0.797f, 0.131f, 0.046f, 0.3127f, 0.3290f};
    struct avf_hdr10 p3 = {
        .red = {0.680f, 0.320f}, .green = {0.265f, 0.690f}, .blue = {0.150f, 0.060f},
        .white = {0.3127f, 0.3290f}, .min_luma = 0.005f, .max_luma = 1000,
        .max_cll = 983, .max_fall = 212,
    };
    memcpy(p3.bt2020, bt2020, sizeof(bt2020));
    uint8_t m[24], l[4];
    // The bytes of the usual P3 1000 cd/m2 grade's SEI messages.
    static const uint8_t want[24] = {
        0x33, 0xc2, 0x86, 0xc4, 0x1d, 0x4c, 0x0b, 0xb8, 0x84, 0xd0, 0x3e, 0x80,
        0x3d, 0x13, 0x40, 0x42, 0x00, 0x98, 0x96, 0x80, 0x00, 0x00, 0x00, 0x32,
    };
    check(avf_hdr10_mastering(&p3, m) && !memcmp(m, want, sizeof(want)),
          "P3 D65, 1000 and 0.005 cd/m2: the SEI message's own bytes");
    check(avf_hdr10_light_level(&p3, l) && be(l, 2) == 983 && be(l + 2, 2) == 212,
          "MaxCLL and MaxFALL");
    // What mpv fills in for a stream without any is not sent.
    struct avf_hdr10 none = {
        .red = {bt2020[0], bt2020[1]}, .green = {bt2020[2], bt2020[3]},
        .blue = {bt2020[4], bt2020[5]}, .white = {bt2020[6], bt2020[7]},
        .min_luma = 1e-6f, .max_luma = 10000,
    };
    memcpy(none.bt2020, bt2020, sizeof(bt2020));
    check(!avf_hdr10_mastering(&none, m) && !avf_hdr10_light_level(&none, l),
          "nothing in the stream: nothing made up");
    none.max_cll = none.max_luma = 1200;
    check(!avf_hdr10_mastering(&none, m) && avf_hdr10_light_level(&none, l) && be(l, 2) == 1200,
          "only MaxCLL in the stream: only MaxCLL");
    none.min_luma = 0.0001f;
    none.max_luma = 4000;
    check(avf_hdr10_mastering(&none, m) && be(m + 16, 4) == 40000000 && be(m + 20, 4) == 1,
          "a mastering display said to be BT.2020 is sent");
    none.min_luma = 0.0001f;
    none.max_luma = none.max_cll = 1000;
    check(avf_hdr10_mastering(&none, m), "... also when its peak is MaxCLL");
    struct avf_hdr10 zero = {0};
    check(!avf_hdr10_mastering(&zero, m) && !avf_hdr10_light_level(&zero, l), "all zero: none");
    p3.red[0] = NAN;
    check(!avf_hdr10_mastering(&p3, m), "a broken chromaticity: none");
}

static void level_cases(void)
{
    double pq[256], hlg[256];
    avf_osd_hdr_table(true, pq);
    avf_osd_hdr_table(false, hlg);
    printf("subtitle white: PQ %.4f (203 cd/m2 is 0.5807), HLG %.4f; before: 1 (10000 cd/m2)\n",
           pq[255], hlg[255]);
    check(fabs(pq[255] - 0.5807) < 0.0005 && fabs(hlg[255] - 0.75) < 0.0005,
          "white goes to the reference white of BT.2408");
    bool up = true;
    for (int i = 1; i < 256; i++)
        up &= pq[i] > pq[i - 1] && hlg[i] >= hlg[i - 1];
    check(up && pq[0] == 0 && hlg[0] == 0, "black is black, and it rises");
    check(avf_osd_channel(NULL, 128, 255) == 128 / 255.0 && avf_osd_channel(NULL, 64, 128) == 64 / 255.0,
          "an SDR picture's subtitle is as it was");
    check(fabs(avf_osd_channel(pq, 255, 255) - pq[255]) < 1e-9 &&
          fabs(avf_osd_channel(pq, 128, 128) - pq[255] * 128 / 255) < 1e-9 &&
          avf_osd_channel(pq, 0, 0) == 0 && avf_osd_channel(pq, 9, 4) <= 4 / 255.0,
          "an edge's white is the same white, times its alpha");
}

int main(void)
{
    primaries_cases();
    hdr10_cases();
    level_cases();
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("test_avf_color_tags: all %d checks passed\n", checks);
    return 0;
}
