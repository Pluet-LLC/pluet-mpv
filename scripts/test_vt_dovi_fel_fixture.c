/*
 * A Dolby Vision profile 7 stream with a full enhancement layer, made for
 * test_vt_dovi_fel.sh (FFmpeg patch 0323): the base layer's and the
 * enhancement layer's pictures (raw yuv420p10le, for an HEVC encoder) and
 * each picture's profile 7 RPU, written with FFmpeg's own RPU writer.
 *
 * The picture is synthetic: a gradient that moves, over which the layer's
 * residual lifts the middle tones (what a curve can carry) and adds a fine
 * pattern (what it cannot). The RPU's luma prediction is two polynomial
 * pieces; chroma is predicted as itself and has no residual.
 *
 * Usage: fixture <bl.yuv> <el.yuv> <rpus.bin> <bl width> <bl height> <frames>
 * rpus.bin holds, for each picture, a 4-byte big-endian length and the RPU
 * as a whole UNSPEC62 NAL unit (0x7C 0x01, then the RPU, emulation
 * prevention bytes in).
 *
 *        fixture mux <p7.hevc> <p7.mkv> <width> <height> <fps>
 * puts the joined Annex B stream (test_vt_dovi_fel_mux.py) in Matroska with
 * FFmpeg's own muxer, with the stream's Dolby Vision configuration (profile
 * 7, level 6, both layers and the RPU present, base layer compatible with
 * HDR10). Each access unit's presentation time comes from its picture order
 * count, as the HEVC parser reads it (a keyframe every GOP, closed GOPs).
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libavcodec/avcodec.h"
#include "libavcodec/dovi_rpu.h"
#include "libavformat/avformat.h"
#include "libavutil/dovi_meta.h"
#include "libavutil/mem.h"

#define NLQ_OFFSET 512
#define DENOM      23
/* The residual's step for one enhancement layer code, and its bound. */
#define NLQ_SLOPE  (1.0 / 2048)
#define NLQ_MAX    0.25

static double tone(int x, int y, int t, int w, int h)
{
    double gx = (double)x / w, gy = (double)y / h;
    double v = 0.08 + 0.80 * (0.7 * gx + 0.3 * gy);
    v += 0.06 * sin(6.2831853 * (gx * 2 + gy + t / 24.0));
    return fmin(fmax(v, 0.0), 0.999);
}

/* The residual where the base layer's luma is s, at the layer's (x, y). */
static double residual(double s, int x, int y, int t)
{
    double lift = 0.04 * sin(3.14159265 * s);
    double fine = 0.006 * sin(x / 3.0 + t) * cos(y / 2.0);
    return lift + fine;
}

static int el_code(double r)
{
    double a = fabs(r);
    int q;
    if (a < 0.5 * NLQ_SLOPE)
        return NLQ_OFFSET;
    q = (int)lrint(a / NLQ_SLOPE + 0.5);
    q = q > 511 ? 511 : q;
    return r < 0 ? NLQ_OFFSET - q : NLQ_OFFSET + q;
}

static void put_plane(FILE *f, const uint16_t *p, size_t n)
{
    fwrite(p, 2, n, f);
}

static void fill_metadata(AVDOVIMetadata *md, int t)
{
    AVDOVIRpuDataHeader *hdr = av_dovi_get_header(md);
    AVDOVIDataMapping *map = av_dovi_get_mapping(md);
    AVDOVIColorMetadata *color = av_dovi_get_color(md);
    const int64_t one = INT64_C(1) << DENOM;
    static const int ycc[9] = { 9575, 0, 14742, 9575, -1754, -4383, 9575, 17372, 0 };
    static const int lms[9] = { 7222, 8771, 390, 2654, 12430, 1300, 0, 422, 15962 };
    AVDOVIDmData *l1;

    hdr->rpu_type = 2;
    hdr->rpu_format = 18;
    hdr->vdr_rpu_profile = 1;
    hdr->vdr_rpu_level = 0;
    hdr->chroma_resampling_explicit_filter_flag = 0;
    hdr->coef_data_type = 0;
    hdr->coef_log2_denom = DENOM;
    hdr->vdr_rpu_normalized_idc = 1;
    hdr->bl_video_full_range_flag = 0;
    hdr->bl_bit_depth = 10;
    hdr->el_bit_depth = 10;
    hdr->vdr_bit_depth = 12;
    hdr->spatial_resampling_filter_flag = 0;
    hdr->el_spatial_resampling_filter_flag = 1;
    hdr->disable_residual_flag = 0;

    map->vdr_rpu_id = 0;
    map->mapping_color_space = 0;
    map->mapping_chroma_format_idc = 0;
    /* Luma: two pieces, meeting at the middle (0.495 there). */
    map->curves[0].num_pivots = 3;
    map->curves[0].pivots[0] = 0;
    map->curves[0].pivots[1] = 512;
    map->curves[0].pivots[2] = 1023;
    map->curves[0].mapping_idc[0] = AV_DOVI_MAPPING_POLYNOMIAL;
    map->curves[0].poly_order[0] = 1;
    map->curves[0].poly_coef[0][0] = llrint(0.02 * one);
    map->curves[0].poly_coef[0][1] = llrint(0.95 * one);
    map->curves[0].mapping_idc[1] = AV_DOVI_MAPPING_POLYNOMIAL;
    map->curves[0].poly_order[1] = 1;
    map->curves[0].poly_coef[1][0] = llrint(-0.03 * one);
    map->curves[0].poly_coef[1][1] = llrint(1.05 * one);
    for (int c = 1; c < 3; c++) {
        map->curves[c].num_pivots = 2;
        map->curves[c].pivots[0] = 0;
        map->curves[c].pivots[1] = 1023;
        map->curves[c].mapping_idc[0] = AV_DOVI_MAPPING_POLYNOMIAL;
        map->curves[c].poly_order[0] = 1;
        map->curves[c].poly_coef[0][1] = one;
    }
    map->nlq_method_idc = AV_DOVI_NLQ_LINEAR_DZ;
    map->num_x_partitions = 1;
    map->num_y_partitions = 1;
    map->nlq_pivots[0] = 0;
    map->nlq_pivots[1] = 1023;
    for (int c = 0; c < 3; c++) {
        map->nlq[c].nlq_offset = NLQ_OFFSET;
        map->nlq[c].vdr_in_max = llrint(NLQ_MAX * one);
        map->nlq[c].linear_deadzone_slope = llrint(NLQ_SLOPE * one);
        map->nlq[c].linear_deadzone_threshold = 0;
    }

    color->dm_metadata_id = 0;
    color->scene_refresh_flag = t == 0;
    for (int i = 0; i < 9; i++) {
        color->ycc_to_rgb_matrix[i] = av_make_q(ycc[i], 1 << 13);
        color->rgb_to_lms_matrix[i] = av_make_q(lms[i], 1 << 14);
    }
    color->ycc_to_rgb_offset[0] = av_make_q(1 << 24, 1 << 28);
    color->ycc_to_rgb_offset[1] = av_make_q(1 << 27, 1 << 28);
    color->ycc_to_rgb_offset[2] = av_make_q(1 << 27, 1 << 28);
    color->signal_eotf = 65535;
    color->signal_bit_depth = 12;
    color->signal_color_space = 0;
    color->signal_chroma_format = 0;
    color->signal_full_range_flag = 1;
    color->source_min_pq = 62;
    color->source_max_pq = 3696;
    color->source_diagonal = 42;

    md->num_ext_blocks = 1;
    l1 = av_dovi_get_ext(md, 0);
    memset(l1, 0, sizeof(*l1));
    l1->level = 1;
    l1->l1.min_pq = 0;
    l1->l1.max_pq = 2800;
    l1->l1.avg_pq = 1200 + 20 * (t % 12);
}

/* The base layer's VPS, SPS and PPS (layer 0) of an access unit, Annex B. */
static int base_parameter_sets(const uint8_t *au, int size, uint8_t **out, int *out_size)
{
    int n = 0;
    *out = av_malloc(size);
    if (!*out)
        return AVERROR(ENOMEM);
    for (int i = 0; i + 3 < size;) {
        int s, e;
        if (au[i] || au[i + 1] || au[i + 2] != 1) {
            i++;
            continue;
        }
        s = i + 3;
        for (e = s; e + 3 <= size && (au[e] || au[e + 1] || au[e + 2] != 1); e++)
            ;
        if (e + 3 > size)
            e = size;
        while (e > s && !au[e - 1])
            e--;
        if (e - s > 2 && !(au[s + 1] >> 3) && !(au[s] & 1)) {
            int type = (au[s] >> 1) & 0x3f;
            if (type >= 32 && type <= 34) {
                memcpy(*out + n, "\0\0\0\1", 4);
                memcpy(*out + n + 4, au + s, e - s);
                n += 4 + e - s;
            }
        }
        i = e;
    }
    *out_size = n;
    return n ? 0 : AVERROR_INVALIDDATA;
}

typedef struct AU {
    uint8_t *data;
    int size, key, poc;
} AU;

static int mux(const char *in, const char *out, int w, int h, int fps)
{
    FILE *f = fopen(in, "rb");
    uint8_t *buf;
    long size;
    AVCodecParserContext *parser = av_parser_init(AV_CODEC_ID_HEVC);
    AVCodecContext *pctx = avcodec_alloc_context3(NULL);
    AVFormatContext *oc = NULL;
    AVStream *st;
    AVDOVIDecoderConfigurationRecord *dovi;
    AVPacket *pkt = av_packet_alloc();
    AU *aus = NULL;
    int nb = 0, base = 0, ret;
    size_t dovi_size;

    if (!f || !parser || !pctx || !pkt)
        return 1;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!buf || fread(buf, 1, size, f) != (size_t)size)
        return 1;
    fclose(f);

    for (long pos = 0;;) {
        uint8_t *data;
        int data_size, flush = pos >= size;
        int used = av_parser_parse2(parser, pctx, &data, &data_size,
                                    flush ? NULL : buf + pos, flush ? 0 : size - pos,
                                    AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
        pos += used;
        if (data_size) {
            aus = av_realloc_array(aus, nb + 1, sizeof(*aus));
            aus[nb].data = av_memdup(data, data_size);
            aus[nb].size = data_size;
            aus[nb].key = parser->key_frame == 1;
            aus[nb].poc = parser->output_picture_number;
            nb++;
        } else if (flush) {
            break;
        }
    }
    if (!nb || !aus[0].key) {
        fprintf(stderr, "mux: %d access units, the first %s a keyframe\n", nb,
                nb && aus[0].key ? "is" : "is not");
        return 1;
    }

    if ((ret = avformat_alloc_output_context2(&oc, NULL, "matroska", out)) < 0)
        return 1;
    st = avformat_new_stream(oc, NULL);
    st->time_base = (AVRational){ 1, fps };
    st->avg_frame_rate = (AVRational){ fps, 1 };
    st->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    st->codecpar->codec_id = AV_CODEC_ID_HEVC;
    st->codecpar->width = w;
    st->codecpar->height = h;
    st->codecpar->format = AV_PIX_FMT_YUV420P10;
    st->codecpar->color_primaries = AVCOL_PRI_BT2020;
    st->codecpar->color_trc = AVCOL_TRC_SMPTE2084;
    st->codecpar->color_space = AVCOL_SPC_BT2020_NCL;
    st->codecpar->color_range = AVCOL_RANGE_MPEG;
    if (base_parameter_sets(aus[0].data, aus[0].size, &st->codecpar->extradata,
                            &st->codecpar->extradata_size) < 0)
        return 1;
    dovi = av_dovi_alloc(&dovi_size);
    dovi->dv_version_major = 1;
    dovi->dv_profile = 7;
    dovi->dv_level = 6;
    dovi->rpu_present_flag = 1;
    dovi->el_present_flag = 1;
    dovi->bl_present_flag = 1;
    dovi->dv_bl_signal_compatibility_id = 6;
    if (!av_packet_side_data_add(&st->codecpar->coded_side_data, &st->codecpar->nb_coded_side_data,
                                 AV_PKT_DATA_DOVI_CONF, dovi, dovi_size, 0))
        return 1;
    oc->avoid_negative_ts = AVFMT_AVOID_NEG_TS_DISABLED;
    if (avio_open(&oc->pb, out, AVIO_FLAG_WRITE) < 0 || avformat_write_header(oc, NULL) < 0)
        return 1;
    for (int i = 0; i < nb; i++) {
        if (aus[i].key)
            base = i;
        pkt->data = aus[i].data;
        pkt->size = aus[i].size;
        pkt->stream_index = 0;
        /* Up to 3 pictures of reordering (--bframes 3): the first picture
         * shown at 0, as mkvmerge writes it; Matroska keeps no dts. */
        pkt->pts = base + aus[i].poc;
        pkt->dts = i - 3;
        pkt->duration = 1;
        pkt->flags = aus[i].key ? AV_PKT_FLAG_KEY : 0;
        av_packet_rescale_ts(pkt, (AVRational){ 1, fps }, st->time_base);
        if ((ret = av_write_frame(oc, pkt)) < 0) {
            fprintf(stderr, "mux: access unit %d: %d\n", i, ret);
            return 1;
        }
        av_free(aus[i].data);
    }
    av_write_trailer(oc);
    avio_closep(&oc->pb);
    avformat_free_context(oc);
    av_free(aus);
    av_free(buf);
    av_parser_close(parser);
    avcodec_free_context(&pctx);
    av_packet_free(&pkt);
    return 0;
}

int main(int argc, char **argv)
{
    FILE *fbl, *fel, *frpu;
    int w, h, frames, ew, eh;
    uint16_t *y, *u, *v, *ey, *eu, *ev;
    DOVIContext enc = { 0 };
    size_t md_size;

    if (argc == 7 && !strcmp(argv[1], "mux"))
        return mux(argv[2], argv[3], atoi(argv[4]), atoi(argv[5]), atoi(argv[6]));
    if (argc != 7) {
        fprintf(stderr, "usage: %s bl.yuv el.yuv rpus.bin width height frames\n", argv[0]);
        return 2;
    }
    w = atoi(argv[4]);
    h = atoi(argv[5]);
    frames = atoi(argv[6]);
    ew = w / 2;
    eh = h / 2;
    fbl = fopen(argv[1], "wb");
    fel = fopen(argv[2], "wb");
    frpu = fopen(argv[3], "wb");
    if (!fbl || !fel || !frpu || w < 64 || h < 64 || (w | h) & 3 || frames < 1)
        return 1;

    y  = malloc(sizeof(*y) * w * h);
    u  = malloc(sizeof(*u) * w * h / 4);
    v  = malloc(sizeof(*v) * w * h / 4);
    ey = malloc(sizeof(*ey) * ew * eh);
    eu = malloc(sizeof(*eu) * ew * eh / 4);
    ev = malloc(sizeof(*ev) * ew * eh / 4);

    enc.enable = 1;
    enc.cfg.dv_version_major = 1;
    enc.cfg.dv_profile = 7;
    enc.cfg.dv_level = 6;
    enc.cfg.rpu_present_flag = 1;
    enc.cfg.el_present_flag = 1;
    enc.cfg.bl_present_flag = 1;
    enc.cfg.dv_bl_signal_compatibility_id = 6;

    for (int t = 0; t < frames; t++) {
        AVDOVIMetadata *md = av_dovi_metadata_alloc(&md_size);
        uint8_t *rpu = NULL, len[4];
        int rpu_size, ret;

        for (int j = 0; j < h; j++)
            for (int i = 0; i < w; i++) {
                int code = (int)lrint(tone(i, j, t, w, h) * 1024);
                y[j * w + i] = code > 1023 ? 1023 : code;
            }
        for (int j = 0; j < h / 2; j++)
            for (int i = 0; i < w / 2; i++) {
                u[j * (w / 2) + i] = 512 + (i * 40) / w;
                v[j * (w / 2) + i] = 512 - (j * 40) / h;
            }
        /* The layer's sample (x, y) sits on the base layer's column 2x,
         * between its rows 2y and 2y + 1. */
        for (int j = 0; j < eh; j++)
            for (int i = 0; i < ew; i++) {
                int code = (y[(2 * j) * w + 2 * i] + y[(2 * j + 1) * w + 2 * i] + 1) >> 1;
                ey[j * ew + i] = el_code(residual(code / 1024.0, i, j, t));
            }
        for (int i = 0; i < ew * eh / 4; i++)
            eu[i] = ev[i] = NLQ_OFFSET;

        put_plane(fbl, y, w * h);
        put_plane(fbl, u, w * h / 4);
        put_plane(fbl, v, w * h / 4);
        put_plane(fel, ey, ew * eh);
        put_plane(fel, eu, ew * eh / 4);
        put_plane(fel, ev, ew * eh / 4);

        if (!md)
            return 1;
        fill_metadata(md, t);
        ff_dovi_ctx_flush(&enc);
        enc.enable = 1;
        ret = ff_dovi_rpu_generate(&enc, md, FF_DOVI_WRAP_NAL, &rpu, &rpu_size);
        if (ret < 0) {
            fprintf(stderr, "RPU %d: %d\n", t, ret);
            return 1;
        }
        len[0] = (rpu_size + 2) >> 24;
        len[1] = (rpu_size + 2) >> 16;
        len[2] = (rpu_size + 2) >> 8;
        len[3] = rpu_size + 2;
        fwrite(len, 1, 4, frpu);
        fputc(0x7C, frpu);
        fputc(0x01, frpu);
        fwrite(rpu, 1, rpu_size, frpu);
        av_free(rpu);
        av_free(md);
    }
    ff_dovi_ctx_unref(&enc);
    fclose(fbl);
    fclose(fel);
    fclose(frpu);
    return 0;
}
