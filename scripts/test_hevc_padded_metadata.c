// Zero padding after HDR10+ messages and Dolby Vision RPUs (FFmpeg patches
// 0306 and 0307), through the patched parsers themselves.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libavcodec/avcodec.h"
#include "libavcodec/dovi_rpu.h"
#include "libavutil/hdr_dynamic_metadata.h"
#include "libavutil/mem.h"

static int failures;

static void check(bool ok, const char *what, const char *name, int pad)
{
    if (!ok) {
        printf("FAIL: %s: %s, %d bytes of padding\n", what, name, pad);
        failures++;
    }
}

static void hdr10plus(void)
{
    AVDynamicHDRPlus in = {
        .application_version = 1,
        .num_windows = 1,
        .targeted_system_display_maximum_luminance = {400, 1},
    };
    for (int i = 0; i < 3; i++)
        in.params[0].maxscl[i] = (AVRational){50000 + i * 1000, 100000};
    in.params[0].average_maxrgb = (AVRational){40000, 100000};
    in.params[0].fraction_bright_pixels = (AVRational){250, 1000};
    uint8_t *msg = NULL;
    size_t len = 0;
    if (av_dynamic_hdr_plus_to_t35(&in, &msg, &len) < 0)
        exit(2);
    static const int sizes[] = {0, 906, 907, 908, 1018, 4000};
    for (int i = 0; i < 6; i++) {
        int size = sizes[i] ? sizes[i] : (int)len;
        uint8_t *buf = av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE);
        memcpy(buf, msg, len);
        AVDynamicHDRPlus out = {0};
        check(av_dynamic_hdr_plus_from_t35(&out, buf, size) >= 0 && out.num_windows == 1 &&
              !av_cmp_q(out.params[0].maxscl[2], in.params[0].maxscl[2]),
              "HDR10+ message refused", "synthetic", size - (int)len);
        if (size > AV_HDR_PLUS_MAX_PAYLOAD_SIZE) {
            // Not padding: refused, and only as this one message's data (the
            // HEVC decoder drops the picture for any other error).
            buf[size - 1] = 1;
            check(av_dynamic_hdr_plus_from_t35(&out, buf, size) == AVERROR_INVALIDDATA,
                  "HDR10+ message that is too long", "synthetic", size - (int)len);
        }
        av_free(buf);
    }
    av_free(msg);
}

static void rpu(const char *path)
{
    const char *name = strrchr(path, '/') + 1;
    FILE *f = fopen(path, "rb");
    if (!f)
        exit(2);
    uint8_t data[8192];
    int size = fread(data, 1, sizeof(data), f), at = 0;
    fclose(f);
    if (size > 4 && !memcmp(data, "\0\0\0\1", 4))
        at = 4;
    if (data[at] == 0x7c)
        at += 2;
    // Without the emulation prevention bytes, as the decoder sees it.
    uint8_t raw[8192];
    int n = 0, zeros = 0;
    for (int i = at; i < size; i++) {
        if (zeros >= 2 && data[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = data[i] ? 0 : zeros + 1;
        raw[n++] = data[i];
    }
    while (n && !raw[n - 1])
        n--;
    static const int pads[] = {0, 1, 2, 7, 8, 200, 1000};
    for (int i = 0; i < 7; i++) {
        uint8_t *buf = av_mallocz(n + pads[i] + AV_INPUT_BUFFER_PADDING_SIZE);
        memcpy(buf, raw, n);
        DOVIContext ctx = {0};
        for (int flags = 0; flags < 2; flags++)
            check(ff_dovi_rpu_parse(&ctx, buf, n + pads[i],
                                    flags ? AV_EF_CRCCHECK | AV_EF_EXPLODE : 0) >= 0 && ctx.mapping,
                  flags ? "RPU refused (CRC checked)" : "RPU refused", name, pads[i]);
        ff_dovi_ctx_unref(&ctx);
        av_free(buf);
    }
    // Only zeros: nothing is made of it.
    uint8_t none[64 + AV_INPUT_BUFFER_PADDING_SIZE] = {25};
    DOVIContext ctx = {0};
    ff_dovi_rpu_parse(&ctx, none, 64, 0);
    check(!ctx.mapping, "an empty RPU taken", name, 63);
    ff_dovi_ctx_unref(&ctx);
}

int main(int argc, char **argv)
{
    av_log_set_level(AV_LOG_FATAL);
    hdr10plus();
    for (int i = 1; i < argc; i++)
        rpu(argv[i]);
    printf("%s: %d RPUs with padding, HDR10+ messages with padding\n",
           failures ? "FAIL" : "ok", argc - 1);
    return failures ? 1 : 0;
}
