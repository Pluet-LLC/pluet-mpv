// See test_sub_hang.sh.
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MPMAX(a, b) ((a) > (b) ? (a) : (b))
#define MPMIN(a, b) ((a) < (b) ? (a) : (b))

struct mp_rect { int x0, y0, x1, y1; };
struct mp_osd_res { int w, h; };
enum { SUBBITMAP_LIBASS = 1, SUBBITMAP_BGRA };
struct sub_bitmap { int x, y, dw, dh; void *bitmap; int stride, w, h; };
struct sub_bitmaps { struct sub_bitmap *parts; int num_parts, change_id, format; };
struct osd_object { int vo_change_id, hang_shift, hang_lines; struct mp_rect hang_box; };
struct sub_hang { double top, line; int lines; };

static void mp_rect_union(struct mp_rect *a, const struct mp_rect *b)
{
    a->x0 = MPMIN(a->x0, b->x0);
    a->y0 = MPMIN(a->y0, b->y0);
    a->x1 = MPMAX(a->x1, b->x1);
    a->y1 = MPMAX(a->y1, b->y1);
}

static bool mp_rect_equals(const struct mp_rect *a, const struct mp_rect *b)
{
    return !memcmp(a, b, sizeof(*a));
}

#include "hang.inc"

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

// A phone held upright, 1080 pixels wide: the text hangs at 1500; a line of
// the primary's is 50 pixels, of the secondary's 40.
static const struct mp_osd_res res = {1080, 2000};
static const struct sub_hang own = {0.75, 0.025, 1};
enum { TOP = 1500, OWN = 50, OVER = 40, GAP = 6 };

// The primary, rows lines from its own height; the secondary has text for
// lines and draws drawn. How far down the primary went.
static int place(struct osd_object *o, int rows, int width, int lines, int drawn, bool prefetch)
{
    struct sub_bitmap p[8], s[8];
    for (int n = 0; n < rows; n++)
        p[n] = (struct sub_bitmap){100, TOP + 8 + n * OWN, width, 38, NULL, 0, 0, 0};
    for (int n = 0; n < drawn; n++) // (a tail and an outline over the line's end)
        s[n] = (struct sub_bitmap){120, TOP + 5 + n * OVER, 700, 41, NULL, 0, 0, 0};
    struct sub_bitmaps first = {p, rows, o->vo_change_id, 0}, second = {s, drawn, 1, 0};
    struct sub_hang over = {0.75, 0.02, lines};
    int id = o->vo_change_id, before = o->hang_shift;
    struct osd_object was = *o;
    CHECK(hang_under(o, &first, drawn ? &second : NULL, res, &own, &over, prefetch));
    int shift = p[0].y - TOP - 8;
    for (int n = 0; n < rows; n++)
        CHECK(p[n].y == TOP + 8 + n * OWN + shift);
    if (prefetch) {
        CHECK(!memcmp(&was, o, sizeof(was)));
        return shift;
    }
    CHECK(shift == o->hang_shift);
    CHECK((o->vo_change_id != id) == (shift != before));
    CHECK(first.change_id == o->vo_change_id);
    if (drawn)
        CHECK(p[0].y >= s[drawn - 1].y + 37);
    return shift;
}

int main(void)
{
    struct osd_object o = {0};

    // Under one line, whether the secondary has one just now or not.
    CHECK(place(&o, 1, 600, 0, 0, false) == OVER + GAP);
    CHECK(place(&o, 1, 600, 1, 1, false) == OVER + GAP);
    CHECK(place(&o, 3, 800, 1, 1, false) == OVER + GAP);

    // Two lines while the primary's is on: room for them before they are
    // drawn, while they are, and after.
    CHECK(place(&o, 3, 810, 2, 0, false) == 2 * OVER + GAP);
    CHECK(place(&o, 3, 810, 2, 2, false) == 2 * OVER + GAP);
    CHECK(place(&o, 3, 810, 2, 0, false) == 2 * OVER + GAP);
    CHECK(place(&o, 3, 810, 2, 1, false) == 2 * OVER + GAP);
    // The primary's next line, none of the secondary's: up again.
    CHECK(place(&o, 1, 500, 0, 0, false) == OVER + GAP);

    // Wrapped into three when drawn: the room is kept for this line, and
    // gone with the next one.
    CHECK(place(&o, 1, 500, 1, 3, false) == 3 * OVER + GAP);
    CHECK(place(&o, 1, 500, 1, 0, false) == 3 * OVER + GAP);
    CHECK(place(&o, 1, 500, 1, 1, false) == 3 * OVER + GAP);
    CHECK(place(&o, 1, 501, 1, 1, false) == OVER + GAP);

    // A frame drawn ahead leaves nothing behind.
    CHECK(place(&o, 1, 777, 2, 2, true) == 2 * OVER + GAP);
    CHECK(place(&o, 1, 501, 1, 1, false) == OVER + GAP);

    // A line its file puts in the picture stays there.
    struct sub_bitmap mid[] = {{100, 990, 600, 38, NULL, 0, 0, 0}};
    struct sub_bitmaps fm = {mid, 1, 1, 0};
    struct sub_hang over = {0.75, 0.02, 2};
    CHECK(hang_under(&o, &fm, NULL, res, &own, &over, false) && mid[0].y == 990);

    // The secondary's own in the picture: room for one line, as without it.
    struct sub_bitmap one[] = {{100, TOP + 8, 640, 38, NULL, 0, 0, 0}};
    struct sub_bitmap up[] = {{100, 990, 600, 38, NULL, 0, 0, 0}};
    struct sub_bitmaps f1 = {one, 1, 1, 0}, su = {up, 1, 1, 0};
    over.lines = 1;
    CHECK(hang_under(&o, &f1, &su, res, &own, &over, false) && one[0].y == TOP + 8 + OVER + GAP);

    // Never off the screen: as far as it goes, and it says so.
    struct sub_bitmap low[] = {{100, 1900, 600, 60, NULL, 0, 0, 0}};
    struct sub_bitmaps fl = {low, 1, 1, 0};
    over = (struct sub_hang){0.94, 0.02, 3};
    CHECK(!hang_under(&o, &fl, NULL, res, &own, &over, false) && low[0].y == 1940);
    puts("hanging subtitles: ok");
    return 0;
}
