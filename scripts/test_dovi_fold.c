/*
 * FFmpeg patch 0323's fold of a Dolby Vision full enhancement layer into a
 * profile 8.1 luma curve (libavcodec/dovi_fold.c), on synthetic pictures:
 *  - a residual that is a polynomial of the base layer's luma is found
 *    again, piece by piece, to within a fraction of a 12-bit code;
 *  - a residual plus fine detail: the folded curve is as close as a curve
 *    can be (the detail's own size), the prediction alone far off;
 *  - a minimal layer, a disabled residual: nothing is folded, nothing read;
 *  - a piece with few samples, or samples of one tone, gets a lower order
 *    or nothing; no fit reaches beyond what was measured;
 *  - the 8.1 RPU written: no residual, no NLQ, the chroma prediction and
 *    the display management as they were, the 0x19 prefix first, and it
 *    reads back as the metadata it was written from;
 *  - every RPU with a residual (profile 7, MEL or FEL) among libdovi's test
 *    assets given on the command line converts to 8.1 and writes (nothing
 *    measured: no fold).
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libavcodec/dovi_fold.h"
#include "libavcodec/dovi_rpu.h"
#include "libavutil/common.h"
#include "libavutil/mem.h"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

#define DENOM 23
#define ONE ((double)(INT64_C(1) << DENOM))
#define SLOPE (1.0 / 2048)

static AVDOVIMetadata *p7(int full)
{
    size_t size;
    AVDOVIMetadata *md = av_dovi_metadata_alloc(&size);
    AVDOVIRpuDataHeader *hdr = av_dovi_get_header(md);
    AVDOVIDataMapping *map = av_dovi_get_mapping(md);
    AVDOVIColorMetadata *color = av_dovi_get_color(md);
    static const int ycc[9] = { 9575, 0, 14742, 9575, -1754, -4383, 9575, 17372, 0 };
    static const int lms[9] = { 7222, 8771, 390, 2654, 12430, 1300, 0, 422, 15962 };

    hdr->rpu_type = 2;
    hdr->rpu_format = 18;
    hdr->vdr_rpu_profile = 1;
    hdr->coef_log2_denom = DENOM;
    hdr->vdr_rpu_normalized_idc = 1;
    hdr->bl_bit_depth = 10;
    hdr->el_bit_depth = 10;
    hdr->vdr_bit_depth = 12;
    hdr->el_spatial_resampling_filter_flag = 1;
    map->curves[0].num_pivots = 3;
    map->curves[0].pivots[1] = 512;
    map->curves[0].pivots[2] = 1023;
    for (int i = 0; i < 2; i++) {
        map->curves[0].mapping_idc[i] = AV_DOVI_MAPPING_POLYNOMIAL;
        map->curves[0].poly_order[i] = 1;
    }
    map->curves[0].poly_coef[0][0] = llrint(0.02 * ONE);
    map->curves[0].poly_coef[0][1] = llrint(0.95 * ONE);
    map->curves[0].poly_coef[1][0] = llrint(-0.03 * ONE);
    map->curves[0].poly_coef[1][1] = llrint(1.05 * ONE);
    for (int c = 1; c < 3; c++) {
        AVDOVIReshapingCurve *cu = &map->curves[c];
        cu->num_pivots = 2;
        cu->pivots[1] = 1023;
        cu->mapping_idc[0] = AV_DOVI_MAPPING_MMR;
        cu->mmr_order[0] = 2;
        cu->mmr_constant[0] = llrint(0.01 * ONE * c);
        for (int o = 0; o < 2; o++)
            for (int k = 0; k < 7; k++)
                cu->mmr_coef[0][o][k] = llrint((k == c ? 1.0 : 0.001 * (k + o)) * ONE);
    }
    map->nlq_method_idc = AV_DOVI_NLQ_LINEAR_DZ;
    map->num_x_partitions = map->num_y_partitions = 1;
    map->nlq_pivots[1] = 1023;
    for (int c = 0; c < 3; c++) {
        map->nlq[c].nlq_offset = full ? 512 : 0;
        map->nlq[c].vdr_in_max = full ? llrint(0.25 * ONE) : (INT64_C(1) << DENOM);
        map->nlq[c].linear_deadzone_slope = full ? llrint(SLOPE * ONE) : 0;
    }
    for (int i = 0; i < 9; i++) {
        color->ycc_to_rgb_matrix[i] = av_make_q(ycc[i], 1 << 13);
        color->rgb_to_lms_matrix[i] = av_make_q(lms[i], 1 << 14);
    }
    color->ycc_to_rgb_offset[0] = av_make_q(1 << 24, 1 << 28);
    color->ycc_to_rgb_offset[1] = color->ycc_to_rgb_offset[2] = av_make_q(1 << 27, 1 << 28);
    color->signal_eotf = 65535;
    color->signal_bit_depth = 12;
    color->signal_full_range_flag = 1;
    color->source_min_pq = 62;
    color->source_max_pq = 3696;
    color->source_diagonal = 42;
    md->num_ext_blocks = 2;
    av_dovi_get_ext(md, 0)->level = 2;
    av_dovi_get_ext(md, 0)->l2.target_max_pq = 2081;
    av_dovi_get_ext(md, 0)->l2.trim_slope = 2048;
    av_dovi_get_ext(md, 0)->l2.trim_offset = 2048;
    av_dovi_get_ext(md, 0)->l2.trim_power = 2048;
    av_dovi_get_ext(md, 0)->l2.trim_chroma_weight = 2048;
    av_dovi_get_ext(md, 0)->l2.trim_saturation_gain = 2048;
    av_dovi_get_ext(md, 1)->level = 1;
    av_dovi_get_ext(md, 1)->l1.max_pq = 2800;
    av_dovi_get_ext(md, 1)->l1.avg_pq = 1200;
    return md;
}

static int el_code(double r)
{
    double a = fabs(r);
    int q;
    if (a < 0.5 * SLOPE)
        return 512;
    q = (int)lrint(a / SLOPE + 0.5);
    q = q > 511 ? 511 : q;
    return r < 0 ? 512 - q : 512 + q;
}

typedef double (*ResidualFn)(double s, int x, int y);

/* A base layer of w x h (MSB-aligned 10-bit) whose luma runs over [lo, hi]
 * and a layer of half the size holding residual(s). */
static void make(uint16_t *bl, uint16_t *el, int w, int h, double lo, double hi,
                 ResidualFn residual)
{
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            double t = lo + (hi - lo) * (0.6 * x / (w - 1) + 0.4 * y / (h - 1));
            int code = (int)lrint(t * 1024);
            bl[y * w + x] = (code > 1023 ? 1023 : code) << 6;
        }
    for (int y = 0; y < h / 2; y++)
        for (int x = 0; x < w / 2; x++) {
            int code = ((bl[2 * y * w + 2 * x] >> 6) + (bl[(2 * y + 1) * w + 2 * x] >> 6) + 1) >> 1;
            el[y * (w / 2) + x] = el_code(residual(code / 1024.0, x, y)) << 6;
        }
}

static double lift(double s, int x, int y) { return 0.03 - 0.02 * s + 0.05 * s * s; }
static double lift_fine(double s, int x, int y) { return 0.04 * sin(3.14159265 * s) + 0.006 * sin(x / 3.0) * cos(y / 2.0); }
static double flat(double s, int x, int y) { return 0.0; }

static double curve_at(const AVDOVIReshapingCurve *c, int code)
{
    double s = code / 1024.0;
    int i = 0;
    while (i < c->num_pivots - 2 && code >= c->pivots[i + 1])
        i++;
    return (c->poly_coef[i][0] + (c->poly_coef[i][1] + c->poly_coef[i][2] * s) * s) / ONE;
}

/* Mean |folded curve - (prediction + residual)| and |prediction - that|,
 * in 12-bit codes, over every tone in [lo, hi]. */
static void distance(const AVDOVIReshapingCurve *orig, const AVDOVIReshapingCurve *out,
                     ResidualFn residual, double lo, double hi, double *fold, double *pred)
{
    int n = 0;
    *fold = *pred = 0;
    for (int code = (int)(lo * 1024); code <= (int)(hi * 1024) && code < 1024; code++, n++) {
        double truth = curve_at(orig, code) + residual(code / 1024.0, 0, 1);
        *fold += fabs(curve_at(out, code) - truth);
        *pred += fabs(curve_at(orig, code) - truth);
    }
    *fold *= 4096.0 / n;
    *pred *= 4096.0 / n;
}

static void fold_picture(AVDOVIMetadata *md, ResidualFn residual, double lo, double hi,
                         int *folded, DOVIFoldStats *st)
{
    const int w = 512, h = 288;
    uint16_t *bl = malloc(sizeof(*bl) * w * h), *el = malloc(sizeof(*el) * w * h / 4);
    DOVIFoldPlane bp = { (uint8_t *)bl, w * 2, w, h, 6 };
    DOVIFoldPlane ep = { (uint8_t *)el, w, w / 2, h / 2, 6 };
    int ret;

    make(bl, el, w, h, lo, hi, residual);
    ret = ff_dovi_fold_measure(st, av_dovi_get_header(md), av_dovi_get_mapping(md), &bp, &ep, 1);
    CHECK(ret == 0, "measure: %d", ret);
    ret = ff_dovi_fold_metadata(md, st, folded);
    CHECK(ret == 0, "metadata: %d", ret);
    free(bl);
    free(el);
}

static void check_written(const AVDOVIMetadata *md, const char *what)
{
    DOVIFoldWriter w;
    DOVIContext dec = { 0 };
    AVDOVIMetadata *back = NULL;
    uint8_t *rpu, *rbsp;
    int size, n = 0, zeros = 0, ret;

    ff_dovi_fold_writer_init(&w, NULL, NULL);
    ret = ff_dovi_fold_write(&w, md, &rpu, &size);
    CHECK(ret == 0 && size > 8, "%s: write %d", what, ret);
    if (ret < 0)
        return;
    CHECK(rpu[0] == 0x19, "%s: the RPU starts with 0x%02x", what, rpu[0]);
    rbsp = av_mallocz(size + 64);
    for (int i = 0; i < size; i++) {
        if (zeros >= 2 && rpu[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = rpu[i] ? 0 : zeros + 1;
        rbsp[n++] = rpu[i];
    }
    dec.cfg.dv_profile = 8;
    ret = ff_dovi_rpu_parse(&dec, rbsp, n, AV_EF_CRCCHECK | AV_EF_EXPLODE);
    CHECK(ret >= 0, "%s: the written RPU does not read (%d)", what, ret);
    if (ret >= 0 && ff_dovi_get_metadata(&dec, &back) > 0) {
        const AVDOVIRpuDataHeader *h = av_dovi_get_header(back);
        const AVDOVIDataMapping *m = av_dovi_get_mapping(back), *o = av_dovi_get_mapping(md);
        CHECK(h->disable_residual_flag && !h->el_spatial_resampling_filter_flag &&
              m->nlq_method_idc == AV_DOVI_NLQ_NONE, "%s: a residual is left", what);
        for (int c = 0; c < 3; c++)
            CHECK(!memcmp(&m->curves[c], &o->curves[c], sizeof(m->curves[c])),
                  "%s: curve %d reads back otherwise", what, c);
        CHECK(av_dovi_get_color(back)->source_max_pq == av_dovi_get_color(md)->source_max_pq &&
              back->num_ext_blocks == md->num_ext_blocks,
              "%s: display management reads back otherwise", what);
        /* Read back grouped as the RPU carries them (display management
         * version 1, then 2): the same levels, as many of each. */
        for (int i = 0; i < md->num_ext_blocks; i++) {
            int level = av_dovi_get_ext(md, i)->level, in_md = 0, in_back = 0;
            for (int j = 0; j < md->num_ext_blocks; j++)
                in_md += av_dovi_get_ext(md, j)->level == level;
            for (int j = 0; j < back->num_ext_blocks; j++)
                in_back += av_dovi_get_ext(back, j)->level == level;
            CHECK(in_md == in_back, "%s: %d level %d blocks written, %d read back",
                  what, in_md, level, in_back);
        }
    }
    av_free(back);
    av_free(rbsp);
    av_free(rpu);
    ff_dovi_ctx_unref(&dec);
    ff_dovi_fold_writer_uninit(&w);
}

static void test_polynomial(void)
{
    AVDOVIMetadata *md = p7(1);
    AVDOVIReshapingCurve orig = av_dovi_get_mapping(md)->curves[0];
    AVDOVIReshapingCurve chroma = av_dovi_get_mapping(md)->curves[1];
    DOVIFoldStats st;
    double fold, pred;
    int folded;

    fold_picture(md, lift, 0.05, 0.95, &folded, &st);
    CHECK(folded == 2, "polynomial: %d pieces folded", folded);
    distance(&orig, &av_dovi_get_mapping(md)->curves[0], lift, 0.06, 0.94, &fold, &pred);
    printf("polynomial residual: folded %.3f, prediction alone %.2f (12-bit codes)\n", fold, pred);
    CHECK(fold < 1.0, "polynomial: folded curve %.3f codes away", fold);
    CHECK(av_dovi_get_mapping(md)->curves[0].poly_order[0] == 2, "polynomial: order not raised");
    CHECK(!memcmp(&chroma, &av_dovi_get_mapping(md)->curves[1], sizeof(chroma)),
          "polynomial: chroma changed");
    check_written(md, "polynomial");
    av_free(md);
}

static void test_fine(void)
{
    AVDOVIMetadata *md = p7(1);
    AVDOVIReshapingCurve orig = av_dovi_get_mapping(md)->curves[0];
    DOVIFoldStats st;
    double fold, pred;
    int folded;

    fold_picture(md, lift_fine, 0.05, 0.95, &folded, &st);
    distance(&orig, &av_dovi_get_mapping(md)->curves[0], lift_fine, 0.06, 0.94, &fold, &pred);
    printf("residual with fine detail: folded %.2f, prediction alone %.2f (12-bit codes)\n", fold, pred);
    CHECK(folded == 2 && fold * 10 < pred, "fine: folded %.2f, prediction %.2f", fold, pred);
    check_written(md, "fine");
    av_free(md);
}

static void test_minimal(void)
{
    AVDOVIMetadata *md = p7(0);
    AVDOVIReshapingCurve orig = av_dovi_get_mapping(md)->curves[0];
    DOVIFoldStats st;
    uint16_t px[64 * 64] = { 0 };
    DOVIFoldPlane p = { (uint8_t *)px, 128, 64, 64, 6 };
    int folded = -1;

    CHECK(!ff_dovi_fold_full_el(av_dovi_get_header(md), av_dovi_get_mapping(md)), "MEL taken for FEL");
    CHECK(ff_dovi_fold_measure(&st, av_dovi_get_header(md), av_dovi_get_mapping(md), &p, &p, 1) < 0,
          "MEL measured");
    CHECK(ff_dovi_fold_metadata(md, NULL, &folded) == 0 && folded == 0, "MEL folded");
    CHECK(!memcmp(&orig, &av_dovi_get_mapping(md)->curves[0], sizeof(orig)), "MEL luma changed");
    check_written(md, "minimal");
    av_free(md);

    md = p7(1);
    av_dovi_get_header(md)->disable_residual_flag = 1;
    CHECK(!ff_dovi_fold_full_el(av_dovi_get_header(md), av_dovi_get_mapping(md)),
          "a disabled residual taken for a layer");
    av_free(md);
}

static void test_sparse(void)
{
    AVDOVIMetadata *md = p7(1);
    AVDOVIReshapingCurve orig = av_dovi_get_mapping(md)->curves[0];
    const AVDOVIReshapingCurve *out = &av_dovi_get_mapping(md)->curves[0];
    DOVIFoldStats st;
    int folded;

    /* One tone only, all in the lower piece: a constant there, nothing in
     * the upper one, and nowhere beyond the largest residual measured. */
    fold_picture(md, lift, 0.30, 0.30, &folded, &st);
    CHECK(folded == 1, "sparse: %d pieces folded", folded);
    CHECK(out->poly_order[0] == orig.poly_order[0], "sparse: order raised on one tone");
    CHECK(!memcmp(&out->poly_coef[1], &orig.poly_coef[1], sizeof(orig.poly_coef[1])),
          "sparse: an unmeasured piece changed");
    for (int code = 0; code < 512; code++) {
        double add = curve_at(out, code) - curve_at(&orig, code);
        CHECK(fabs(add) <= 1.5 * st.r_abs_max[0] + 1e-6, "sparse: %.4f added at %d", add, code);
        if (fabs(add) > 1.5 * st.r_abs_max[0] + 1e-6)
            break;
    }
    av_free(md);

    /* A flat layer: nothing to add. */
    md = p7(1);
    fold_picture(md, flat, 0.05, 0.95, &folded, &st);
    for (int code = 0; code < 1024; code += 7)
        CHECK(fabs(curve_at(&av_dovi_get_mapping(md)->curves[0], code) - curve_at(&orig, code)) < 0.5 / 4096,
              "flat: the curve moved at %d", code);
    av_free(md);
}

/* libdovi's test RPU files: RPUs after 4-byte start codes, each from the
 * 0x19 prefix (or a whole UNSPEC62 NAL unit, 0x7C 0x01 first). */
static void test_assets(int argc, char **argv)
{
    int total = 0, total_fel = 0;
    for (int a = 1; a < argc; a++) {
        FILE *f = fopen(argv[a], "rb");
        uint8_t *buf;
        long size;
        int converted = 0, seen = 0, fel = 0;
        if (!f)
            continue;
        fseek(f, 0, SEEK_END);
        size = ftell(f);
        fseek(f, 0, SEEK_SET);
        buf = malloc(size + 64);
        if (fread(buf, 1, size, f) != (size_t)size)
            size = 0;
        fclose(f);
        for (long i = 0; i + 4 < size;) {
            long s = i + 4, e;
            if (memcmp(buf + i, "\0\0\0\1", 4)) {
                i++;
                continue;
            }
            for (e = s; e + 4 <= size && memcmp(buf + e, "\0\0\0\1", 4); e++)
                ;
            if (e + 4 > size)
                e = size;
            if (e - s > 3 && buf[s] == 0x7C && buf[s + 1] == 0x01)
                s += 2;
            if (e - s > 3 && buf[s] == 0x19) {
                DOVIContext dec = { 0 };
                AVDOVIMetadata *md = NULL;
                uint8_t *rbsp = av_mallocz(e - s + 64);
                int n = 0, zeros = 0;
                for (long k = s; k < e; k++) {
                    if (zeros >= 2 && buf[k] == 3) {
                        zeros = 0;
                        continue;
                    }
                    zeros = buf[k] ? 0 : zeros + 1;
                    rbsp[n++] = buf[k];
                }
                /* A residual, MEL or FEL: what a profile 7 stream carries. */
                if (ff_dovi_rpu_parse(&dec, rbsp, n, 0) >= 0 &&
                    ff_dovi_get_metadata(&dec, &md) > 0 &&
                    av_dovi_get_header(md)->rpu_type == 2 &&
                    !av_dovi_get_header(md)->disable_residual_flag &&
                    av_dovi_get_mapping(md)->nlq_method_idc == AV_DOVI_NLQ_LINEAR_DZ) {
                    DOVIFoldStats st = { 0 };
                    int folded = -1;
                    seen++;
                    fel += ff_dovi_fold_full_el(av_dovi_get_header(md), av_dovi_get_mapping(md));
                    st.num_pieces = av_dovi_get_mapping(md)->curves[0].num_pivots - 1;
                    if (ff_dovi_fold_metadata(md, &st, &folded) == 0) {
                        converted++;
                        CHECK(folded == 0, "%s: %d pieces folded with nothing measured", argv[a], folded);
                        check_written(md, argv[a]);
                    }
                    /* Again with a measured residual (0.01 + 0.02 s over every
                     * tone): the fold on the RPU's own curve writes too. */
                    av_free(md);
                    md = NULL;
                    if (ff_dovi_get_metadata(&dec, &md) > 0 &&
                        ff_dovi_fold_full_el(av_dovi_get_header(md), av_dovi_get_mapping(md))) {
                        const AVDOVIReshapingCurve *c = &av_dovi_get_mapping(md)->curves[0];
                        double den = 1 << av_dovi_get_header(md)->bl_bit_depth;
                        memset(&st, 0, sizeof(st));
                        st.num_pieces = FFMIN(c->num_pivots - 1, DOVI_FOLD_MAX_PIECES);
                        for (int p = 0; p < st.num_pieces; p++) {
                            st.s_min[p] = 2;
                            for (int code = c->pivots[p]; code < c->pivots[p + 1]; code++) {
                                double x = code / den, r = 0.01 + 0.02 * x;
                                for (int k = 0; k < 5; k++)
                                    st.s[p][k] += pow(x, k);
                                for (int k = 0; k < 3; k++)
                                    st.r[p][k] += r * pow(x, k);
                                st.r_abs_max[p] = FFMAX(st.r_abs_max[p], fabs(r));
                                st.s_min[p] = FFMIN(st.s_min[p], x);
                                st.s_max[p] = FFMAX(st.s_max[p], x);
                                st.n[p] += 4;
                            }
                            for (int k = 0; k < 5; k++)
                                st.s[p][k] *= 4;
                            for (int k = 0; k < 3; k++)
                                st.r[p][k] *= 4;
                        }
                        CHECK(ff_dovi_fold_metadata(md, &st, &folded) == 0 && folded > 0,
                              "%s: the measured residual is not folded", argv[a]);
                        check_written(md, argv[a]);
                    }
                }
                av_free(md);
                av_free(rbsp);
                ff_dovi_ctx_unref(&dec);
            }
            i = e;
        }
        if (seen)
            printf("%s: %d of %d RPUs with a residual (%d FEL) written as 8.1\n",
                   strrchr(argv[a], '/') ? strrchr(argv[a], '/') + 1 : argv[a], converted, seen, fel);
        CHECK(converted == seen, "%s: %d of %d", argv[a], converted, seen);
        total += seen;
        total_fel += fel;
        free(buf);
    }
    if (argc > 1)
        CHECK(total_fel > 0 && total > total_fel, "the assets hold %d RPUs with a residual, %d FEL",
              total, total_fel);
}

int main(int argc, char **argv)
{
    test_polynomial();
    test_fine();
    test_minimal();
    test_sparse();
    test_assets(argc, argv);
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("ok\n");
    return 0;
}
