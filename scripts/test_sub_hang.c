// See test_sub_hang.sh.
#include <limits.h>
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
struct osd_object { int vo_change_id, hang_shift, hang_lines; struct mp_rect hang_box; double hang_start; };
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

// sd_ass.c's part, with the test as the meter's thread.
#define MP_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define MP_TARRAY_APPEND(ctx, a, n, v) \
    ((a) = realloc(a, ((n) + 1) * sizeof(*(a))), (a)[(n)++] = (v))
#define talloc_free free
#define mp_mutex_lock(m) ((void)(m))
#define mp_mutex_unlock(m) ((void)(m))
#define mp_cond_signal(c) ((void)(c))
typedef int mp_thread, mp_mutex, mp_cond;
typedef struct ass_library ASS_Library;
typedef struct ass_renderer ASS_Renderer;
typedef struct {
    long long Start, Duration;
    int ReadOrder, Layer, Style, MarginL, MarginR, MarginV;
    char *Text;
} ASS_Event;
typedef struct { int n_events, default_style; ASS_Event *events; } ASS_Track;
typedef struct ass_image {
    int w, h, stride;
    unsigned char *bitmap;
    int dst_x, dst_y;
    struct ass_image *next;
} ASS_Image;
struct osd_style_opts { int unused; };
enum { ASS_STYLE_OVERRIDE_STRIP = 9 };
struct hang_meter;
struct sd_ass_priv { ASS_Track *ass_track; struct hang_meter *meter; int config; };
struct sd {
    struct sd_ass_priv *priv;
    int order;
    struct { bool ass_enabled; } *opts;
    struct { int ass_style_override[2]; } *shared_opts;
};
#include "meter.h"

static int meters; // made
static struct hang_meter *hang_meter_create(struct sd *sd)
{
    (void)sd;
    meters++;
    struct hang_meter *m = calloc(1, sizeof(*m));
    m->track = calloc(1, sizeof(*m->track));
    return m;
}

static bool hang_meter_configure(struct sd *sd, struct hang_meter *m)
{
    struct sd_ass_priv *ctx = sd->priv;
    if (m->config != ctx->config)
        m->num_seen = m->next_seen = 0;
    m->config = ctx->config;
    return true;
}

static int ass_alloc_event(ASS_Track *t)
{
    ASS_Event none = {0};
    MP_TARRAY_APPEND(NULL, t->events, t->n_events, none);
    return t->n_events - 1;
}

static void ass_flush_events(ASS_Track *t)
{
    for (int n = 0; n < t->n_events; n++)
        free(t->events[n].Text);
    t->n_events = 0;
}

static void fill_plaintext(struct sd *sd, ASS_Track *track, double pts)
{
    (void)sd; (void)track; (void)pts;
    abort();
}

#include "hang.inc"

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

// A phone held upright, 1080 pixels wide: the text hangs at 1500; a line of
// the primary's is 50 pixels, of the secondary's 40.
static const struct mp_osd_res res = {1080, 2000};
static const struct sub_hang own = {0.75, 0.025, 1};
enum { TOP = 1500, OWN = 50, OVER = 40, GAP = 6 };

static double line_start; // when the primary's line began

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
    CHECK(hang_under(o, &first, drawn ? &second : NULL, res, &own, &over, line_start, prefetch));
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

// The meter's thread: libass wraps after 20 letters here.
static int texts; // laid out so far
static bool lay_out(struct hang_meter *m)
{
    if (!m->busy)
        return false;
    int lines = 0;
    for (int n = 0; n < m->track->n_events; n++) {
        const char *p = m->track->events[n].Text;
        while (*p) {
            const char *e = strstr(p, "\\N");
            size_t len = e ? (size_t)(e - p) : strlen(p);
            lines += MPMAX((len + 19) / 20, 1);
            p += len + (e ? 2 : 0);
        }
    }
    m->seen[m->next_seen].key = m->key;
    m->seen[m->next_seen].lines = lines;
    m->next_seen = (m->next_seen + 1) % MP_ARRAY_SIZE(m->seen);
    m->num_seen = MPMIN(m->num_seen + 1, (int)MP_ARRAY_SIZE(m->seen));
    m->busy = false;
    texts++;
    return true;
}

static void add(ASS_Track *t, long long start, long long end, const char *text)
{
    int at = ass_alloc_event(t);
    ASS_Event *e = &t->events[at];
    e->Start = start;
    e->Duration = end - start;
    e->Text = strdup(text);
}

#define LONG "twenty-five letters of it" // two lines

static void test_ahead(void)
{
    ASS_Track track = {0};
    struct sd_ass_priv ctx = {.ass_track = &track};
    struct sd sd = {.priv = &ctx, .order = 1};
    sd.opts = calloc(1, sizeof(*sd.opts));
    sd.opts->ass_enabled = true;
    sd.shared_opts = calloc(1, sizeof(*sd.shared_opts));
#define FRAMES(a, b) do { hung_lines(&sd, a, b); } while (lay_out(ctx.meter))

    // Two lines are seen for what they are long before the primary's comes,
    // and none of a frame's time goes into it.
    add(&track, 5000, 7000, "one");
    add(&track, 9000, 9900, LONG);
    add(&track, 40000, 41000, LONG LONG);
    CHECK(hung_lines(&sd, 100, 100) == 0 && ctx.meter->busy && !texts);
    CHECK(hung_lines(&sd, 100, 100) == 0 && !texts); // still at it: no waiting
    FRAMES(100, 100);
    CHECK(texts == 2); // the last is too far away yet
    CHECK(hung_lines(&sd, 8000, 9500) == 2);
    CHECK(hung_lines(&sd, 5000, 9100) == 2);
    CHECK(hung_lines(&sd, 5000, 9000) == 1);
    CHECK(hung_lines(&sd, 8000, 8500) == 0);

    // A delay or a speed moves the primary's time on the secondary's: what is
    // on there counts, whichever that is now.
    CHECK(hung_lines(&sd, 9100, 9200) == 2);
    CHECK(hung_lines(&sd, 6000, 9001) == 2);

    // Back again, the lines read anew: known by what they say.
    ass_flush_events(&track);
    CHECK(hung_lines(&sd, 8000, 9500) == 0);
    add(&track, 9000, 9900, LONG);
    CHECK(hung_lines(&sd, 8000, 9500) == 2);
    int before = texts;
    FRAMES(8000, 9500);
    CHECK(texts == before);

    // A line that starts with it but comes later: room for both at once, and
    // as soon as they are laid out for its second line too.
    add(&track, 9000, 9900, "and " LONG);
    CHECK(hung_lines(&sd, 8000, 9500) == 2);
    FRAMES(8000, 9500);
    CHECK(hung_lines(&sd, 8000, 9500) == 4);
    // One over the end of another counts with it, not alone.
    add(&track, 9500, 9800, "three\\Nlines\\Nmore");
    CHECK(hung_lines(&sd, 8000, 9600) == 5); // as written so far: 1 + 1 + 3
    FRAMES(8000, 9600);
    CHECK(hung_lines(&sd, 8000, 9600) == 7);
    // Another text at the same time (its event was replaced).
    free(track.events[0].Text);
    track.events[0].Text = strdup(LONG " and then " LONG);
    FRAMES(8000, 9600);
    CHECK(hung_lines(&sd, 8000, 9600) == 8);

    // Another size: nothing from before it counts.
    ctx.config++;
    CHECK(hung_lines(&sd, 8000, 9400) == 2);
    FRAMES(8000, 9400);
    CHECK(hung_lines(&sd, 8000, 9400) == 5);

    // More texts than it keeps.
    ass_flush_events(&track);
    for (int n = 0; n < 200; n++) {
        char text[64];
        snprintf(text, sizeof(text), "%s %d", LONG, n);
        add(&track, n * 1000, n * 1000 + 900, text);
    }
    for (int n = 0; n < 200; n++) {
        FRAMES(n * 1000, n * 1000 + 950);
        CHECK(hung_lines(&sd, n * 1000, n * 1000 + 950) == 2);
    }

    // A script with a thousand at once costs a frame little, and still counts.
    ass_flush_events(&track);
    for (int n = 0; n < 4000; n++)
        add(&track, 1000 + n % 7, 9000, n % 2 ? "sign" : LONG);
    CHECK(hung_lines(&sd, 1000, 1100) == 128);
    while (lay_out(ctx.meter)) {}
    CHECK(hung_lines(&sd, 1000, 1100) >= 128);
    ass_flush_events(&track);
    add(&track, 3000, 3900, LONG);

    // The primary's own lines are never laid out ahead.
    struct sd_ass_priv first = {.ass_track = &track};
    sd.priv = &first;
    sd.order = 0;
    CHECK(hung_lines(&sd, 3000, 3000) == 1 && !first.meter && meters == 1);

    // (Linux's sanitizer looks for what is left.)
    ass_flush_events(&track);
    free(track.events);
    ass_flush_events(ctx.meter->track);
    free(ctx.meter->track->events);
    free(ctx.meter->track);
    free(ctx.meter);
    free(sd.opts);
    free(sd.shared_opts);
}

// What the meter's own layout measures: rows of ink, in libass' whole tiles.
static void test_rows(void)
{
    static unsigned char ink[160 * 64];
    ASS_Image low = {40, 160, 64, ink, 0, 1500, NULL}, up = low;
    // Two lines of 45 with their foot at 1587, whatever the tile adds below.
    memset(ink, 0, sizeof(ink));
    memset(ink + 86 * 64, 255, 40);
    for (int h = 87; h <= 160; h++) {
        low.h = h;
        CHECK(hang_rows(&low, 1500, 45) == 2);
    }
    // One dot at either end of a row is ink; what is past its width is not.
    ink[120 * 64 + 40] = 255;
    CHECK(hang_rows(&low, 1500, 45) == 2);
    ink[120 * 64 + 39] = 1;
    CHECK(hang_rows(&low, 1500, 45) == 3);
    ink[120 * 64 + 39] = 0, ink[120 * 64] = 1;
    CHECK(hang_rows(&low, 1500, 45) == 3);
    // Nothing drawn, and what its file puts in the picture: no lines.
    up.dst_y = 900;
    CHECK(hang_rows(&up, 1500, 45) == 0 && hang_rows(NULL, 1500, 45) == 0);
    memset(ink, 0, sizeof(ink));
    CHECK(hang_rows(&low, 1500, 45) == 0);
    low.w = 1, ink[30 * 64] = 9;
    CHECK(hang_rows(&low, 1500, 45) == 1);
}

int main(void)
{
    test_ahead();
    test_rows();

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

    // The same words again later, of the same shape: their own room.
    CHECK(place(&o, 1, 500, 1, 3, false) == 3 * OVER + GAP);
    line_start = 9;
    CHECK(place(&o, 1, 500, 1, 1, false) == OVER + GAP);

    // A frame drawn ahead leaves nothing behind.
    CHECK(place(&o, 1, 777, 2, 2, true) == 2 * OVER + GAP);
    CHECK(place(&o, 1, 501, 1, 1, false) == OVER + GAP);

    // A line its file puts in the picture stays there.
    struct sub_bitmap mid[] = {{100, 990, 600, 38, NULL, 0, 0, 0}};
    struct sub_bitmaps fm = {mid, 1, 1, 0};
    struct sub_hang over = {0.75, 0.02, 2};
    CHECK(hang_under(&o, &fm, NULL, res, &own, &over, 1, false) && mid[0].y == 990);

    // The secondary's own in the picture: room for one line, as without it.
    struct sub_bitmap one[] = {{100, TOP + 8, 640, 38, NULL, 0, 0, 0}};
    struct sub_bitmap up[] = {{100, 990, 600, 38, NULL, 0, 0, 0}};
    struct sub_bitmaps f1 = {one, 1, 1, 0}, su = {up, 1, 1, 0};
    over.lines = 1;
    CHECK(hang_under(&o, &f1, &su, res, &own, &over, 1, false) && one[0].y == TOP + 8 + OVER + GAP);

    // Never off the screen: as far as it goes, and it says so.
    struct sub_bitmap low[] = {{100, 1900, 600, 60, NULL, 0, 0, 0}};
    struct sub_bitmaps fl = {low, 1, 1, 0};
    over = (struct sub_hang){0.94, 0.02, 3};
    CHECK(!hang_under(&o, &fl, NULL, res, &own, &over, 1, false) && low[0].y == 1940);
    puts("hanging subtitles: ok");
    return 0;
}
