// vo_avfoundation's buffer format for a software frame (patch 0383), compiled
// verbatim from the final Apple series by test_avf_upload_format.sh.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "avf_upload_format.inc"

static int failures;

static void check(bool ok, const char *what)
{
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

static uint32_t fourcc(const char *s)
{
    return (uint32_t)s[0] << 24 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 8 | (uint32_t)s[3];
}

int main(void)
{
    // Core Video's codes (CVPixelBuffer.h); the VO asserts the same of the
    // SDK's constants when it is built.
    check(AVF_UPLOAD_420V == fourcc("420v") && AVF_UPLOAD_420F == fourcc("420f") &&
          AVF_UPLOAD_X420 == fourcc("x420") && AVF_UPLOAD_XF20 == fourcc("xf20"),
          "the formats are Core Video's biplanar 4:2:0 ones");

    check(avf_upload_format(AVF_UPLOAD_420V, false, false) == AVF_UPLOAD_420V &&
          avf_upload_format(AVF_UPLOAD_X420, false, false) == AVF_UPLOAD_X420,
          "a video range frame keeps its video range buffer");
    check(avf_upload_format(AVF_UPLOAD_420V, true, false) == AVF_UPLOAD_420F,
          "an 8 bit full range frame gets a full range buffer");
    check(avf_upload_format(AVF_UPLOAD_X420, true, false) == AVF_UPLOAD_XF20,
          "a 10 bit full range frame gets a full range buffer");
    check(avf_upload_format(AVF_UPLOAD_X420, false, true) == AVF_UPLOAD_XF20 &&
          avf_upload_format(AVF_UPLOAD_X420, true, true) == AVF_UPLOAD_XF20,
          "Dolby Vision profile 5 is full range whatever its flag says");
    check(avf_upload_format(AVF_UPLOAD_420V, false, true) == AVF_UPLOAD_420V,
          "(profile 5 is 10 bit: an 8 bit frame is not one)");
    check(avf_upload_format(0x42475241u, true, false) == 0x42475241u,
          "a format without a full range twin is left alone");

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("avf upload format: ok\n");
    return 0;
}
