/*
 * FFmpeg patch 0323 end to end, on a Mac: a profile 7 stream with a full
 * enhancement layer (test_vt_dovi_fel_fixture.c) decoded through the
 * VideoToolbox Dolby Vision session. Each picture must carry, as its
 * DolbyVisionRPUData attachment, a profile 8.1 RPU (no residual, no NLQ)
 * that keeps the stream's chroma prediction and whose luma curve is the
 * stream's plus the folded residual. Against the picture composed from both
 * layers (the stream's prediction plus the residual, at each of the
 * enhancement layer's samples), the folded curve must be at least twice as
 * close as the stream's prediction alone.
 *
 * Then a seek to the middle and a decode to the end: the pictures after
 * the seek carry the same RPUs as the first pass (decoding again from the
 * keyframe, the layer's own decoder too).
 *
 * Usage: test_vt_dovi_fel p7.mkv el.hevc
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <CoreVideo/CoreVideo.h>

#include "libavcodec/avcodec.h"
#include "libavcodec/dovi_rpu.h"
#include "libavformat/avformat.h"
#include "libavutil/dovi_meta.h"
#include "libavutil/hwcontext.h"
#include "libavutil/mem.h"

#define MAX_FRAMES 256

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; \
    fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); } } while (0)

typedef struct FelPicture {
    AVDOVIMetadata *orig;   /* the stream's profile 7 metadata */
    AVDOVIMetadata *out;    /* what the attachment says */
    uint8_t *rpu;           /* the attachment */
    int rpu_size;
    uint16_t *bl;           /* luma codes */
    int w, h;
} FelPicture;

static double curve_at(const AVDOVIRpuDataHeader *hdr, const AVDOVIReshapingCurve *c, int code)
{
    double s = code / (double)(1 << hdr->bl_bit_depth);
    double one = (double)(INT64_C(1) << hdr->coef_log2_denom);
    int i = 0;
    while (i < c->num_pivots - 2 && code >= c->pivots[i + 1])
        i++;
    return (c->poly_coef[i][0] + (c->poly_coef[i][1] + c->poly_coef[i][2] * s) * s) / one;
}

static double residual_of(const AVDOVIRpuDataHeader *hdr, const AVDOVINLQParams *n, int e)
{
    double scale = 1.0 / (double)(INT64_C(1) << hdr->coef_log2_denom);
    int rr = e - n->nlq_offset;
    double r;
    if (!rr)
        return 0.0;
    r = (abs(rr) - 0.5) * n->linear_deadzone_slope * scale + n->linear_deadzone_threshold * scale;
    r = fmin(r, n->vdr_in_max * scale);
    return rr < 0 ? -r : r;
}

static AVDOVIMetadata *parse_attachment(const uint8_t *rpu, int size)
{
    DOVIContext dec = { 0 };
    AVDOVIMetadata *md = NULL;
    uint8_t *rbsp = av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE);
    int n = 0, zeros = 0;

    for (int i = 0; i < size; i++) {
        if (zeros >= 2 && rpu[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = rpu[i] ? 0 : zeros + 1;
        rbsp[n++] = rpu[i];
    }
    dec.cfg.dv_profile = 8;
    if (ff_dovi_rpu_parse(&dec, rbsp, n, AV_EF_CRCCHECK | AV_EF_EXPLODE) < 0 ||
        ff_dovi_get_metadata(&dec, &md) <= 0)
        md = NULL;
    ff_dovi_ctx_unref(&dec);
    av_free(rbsp);
    return md;
}

static enum AVPixelFormat get_vt(AVCodecContext *ctx, const enum AVPixelFormat *fmts)
{
    for (; *fmts != AV_PIX_FMT_NONE; fmts++)
        if (*fmts == AV_PIX_FMT_VIDEOTOOLBOX)
            return *fmts;
    return AV_PIX_FMT_NONE;
}

/* Decode [path] through VideoToolbox from [seek_to] (seconds, < 0: from the
 * start) into pics[], indexed by presentation order from the start. */
static int decode_bl(const char *path, double seek_to, FelPicture *pics, int *count,
                     int *first)
{
    AVFormatContext *fmt = NULL;
    AVCodecContext *ctx = NULL;
    AVBufferRef *dev = NULL;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    const AVCodec *codec;
    AVRational tb;
    int stream, ret, n = 0;

    *first = -1;
    if ((ret = avformat_open_input(&fmt, path, NULL, NULL)) < 0 ||
        (ret = avformat_find_stream_info(fmt, NULL)) < 0)
        return ret;
    stream = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (stream < 0)
        return stream;
    tb = fmt->streams[stream]->time_base;
    ctx = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(ctx, fmt->streams[stream]->codecpar);
    ctx->pkt_timebase = tb;
    if ((ret = av_hwdevice_ctx_create(&dev, AV_HWDEVICE_TYPE_VIDEOTOOLBOX, NULL, NULL, 0)) < 0)
        return ret;
    ctx->hw_device_ctx = av_buffer_ref(dev);
    ctx->get_format = get_vt;
    if ((ret = avcodec_open2(ctx, codec, NULL)) < 0)
        return ret;
    if (seek_to >= 0)
        av_seek_frame(fmt, stream, (int64_t)(seek_to / av_q2d(tb)), AVSEEK_FLAG_BACKWARD);

    for (int eof = 0; !eof;) {
        ret = av_read_frame(fmt, pkt);
        if (ret < 0) {
            eof = 1;
            avcodec_send_packet(ctx, NULL);
        } else if (pkt->stream_index == stream) {
            avcodec_send_packet(ctx, pkt);
            av_packet_unref(pkt);
        } else {
            av_packet_unref(pkt);
            continue;
        }
        while (avcodec_receive_frame(ctx, frame) >= 0) {
            CVPixelBufferRef pb = (CVPixelBufferRef)frame->data[3];
            const AVFrameSideData *sd = av_frame_get_side_data(frame, AV_FRAME_DATA_DOVI_METADATA);
            CFDataRef att;
            int idx = (int)llrint(frame->pts * av_q2d(tb) * 24);
            FelPicture *p;
            if (frame->format != AV_PIX_FMT_VIDEOTOOLBOX || !pb || idx < 0 || idx >= MAX_FRAMES) {
                CHECK(0, "picture %d did not come from VideoToolbox", idx);
                av_frame_unref(frame);
                continue;
            }
            if (*first < 0)
                *first = idx;
            p = &pics[idx];
            if (sd)
                p->orig = av_memdup(sd->data, sd->size);
            att = CVBufferGetAttachment(pb, CFSTR("DolbyVisionRPUData"), NULL);
            if (att) {
                p->rpu_size = CFDataGetLength(att);
                p->rpu = av_memdup(CFDataGetBytePtr(att), p->rpu_size);
                p->out = parse_attachment(p->rpu, p->rpu_size);
            }
            CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
            p->w = CVPixelBufferGetWidthOfPlane(pb, 0);
            p->h = CVPixelBufferGetHeightOfPlane(pb, 0);
            p->bl = av_malloc(sizeof(*p->bl) * p->w * p->h);
            for (int y = 0; y < p->h; y++) {
                const uint16_t *row = (const uint16_t *)((const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0) +
                                                         y * CVPixelBufferGetBytesPerRowOfPlane(pb, 0));
                for (int x = 0; x < p->w; x++)
                    p->bl[y * p->w + x] = row[x] >> 6;
            }
            CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
            n = FFMAX(n, idx + 1);
            av_frame_unref(frame);
        }
    }
    *count = n;
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&ctx);
    av_buffer_unref(&dev);
    avformat_close_input(&fmt);
    return 0;
}

/* The enhancement layer, decoded in software: luma codes in presentation order. */
static int decode_el(const char *path, uint16_t **el, int *ew, int *eh)
{
    AVFormatContext *fmt = NULL;
    AVCodecContext *ctx;
    const AVCodec *codec;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    int n = 0, stream;

    if (avformat_open_input(&fmt, path, NULL, NULL) < 0 ||
        avformat_find_stream_info(fmt, NULL) < 0)
        return -1;
    stream = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    ctx = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(ctx, fmt->streams[stream]->codecpar);
    if (avcodec_open2(ctx, codec, NULL) < 0)
        return -1;
    for (int eof = 0; !eof;) {
        if (av_read_frame(fmt, pkt) < 0) {
            eof = 1;
            avcodec_send_packet(ctx, NULL);
        } else {
            avcodec_send_packet(ctx, pkt);
            av_packet_unref(pkt);
        }
        while (avcodec_receive_frame(ctx, frame) >= 0 && n < MAX_FRAMES) {
            *ew = frame->width;
            *eh = frame->height;
            el[n] = av_malloc(sizeof(**el) * frame->width * frame->height);
            for (int y = 0; y < frame->height; y++)
                memcpy(el[n] + y * frame->width, frame->data[0] + y * frame->linesize[0],
                       frame->width * 2);
            n++;
            av_frame_unref(frame);
        }
    }
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&ctx);
    avformat_close_input(&fmt);
    return n;
}

int main(int argc, char **argv)
{
    static FelPicture pics[MAX_FRAMES], again[MAX_FRAMES];
    static uint16_t *el[MAX_FRAMES];
    int count, count2, first, first2, nel, ew = 0, eh = 0, folded = 0;
    double sum_fold = 0, sum_map = 0, sum_id = 0;
    int64_t samples = 0;

    if (argc != 3) {
        fprintf(stderr, "usage: %s p7.mkv el.hevc\n", argv[0]);
        return 2;
    }
    av_log_set_level(AV_LOG_VERBOSE);
    if (decode_bl(argv[1], -1, pics, &count, &first) < 0 || count < 24) {
        fprintf(stderr, "SKIP: no VideoToolbox HEVC decoding here\n");
        return 77;
    }
    nel = decode_el(argv[2], el, &ew, &eh);
    CHECK(nel == count, "%d base layer pictures, %d of the enhancement layer", count, nel);

    for (int t = 0; t < FFMIN(count, nel); t++) {
        FelPicture *p = &pics[t];
        const AVDOVIRpuDataHeader *oh, *ah;
        const AVDOVIDataMapping *om, *am;
        double f_sum = 0, m_sum = 0, i_sum = 0;
        int64_t n = 0;

        if (!p->orig || !p->out) {
            CHECK(0, "picture %d: %s", t, !p->orig ? "no Dolby Vision metadata" :
                  !p->rpu ? "no DolbyVisionRPUData attachment" : "its attachment does not read");
            continue;
        }
        oh = av_dovi_get_header(p->orig);
        om = av_dovi_get_mapping(p->orig);
        ah = av_dovi_get_header(p->out);
        am = av_dovi_get_mapping(p->out);
        CHECK(p->rpu[0] == 0x19, "picture %d: the attachment starts with 0x%02x", t, p->rpu[0]);
        CHECK(ah->disable_residual_flag && am->nlq_method_idc == AV_DOVI_NLQ_NONE &&
              !ah->el_spatial_resampling_filter_flag,
              "picture %d: the attachment still has a residual", t);
        for (int c = 1; c < 3; c++)
            CHECK(!memcmp(&om->curves[c], &am->curves[c], sizeof(om->curves[c])),
                  "picture %d: chroma curve %d not kept", t, c);
        CHECK(av_dovi_get_color(p->out)->source_max_pq == av_dovi_get_color(p->orig)->source_max_pq,
              "picture %d: display management changed", t);
        if (memcmp(&om->curves[0], &am->curves[0], sizeof(om->curves[0])))
            folded++;

        for (int y = 0; y < eh; y++)
            for (int x = 0; x < ew; x++) {
                int bx = 2 * x, by = 2 * y;
                int code = (p->bl[by * p->w + bx] + p->bl[(by + 1) * p->w + bx] + 1) >> 1;
                double truth = curve_at(oh, &om->curves[0], code) +
                               residual_of(oh, &om->nlq[0], el[t][y * ew + x]);
                f_sum += fabs(curve_at(ah, &am->curves[0], code) - truth);
                m_sum += fabs(curve_at(oh, &om->curves[0], code) - truth);
                i_sum += fabs(code / 1024.0 - truth);
                n++;
            }
        sum_fold += f_sum;
        sum_map += m_sum;
        sum_id += i_sum;
        samples += n;
    }
    if (samples) {
        double f = 4096 * sum_fold / samples, m = 4096 * sum_map / samples,
               id = 4096 * sum_id / samples;
        printf("mean distance from the composed picture's luma, 12-bit codes: "
               "folded %.2f, prediction alone %.2f, base layer %.2f (%d of %d pictures folded)\n",
               f, m, id, folded, count);
        CHECK(folded == count, "%d of %d pictures folded", folded, count);
        CHECK(f * 2 < m, "the fold (%.2f) is not twice as close as the prediction (%.2f)", f, m);
    }

    /* A seek: the same RPUs from the keyframe on. */
    if (decode_bl(argv[1], count / 2 / 24.0, again, &count2, &first2) < 0) {
        CHECK(0, "the seek did not decode");
    } else {
        int same = 0, compared = 0;
        CHECK(first2 > 0 && first2 <= count / 2, "after the seek the first picture is %d", first2);
        for (int t = FFMAX(first2, 0); t < count2; t++) {
            if (!again[t].rpu || !pics[t].rpu)
                continue;
            compared++;
            same += again[t].rpu_size == pics[t].rpu_size &&
                    !memcmp(again[t].rpu, pics[t].rpu, pics[t].rpu_size);
        }
        CHECK(compared > 0 && same == compared,
              "after the seek %d of %d RPUs as before", same, compared);
        printf("after a seek: %d of %d pictures carry the same RPU as before\n", same, compared);
    }

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("ok\n");
    return 0;
}
