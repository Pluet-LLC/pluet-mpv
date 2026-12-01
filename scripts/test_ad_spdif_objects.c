// no_audio_objects() (mpv 0336): "no Dolby Atmos, no DTS:X" is said only where
// the first packet proves it.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavutil/intreadwrite.h>

#include "objects.inc"

static int failures;
static void check(bool got, bool want, const char *what)
{
    if (got != want) {
        printf("FAIL: %s: %s\n", what, got ? "no objects" : "not known");
        failures++;
    }
}

int main(int argc, char **argv)
{
    // A TrueHD major sync: header, format_sync, format_info, signature, flags,
    // reserved, data rate, substreams.
    uint8_t au[64] = {0x50, 0x20, 0, 0, 0xf8, 0x72, 0x6f, 0xba, 0, 0x10, 0x80, 0xf,
                      0xb7, 0x52, 0, 0, 0, 0, 0x80, 0x10, 0};
    for (int n = 0; n < 16; n++) {
        char what[64];
        snprintf(what, sizeof(what), "TrueHD, %d substreams", n);
        au[20] = n << 4 | 0x3;
        check(no_audio_objects(AV_CODEC_ID_TRUEHD, AV_PROFILE_UNKNOWN, au, sizeof(au)),
              n >= 1 && n <= 3, what);
    }
    au[20] = 0x30;
    check(no_audio_objects(AV_CODEC_ID_TRUEHD, AV_PROFILE_UNKNOWN, au, 20), false, "TrueHD, cut short");
    au[12] = 0;
    check(no_audio_objects(AV_CODEC_ID_TRUEHD, AV_PROFILE_UNKNOWN, au, sizeof(au)), false,
          "TrueHD, no signature");
    au[12] = 0xb7;
    au[7] = 0xbb;
    check(no_audio_objects(AV_CODEC_ID_TRUEHD, AV_PROFILE_UNKNOWN, au, sizeof(au)), false,
          "MLP, not TrueHD");
    const struct { int profile; bool none; const char *name; } dts[] = {
        {AV_PROFILE_DTS_HD_MA, true, "DTS-HD MA"},
        {AV_PROFILE_DTS_HD_HRA, true, "DTS-HD HRA"},
        {AV_PROFILE_DTS_HD_MA_X, false, "DTS:X"},
        {AV_PROFILE_DTS_HD_MA_X_IMAX, false, "DTS:X IMAX"},
        {AV_PROFILE_DTS, false, "DTS core (or an extension not decoded yet)"},
        {AV_PROFILE_DTS_ES, false, "DTS-ES"},
        {AV_PROFILE_UNKNOWN, false, "DTS, unknown"},
    };
    for (int i = 0; i < 7; i++)
        check(no_audio_objects(AV_CODEC_ID_DTS, dts[i].profile, au, sizeof(au)), dts[i].none, dts[i].name);
    check(no_audio_objects(AV_CODEC_ID_EAC3, AV_PROFILE_DTS_HD_MA, au, sizeof(au)), false, "E-AC-3");
    // Real streams: every access unit with a major sync of each file given.
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        static uint8_t data[1 << 22];
        int size = f ? (int)fread(data, 1, sizeof(data), f) : 0, syncs = 0;
        for (int at = 4; at + 60 < size; at++) {
            if (AV_RB32(data + at) == 0xf8726fba && AV_RB16(data + at + 8) == 0xb752) {
                syncs++;
                check(no_audio_objects(AV_CODEC_ID_TRUEHD, AV_PROFILE_UNKNOWN, data + at - 4, size - at),
                      true, argv[i]);
            }
        }
        printf("%s: %d major syncs\n", argv[i], syncs);
        failures += !syncs;
        if (f)
            fclose(f);
    }
    printf("%s\n", failures ? "FAILED" : "ad_spdif objects: all passed");
    return failures ? 1 : 0;
}
