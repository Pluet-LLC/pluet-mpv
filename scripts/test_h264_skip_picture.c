// See test_h264_skip_picture.sh.
#include <stdio.h>
#include <stdlib.h>
#include "h264_skip_picture.h"

#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static uint8_t rbsp[70000];
static int size, pos;           // bytes, bits

static int u(int n)
{
    int v = 0;

    while (n-- > 0) {
        CHECK(pos < size * 8);
        v = v << 1 | (rbsp[pos >> 3] >> (7 - (pos & 7)) & 1);
        pos++;
    }
    return v;
}
static int ue(void) { int n = 0; while (!u(1)) n++; return (1 << n) - 1 + u(n); }
static int se(void) { int k = ue(); return k & 1 ? (k + 1) / 2 : -(k / 2); }

// 9.3.1.2, 9.3.3.2
static int range, offset, state, mps;
static const uint8_t next_lps[64] = {
    0, 0, 1, 2, 2, 4, 4, 5, 6, 7, 8, 9, 9, 11, 11, 12, 13, 13, 15, 15, 16, 16, 18, 18, 19, 19, 21, 21, 22, 22, 23, 24,
    24, 25, 26, 26, 27, 27, 28, 29, 29, 30, 30, 30, 31, 32, 32, 33, 33, 33, 34, 34, 35, 35, 35, 36, 36, 36, 37, 37, 37, 38, 38, 63,
};
static void renorm(void) { while (range < 256) { range <<= 1; offset = offset << 1 | u(1); } }
static int bin(void)
{
    int lps = hevc_skip_range_lps[state][range >> 6 & 3], v = mps;

    range -= lps;
    if (offset >= range) {
        v = !mps;
        offset -= range;
        range = lps;
        if (!state)
            mps = !mps;
        state = next_lps[state];
    } else if (state < 62) {
        state++;
    }
    renorm();
    return v;
}
static int terminate(void)
{
    range -= 2;
    if (offset >= range)
        return 1;
    renorm();
    return 0;
}

static int rnd(int n) { return rand() % n; }

int main(void)
{
    static uint8_t buf[66000];
    long bytes = 0;

    srand(1);
    for (int k = 0; k < 20000; k++) {
        H264SkipPicture p = {
            .mbs = k % 50 ? 1 + rnd(400) : 8160 + rnd(25000), .log2_max_frame_num = 4 + rnd(13), .poc_type = rnd(3),
            .log2_max_poc_lsb = 4 + rnd(13), .delta_pic_order_always_zero = rnd(2), .pps_id = rnd(256),
            .cabac = rnd(2), .pic_order_present = rnd(2), .redundant_pic_cnt_present = rnd(2),
            .weighted_pred = rnd(2), .chroma = rnd(4) > 0, .deblocking_control = rnd(2), .qp = rnd(64) - 12,
            .nal_ref_idc = rnd(4), .delta_poc_bottom = rnd(9) - 4, .delta_poc = { rnd(9) - 4, rnd(9) - 4 },
            .adaptive_marking = rnd(2), .nb_mmco = rnd(4),
        };
        int n, zeros = 0, end;

        p.frame_num = rnd(1 << p.log2_max_frame_num);
        p.poc_lsb = rnd(1 << p.log2_max_poc_lsb);
        for (int i = 0; i < p.nb_mmco; i++)
            p.mmco[i] = rnd(1 << p.log2_max_frame_num);
        n = h264_skip_picture(&p, buf, p.mbs / 8 + 1020);
        CHECK(n > 1);
        bytes += n;
        CHECK(buf[0] == (p.nal_ref_idc << 5 | 1));
        size = 0;
        for (int i = 1; i < n; i++) {
            CHECK(!(zeros >= 2 && buf[i] < 3));
            if (zeros >= 2 && buf[i] == 3) {
                zeros = 0;
                continue;
            }
            zeros = buf[i] ? 0 : zeros + 1;
            rbsp[size++] = buf[i];
        }
        CHECK(rbsp[size - 1]);
        for (end = size * 8 - 1; !(rbsp[end >> 3] >> (7 - (end & 7)) & 1); end--)
            ;   // the stop bit

        pos = 0;
        CHECK(ue() == 0 && ue() == 5 && ue() == p.pps_id && u(p.log2_max_frame_num) == p.frame_num);
        if (p.poc_type == 0) {
            CHECK(u(p.log2_max_poc_lsb) == p.poc_lsb);
            CHECK(!p.pic_order_present || se() == p.delta_poc_bottom);
        }
        if (p.poc_type == 1 && !p.delta_pic_order_always_zero) {
            CHECK(se() == p.delta_poc[0]);
            CHECK(!p.pic_order_present || se() == p.delta_poc[1]);
        }
        CHECK(!p.redundant_pic_cnt_present || ue() == 0);
        CHECK(u(1) && ue() == 0 && !u(1));
        if (p.weighted_pred) {
            CHECK(ue() == 0);
            CHECK(!p.chroma || ue() == 0);
            CHECK(!u(1));
            CHECK(!p.chroma || !u(1));
        }
        if (p.nal_ref_idc) {
            CHECK(u(1) == p.adaptive_marking);
            if (p.adaptive_marking) {
                for (int i = 0; i < p.nb_mmco; i++)
                    CHECK(ue() == 1 && ue() == p.mmco[i]);
                CHECK(ue() == 0);
            }
        }
        CHECK(!p.cabac || ue() == 0);
        CHECK(se() == 0);
        CHECK(!p.deblocking_control || ue() == 1);
        if (!p.cabac) {
            CHECK(ue() == p.mbs && pos == end);
            continue;
        }
        while (pos & 7)
            CHECK(u(1));
        int qp = p.qp < 0 ? 0 : p.qp > 51 ? 51 : p.qp, pre = ((23 * qp) >> 4) + 33;
        pre = pre < 1 ? 1 : pre > 126 ? 126 : pre;
        mps = pre > 63;
        state = mps ? pre - 64 : 63 - pre;
        range = 510;
        offset = u(9);
        for (int i = 0; i < p.mbs; i++) {
            CHECK(bin() == 1);
            CHECK(terminate() == (i == p.mbs - 1));
        }
        // 9.3.4.5: the last bit in the arithmetic decoder is the stop bit.
        CHECK(pos - 1 == end);
    }
    // Nothing is written past a buffer that is too small.
    {
        H264SkipPicture p = { .mbs = 30000, .log2_max_frame_num = 4, .cabac = 1, .qp = 26 };
        for (int s = 2; s < 60; s++)
            CHECK(h264_skip_picture(&p, buf, s) <= s);
    }
    printf("ok: 20000 pictures, %ld bytes\n", bytes);
    return 0;
}
