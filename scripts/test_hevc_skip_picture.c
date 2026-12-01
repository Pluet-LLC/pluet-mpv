// hevc_skip_picture.h (FFmpeg patch 0311), read back by a parser and an
// arithmetic decoder of the test's own: every field of the slice header, every
// bin of every coding unit, the sizes of the substreams, and that nothing is
// left over. Random pictures: sizes that are no multiple of a CTB, tiles,
// wavefronts, every header flag.
#include <stdio.h>
#include <stdlib.h>
#include "hevc_skip_picture.h"

#define CHECK(x) do { if (!(x)) { printf("FAIL %s:%d: %s (case %d)\n", __FILE__, __LINE__, #x, the_case); exit(1); } } while (0)

static int the_case;

typedef struct { const uint8_t *d; int size, pos; } Bits;

static int bit(Bits *b) { CHECK(b->pos < b->size * 8); int v = b->d[b->pos >> 3] >> (7 - (b->pos & 7)) & 1; b->pos++; return v; }
static unsigned bits(Bits *b, int n) { unsigned v = 0; while (n--) v = v << 1 | bit(b); return v; }
static unsigned ue(Bits *b) { int n = 0; while (!bit(b)) n++; return (1u << n) - 1 + bits(b, n); }

// The arithmetic decoder of H.265 9.3.4.3
typedef struct { Bits b; unsigned range, offset; uint8_t state[7], mps[7]; } Dec;

static void dec_init(Dec *d, const uint8_t *data, int size)
{
    d->b = (Bits){ data, size, 0 };
    d->range = 510;
    d->offset = bits(&d->b, 9);
}

static void ctx_init(Dec *d, int qp)
{
    static const int init[7] = { 154, 197, 185, 201, 107, 139, 126 };
    for (int i = 0; i < 7; i++) {
        int m = (init[i] >> 4) * 5 - 45, n = ((init[i] & 15) << 3) - 16;
        int pre = ((m * (qp < 0 ? 0 : qp > 51 ? 51 : qp)) >> 4) + n;
        pre = pre < 1 ? 1 : pre > 126 ? 126 : pre;
        d->mps[i] = pre > 63;
        d->state[i] = d->mps[i] ? pre - 64 : 63 - pre;
    }
}

static int bin(Dec *d, int c)
{
    unsigned lps = hevc_skip_range_lps[d->state[c]][(d->range >> 6) & 3];
    int v = d->mps[c];
    d->range -= lps;
    if (d->offset >= d->range) {
        v = !v;
        d->offset -= d->range;
        d->range = lps;
        if (!d->state[c])
            d->mps[c] = !d->mps[c];
        d->state[c] = hevc_skip_next_lps[d->state[c]];
    } else if (d->state[c] < 62) {
        d->state[c]++;
    }
    while (d->range < 256) {
        d->range <<= 1;
        d->offset = d->offset << 1 | bit(&d->b);
    }
    return v;
}

static int terminate(Dec *d)
{
    d->range -= 2;
    if (d->offset >= d->range)
        return 1;
    while (d->range < 256) {
        d->range <<= 1;
        d->offset = d->offset << 1 | bit(&d->b);
    }
    return 0;
}

#define MAXCB 1024
static uint8_t depth_map[MAXCB][MAXCB], seen[MAXCB][MAXCB]; // per 8x8
static int tile_map[MAXCB][MAXCB];                          // per 8x8

static void quadtree(Dec *d, const HEVCSkipPicture *p, int x, int y, int log2, int tile)
{
    int size = 1 << log2, depth = p->log2_ctb - log2, split;
    int left = x > 0 && tile_map[y >> 3][(x >> 3) - 1] == tile;
    int up   = y > 0 && tile_map[(y >> 3) - 1][x >> 3] == tile;

    if (x + size <= p->width && y + size <= p->height && log2 > p->log2_min_cb) {
        int inc = (left && depth_map[y >> 3][(x >> 3) - 1] > depth) + (up && depth_map[(y >> 3) - 1][x >> 3] > depth);
        split = bin(d, 4 + inc);
        CHECK(!split);
    } else {
        split = log2 > p->log2_min_cb;
    }
    if (split) {
        for (int i = 0; i < 4; i++) {
            int sx = x + (i & 1) * size / 2, sy = y + (i >> 1) * size / 2;
            if (sx < p->width && sy < p->height)
                quadtree(d, p, sx, sy, log2 - 1, tile);
        }
        return;
    }
    CHECK(x + size <= p->width && y + size <= p->height);
    if (p->transquant_bypass)
        CHECK(bin(d, 0) == 0);
    CHECK(bin(d, 1 + left + up) == 1); // cu_skip_flag; merge_idx isn't there
    for (int j = y >> 3; j < (y + size) >> 3; j++) {
        for (int i = x >> 3; i < (x + size) >> 3; i++) {
            CHECK(!seen[j][i]);
            seen[j][i] = 1;
            depth_map[j][i] = depth;
        }
    }
}

static int rnd(int n) { return rand() % n; }

int main(void)
{
    static uint8_t out[1 << 20], raw[1 << 20];
    int substreams = 0, tiles = 0, refused = 0;

    for (the_case = 0; the_case < 20000; the_case++) {
        unsigned cols[8], rows[8];
        HEVCSkipPicture p = {
            .nal_unit_type = rnd(10), .temporal_id = rnd(3),
            .log2_ctb = 4 + rnd(3), .chroma_format_idc = 1,
            .sao = rnd(2), .log2_max_poc_lsb = 4 + rnd(13), .nb_st_rps = rnd(3) * 7,
            .long_term_ref_pics = rnd(2), .num_long_term_sps = rnd(2), .temporal_mvp = rnd(2),
            .pps_id = rnd(64), .num_extra_bits = rnd(3), .output_flag_present = rnd(2),
            .cabac_init_present = rnd(2), .weighted_pred = rnd(2), .slice_chroma_qp_offsets = rnd(2),
            .chroma_qp_offset_list = rnd(2), .deblocking_control = rnd(2), .deblocking_override = rnd(2),
            .disable_dbf = rnd(2), .loop_filter_across_slices = rnd(2), .slice_header_extension = rnd(2),
            .transquant_bypass = rnd(2), .wpp = rnd(2), .init_qp = rnd(52) - rnd(2) * 12,
            .col_bd = cols, .row_bd = rows,
        };
        int wide = rnd(50) == 0, nb, size, n = 0, neg, start, data, ctb, cw, ch, total, sub = 0, expected;
        unsigned offsets[2048];
        Bits b;
        Dec d, sync;

        p.log2_min_cb = 3 + rnd(p.log2_ctb - 2);
        p.width  = (1 + rnd(wide ? 4096 >> p.log2_min_cb : 400 >> p.log2_min_cb)) << p.log2_min_cb;
        p.height = (1 + rnd(wide ? 2304 >> p.log2_min_cb : 300 >> p.log2_min_cb)) << p.log2_min_cb;
        ctb = 1 << p.log2_ctb;
        cw = (p.width + ctb - 1) / ctb;
        ch = (p.height + ctb - 1) / ctb;
        p.nb_columns = rnd(3) ? 1 : 1 + rnd(cw < 5 ? cw : 5);
        p.nb_rows    = rnd(3) ? 1 : 1 + rnd(ch < 5 ? ch : 5);
        for (int i = 0; i <= p.nb_columns; i++)
            cols[i] = i * cw / p.nb_columns;
        for (int i = 0; i <= p.nb_rows; i++)
            rows[i] = i * ch / p.nb_rows;
        p.poc = rnd(100000) - 50000;
        p.nb_refs = 1 + rnd(6);
        p.ref_used = rnd(p.nb_refs);
        neg = rnd(p.nb_refs + 1);
        for (int i = 0, v = 0; i < neg; i++)
            p.delta_poc[i] = v -= 1 + rnd(40);
        for (int i = neg, v = 0; i < p.nb_refs; i++)
            p.delta_poc[i] = v += 1 + rnd(40);

        size = hevc_skip_picture(&p, out, sizeof(out));
        if (size < 0) {
            refused++;
            continue;
        }

        // No start code can be mistaken in it, and it is escaped as it must be.
        for (int i = 0; i + 2 < size; i++)
            CHECK(!(!out[i] && !out[i + 1] && out[i + 2] < 3));
        CHECK(out[size - 1]);
        CHECK(out[0] == p.nal_unit_type << 1 && out[1] == p.temporal_id + 1);

        // The header, unescaped
        for (int i = 2, z = 0; i < size; i++) {
            if (z >= 2 && out[i] == 3) {
                CHECK(i + 1 == size || out[i + 1] <= 3);
                z = 0;
                continue;
            }
            z = out[i] ? 0 : z + 1;
            raw[n++] = out[i];
        }
        b = (Bits){ raw, n, 0 };
        CHECK(bit(&b) == 1);
        CHECK(ue(&b) == (unsigned)p.pps_id);
        bits(&b, p.num_extra_bits);
        CHECK(ue(&b) == 1);
        if (p.output_flag_present)
            CHECK(bit(&b) == 1);
        CHECK(bits(&b, p.log2_max_poc_lsb) == (p.poc & ((1u << p.log2_max_poc_lsb) - 1)));
        CHECK(!bit(&b));
        if (p.nb_st_rps)
            CHECK(!bit(&b));
        CHECK(ue(&b) == (unsigned)neg);
        CHECK(ue(&b) == (unsigned)(p.nb_refs - neg));
        for (int i = 0, v = 0; i < p.nb_refs; i++) {
            if (i == neg)
                v = 0;
            v += (i < neg ? -1 : 1) * (int)(ue(&b) + 1);
            CHECK(v == p.delta_poc[i]);
            CHECK(bit(&b) == (i == p.ref_used));
        }
        if (p.long_term_ref_pics) {
            if (p.num_long_term_sps)
                CHECK(ue(&b) == 0);
            CHECK(ue(&b) == 0);
        }
        if (p.temporal_mvp)
            CHECK(!bit(&b));
        if (p.sao)
            CHECK(!bits(&b, 2));
        CHECK(bit(&b));
        CHECK(ue(&b) == 0);
        if (p.cabac_init_present)
            CHECK(!bit(&b));
        if (p.weighted_pred)
            CHECK(ue(&b) == 0 && ue(&b) == 0 && !bits(&b, 2));
        CHECK(ue(&b) == 4);
        CHECK(ue(&b) == 0);
        if (p.slice_chroma_qp_offsets)
            CHECK(ue(&b) == 0 && ue(&b) == 0);
        if (p.chroma_qp_offset_list)
            CHECK(!bit(&b));
        if (p.deblocking_control && p.deblocking_override)
            CHECK(!bit(&b));
        if (p.loop_filter_across_slices && !(p.deblocking_control && p.disable_dbf))
            CHECK(bit(&b));
        nb = 0;
        if (p.wpp || p.nb_columns > 1 || p.nb_rows > 1) {
            int len;
            nb = ue(&b);
            CHECK(nb < 2048);
            len = nb ? ue(&b) + 1 : 0;
            for (int i = 0; i < nb; i++)
                offsets[i] = bits(&b, len) + 1;
        }
        expected = p.wpp ? p.nb_columns * ch : p.nb_columns * p.nb_rows;
        CHECK(nb == expected - 1);
        if (p.slice_header_extension)
            CHECK(ue(&b) == 0);
        CHECK(bit(&b));
        while (b.pos & 7)
            CHECK(!bit(&b));

        // The data: where it is in the escaped NAL unit, as the offsets count
        data = b.pos >> 3;
        for (int i = 2, z = 0, k = 0; ; i++) {
            if (k == data) {
                start = i;
                break;
            }
            if (z >= 2 && out[i] == 3) {
                z = 0;
                continue;
            }
            z = out[i] ? 0 : z + 1;
            k++;
        }

        for (int y = 0; y < p.height >> 3; y++) {
            for (int x = 0; x < p.width >> 3; x++) {
                int t = 0;
                for (int i = 0; i < p.nb_columns; i++)
                    for (int j = 0; j < p.nb_rows; j++)
                        if ((x << 3 >> p.log2_ctb) >= (int)cols[i] && (x << 3 >> p.log2_ctb) < (int)cols[i + 1] &&
                            (y << 3 >> p.log2_ctb) >= (int)rows[j] && (y << 3 >> p.log2_ctb) < (int)rows[j + 1])
                            t = j * p.nb_columns + i;
                tile_map[y][x] = t;
                seen[y][x] = 0;
            }
        }
        memset(&d, 0, sizeof(d));
        memset(&sync, 0, sizeof(sync));
        total = start;
        for (int t = 0; t < p.nb_columns * p.nb_rows; t++) {
            int x0 = cols[t % p.nb_columns], x1 = cols[t % p.nb_columns + 1];
            int y0 = rows[t / p.nb_columns], y1 = rows[t / p.nb_columns + 1];

            for (int y = y0; y < y1; y++) {
                for (int x = x0; x < x1; x++) {
                    int end, last = x == cw - 1 && y == ch - 1;

                    if (x == x0 && (y == y0 || p.wpp)) {
                        // A new substream, at its own place
                        static uint8_t un[1 << 20];
                        int len = sub < nb ? (int)offsets[sub] : size - total, m = 0;

                        CHECK(len > 0 && total + len <= size);
                        for (int i = 0, z = 0; i < len; i++) {
                            if (z >= 2 && out[total + i] == 3) {
                                z = 0;
                                continue;
                            }
                            z = out[total + i] ? 0 : z + 1;
                            un[m++] = out[total + i];
                        }
                        dec_init(&d, un, m);
                        if (y == y0 || x1 - x0 < 2) {
                            ctx_init(&d, p.init_qp);
                        } else {
                            memcpy(d.state, sync.state, sizeof(d.state));
                            memcpy(d.mps, sync.mps, sizeof(d.mps));
                        }
                        total += len;
                        sub++;
                    }
                    quadtree(&d, &p, x << p.log2_ctb, y << p.log2_ctb, p.log2_ctb, t);
                    if (x == x0 + 1)
                        sync = d;
                    end = terminate(&d);
                    CHECK(end == last);
                    if (!end && x == x1 - 1 && (p.wpp || y == y1 - 1)) {
                        CHECK(terminate(&d) == 1);
                        end = 1;
                    }
                    if (end) {
                        // The last bit the decoder has read is the stop bit,
                        // and zeros follow to the byte's end.
                        Bits r = d.b;

                        r.pos--;
                        CHECK(bit(&r) == 1);
                        CHECK(r.size * 8 - r.pos < 8);
                        while (r.pos < r.size * 8)
                            CHECK(!bit(&r));
                    }
                }
            }
        }
        CHECK(sub == nb + 1 && total == size);
        for (int y = 0; y < p.height >> 3; y++)
            for (int x = 0; x < p.width >> 3; x++)
                CHECK(seen[y][x]);
        substreams += sub;
        tiles += p.nb_columns * p.nb_rows > 1;
    }

    // What it must not write
    {
        unsigned cols[] = { 0, 1 }, rows[] = { 0, 1 };
        HEVCSkipPicture p = { .width = 16, .height = 16, .log2_ctb = 4, .log2_min_cb = 3, .nb_columns = 1, .nb_rows = 1,
                              .col_bd = cols, .row_bd = rows, .log2_max_poc_lsb = 8, .nb_refs = 1, .delta_poc = { -1 } };

        the_case = -1;
        CHECK(hevc_skip_picture(&p, out, 100) > 0);
        CHECK(hevc_skip_picture(&p, out, 4) < 0);
        p.delta_poc[0] = 0;
        CHECK(hevc_skip_picture(&p, out, 100) < 0);
        p.nb_refs = 0;
        CHECK(hevc_skip_picture(&p, out, 100) < 0);
        p.nb_refs = 2, p.delta_poc[0] = -3, p.delta_poc[1] = -2;
        CHECK(hevc_skip_picture(&p, out, 100) < 0);
        p.nb_refs = 17;
        CHECK(hevc_skip_picture(&p, out, 100) < 0);
    }
    printf("ok: 20000 pictures (%d with tiles, %d substreams), %d refused\n", tiles, substreams, refused);
    return refused > 0;
}
