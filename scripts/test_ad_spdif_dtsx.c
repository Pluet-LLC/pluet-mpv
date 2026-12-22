// See test_ad_spdif_dtsx.sh. test <file.dts> <yes|no>...: whether mpv may say
// that the stream has no audio objects, by its first packet, as ad_spdif asks:
// the profile the parser gives, then what the packet itself says.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/intreadwrite.h>

#include "objects.inc"

int main(int argc, char **argv)
{
    int failures = 0;
    for (int i = 1; i + 1 < argc; i += 2) {
        AVFormatContext *s = NULL;
        AVPacket *pkt = av_packet_alloc();
        if (avformat_open_input(&s, argv[i], NULL, NULL) < 0 || av_read_frame(s, pkt) < 0) {
            printf("FAIL: %s is not read\n", argv[i]);
            return 1;
        }
        AVCodecParserContext *parser = av_parser_init(AV_CODEC_ID_DTS);
        parser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
        AVCodecContext *ctx = avcodec_alloc_context3(NULL);
        uint8_t *d = NULL;
        int n = 0;
        av_parser_parse2(parser, ctx, &d, &n, pkt->data, pkt->size, 0, 0, 0);
        int parsed = ctx->profile, decoded = dts_decoded_profile(pkt, parsed);
        bool none = no_audio_objects(AV_CODEC_ID_DTS, decoded, pkt->data, pkt->size);
        // Cut short, it is not known.
        AVPacket *cut = av_packet_clone(pkt);
        cut->size = 64;
        bool cut_none = no_audio_objects(AV_CODEC_ID_DTS, dts_decoded_profile(cut, parsed), cut->data, cut->size);
        bool ok = none == !strcmp(argv[i + 1], "no") && parsed == AV_PROFILE_DTS_HD_MA && !cut_none;
        printf("%s%s: parser %s, packet %s: %s\n", ok ? "" : "FAIL: ", strrchr(argv[i], '/') + 1,
               avcodec_profile_name(AV_CODEC_ID_DTS, parsed), avcodec_profile_name(AV_CODEC_ID_DTS, decoded),
               none ? "no objects" : "may have objects");
        failures += !ok;
        av_packet_free(&cut);
        av_packet_free(&pkt);
        avcodec_free_context(&ctx);
        av_parser_close(parser);
        avformat_close_input(&s);
    }
    puts(failures ? "FAILED" : "ad_spdif DTS:X: all passed");
    return failures != 0;
}
