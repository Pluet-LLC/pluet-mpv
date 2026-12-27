// See test_secondary_sub_clear.sh.
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define MPMAX(a, b) ((a) > (b) ? (a) : (b))
#define MPMIN(a, b) ((a) < (b) ? (a) : (b))

struct mp_rect { int x0, y0, x1, y1; };
struct mp_osd_res { int w, h; };
enum { SUBBITMAP_LIBASS = 1, SUBBITMAP_BGRA };
struct sub_bitmap { int x, y, dw, dh; void *bitmap; int stride, w, h; };
struct sub_bitmaps { struct sub_bitmap *parts; int num_parts, change_id, format; };
struct osd_object { int clear_shift, vo_change_id; };

static void mp_rect_union(struct mp_rect *a, const struct mp_rect *b)
{
    a->x0 = MPMIN(a->x0, b->x0);
    a->y0 = MPMIN(a->y0, b->y0);
    a->x1 = MPMAX(a->x1, b->x1);
    a->y1 = MPMAX(a->y1, b->y1);
}

#include "clear.inc"

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static const struct mp_osd_res res = {1920, 1080};
static const double line = 38.0 / 720; // 57 px

static int place(struct osd_object *o, struct sub_bitmaps *first, struct sub_bitmap *p, int n)
{
    struct sub_bitmaps second = {p, n, o->vo_change_id, 0};
    int was = p->y, id = o->vo_change_id, before = o->clear_shift;
    keep_clear(o, first, &second, res, line);
    CHECK(p->y - was == o->clear_shift);
    CHECK((o->vo_change_id != id) == (o->clear_shift != before));
    CHECK(second.change_id == o->vo_change_id);
    return p->y - was;
}

int main(void)
{
    struct osd_object o = {0};

    // One line, the second a line and a bit above: both as they are.
    struct sub_bitmap one[] = {{600, 978, 700, 45, NULL, 0, 0, 0}};
    struct sub_bitmaps first = {one, 1, 1, 0};
    struct sub_bitmap s1[] = {{640, 915, 640, 36, NULL, 0, 0, 0}};
    CHECK(place(&o, &first, s1, 1) == 0);
    // Nothing of the first on now.
    struct sub_bitmap s0[] = {{640, 915, 640, 36, NULL, 0, 0, 0}};
    CHECK(place(&o, NULL, s0, 1) == 0);

    // Two lines, then three: up by one line of the first's, by two; the same
    // with ink a few pixels taller or lower.
    for (int ink = -6; ink <= 6; ink++) {
        struct sub_bitmap two[] = {{600, 978, 700, 45, NULL, 0, 0, 0}, {500, 921 + ink, 900, 45, NULL, 0, 0, 0}};
        struct sub_bitmaps f2 = {two, 2, 1, 0};
        struct sub_bitmap s2[] = {{640, 915, 640, 36, NULL, 0, 0, 0}};
        CHECK(place(&o, &f2, s2, 1) == -57);
        struct sub_bitmap three[] = {{600, 978, 700, 45, NULL, 0, 0, 0}, {500, 921, 900, 45, NULL, 0, 0, 0}, {500, 864 + ink, 900, 45, NULL, 0, 0, 0}};
        struct sub_bitmaps f3 = {three, 3, 1, 0};
        struct sub_bitmap s3[] = {{640, 915, 640, 36, NULL, 0, 0, 0}};
        CHECK(place(&o, &f3, s3, 1) == -114);
    }

    // The first at the top, two lines: the second under it goes down.
    struct sub_bitmap top[] = {{600, 55, 700, 45, NULL, 0, 0, 0}, {600, 112, 700, 45, NULL, 0, 0, 0}};
    struct sub_bitmaps ft = {top, 2, 1, 0};
    struct sub_bitmap st[] = {{640, 128, 640, 36, NULL, 0, 0, 0}};
    CHECK(place(&o, &ft, st, 1) == 57);

    // A sign beside it is not in its way; one over it is.
    struct sub_bitmap sign[] = {{40, 900, 300, 80, NULL, 0, 0, 0}};
    struct sub_bitmaps fs = {sign, 1, 1, 0};
    struct sub_bitmap ss[] = {{640, 915, 640, 36, NULL, 0, 0, 0}};
    CHECK(place(&o, &fs, ss, 1) == 0);
    sign[0].x = 500;
    CHECK(place(&o, &fs, ss, 1) < 0);
    CHECK(ss[0].y + 36 <= 900);

    // Room for it, but not a whole number of lines away: just off it.
    struct sub_bitmap most[] = {{0, 40, 1920, 1040, NULL, 0, 0, 0}};
    struct sub_bitmaps fm = {most, 1, 1, 0};
    struct sub_bitmap sm[] = {{640, 915, 640, 36, NULL, 0, 0, 0}};
    CHECK(place(&o, &fm, sm, 1) < 0);
    CHECK(sm[0].y >= 0 && sm[0].y + 36 <= 40);

    // A picture over all of the screen: no room, left where it is.
    struct sub_bitmap all[] = {{0, 0, 1920, 1080, NULL, 0, 0, 0}};
    struct sub_bitmaps fa = {all, 1, 1, 0};
    struct sub_bitmap sa[] = {{640, 915, 640, 36, NULL, 0, 0, 0}};
    CHECK(place(&o, &fa, sa, 1) == 0);

    // Any two: never over each other where there is room, never off the screen.
    srand(7);
    for (int i = 0; i < 200000; i++) {
        struct sub_bitmap f[4], s[2];
        int nf = 1 + rand() % 4, ns = 1 + rand() % 2;
        for (int n = 0; n < nf; n++)
            f[n] = (struct sub_bitmap){rand() % 1500, rand() % 1000, 20 + rand() % 400, 10 + rand() % 60, NULL, 0, 0, 0};
        int y = 60 + rand() % 900;
        for (int n = 0; n < ns; n++)
            s[n] = (struct sub_bitmap){400 + rand() % 200, y + 45 * n, 200 + rand() % 800, 36, NULL, 0, 0, 0};
        struct sub_bitmaps ff = {f, nf, 1, 0};
        place(&o, &ff, s, ns);
        for (int n = 0; n < ns; n++) {
            CHECK(s[n].y >= 0 && s[n].y + s[n].dh <= res.h);
            for (int m = 0; m < nf; m++) {
                CHECK(s[n].x >= f[m].x + f[m].dw || f[m].x >= s[n].x + s[n].dw ||
                      s[n].y >= f[m].y + f[m].dh || f[m].y >= s[n].y + s[n].dh);
            }
        }
    }

    // The empty rows of a bitmap are not in the way, drawn ones are; the same
    // at another size than its own.
    static uint8_t a8[80][64], bgra[40][64][4];
    for (int y = 24; y < 60; y++)
        a8[y][5] = 255;
    for (int y = 12; y < 30; y++)
        bgra[y][63][3] = 9;
    for (int bigger = 0; bigger < 2; bigger++) {
        struct sub_bitmap padded[] = {{600, 954, 700, 80, bigger ? (void *)bgra : (void *)a8, bigger ? 256 : 64, 64,
                                       bigger ? 40 : 80}};
        struct sub_bitmaps fp = {padded, 1, 1, bigger ? SUBBITMAP_BGRA : SUBBITMAP_LIBASS};
        struct sub_bitmap sp[] = {{640, 935, 640, 36, NULL, 0, 0, 0}}; // ends at 971, the ink starts at 978
        CHECK(place(&o, &fp, sp, 1) == 0);
        sp[0].y = 945;
        CHECK(place(&o, &fp, sp, 1) == -57);
        padded[0].y = 1; // its ink is at 25..61
        struct sub_bitmap under[] = {{640, 66, 640, 36, NULL, 0, 0, 0}};
        CHECK(place(&o, &fp, under, 1) == 0);
    }

    // No part at all, no size.
    struct sub_bitmap none[] = {{0, 0, 0, 0, NULL, 0, 0, 0}};
    CHECK(place(&o, &first, none, 1) == 0);
    puts("secondary sub kept clear: ok");
    return 0;
}
