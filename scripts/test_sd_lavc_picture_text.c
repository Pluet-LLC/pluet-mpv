// Behavioral regression for mpv patch 0321 (picture subtitles shown as
// text), extracted by test_sd_lavc_picture_text.sh from sub/sd_lavc.c:
// decode(), clear_sub(), alloc_sub(), text_forget(), text_set(),
// hash_pixels(), picture_ready(), read_pictures(), picture_codec() and
// control(), with the real struct sub and struct sd_lavc_priv and mpv's own
// talloc. libavcodec, the bitmap reader and the text renderer are stand-ins.
//
// decode() runs on the playloop with dec_sub's lock held; get_bitmaps (which
// calls read_pictures first) runs with the lock released, on the thread that
// draws. The app's function used to be called, and every picture hashed
// whole, from decode(), and the function and its context were copied out of
// the options once, when the track started: after the app cleared or
// replaced them (freeing its context) the old pair was still called.
//
// What must hold:
//   - decode() neither calls the app's function nor hashes the picture;
//   - read_pictures() hands each decoded picture over exactly once, oldest
//     first, never while the stand-in lock is held, with the text the
//     function returns at once;
//   - a Blu-ray acquisition point (the same picture again, starting where
//     the one before ends) takes the text of the one before without asking;
//   - the function and context are the options' at the time of the call:
//     after the options change, the old function is never called again, and
//     with no function nothing is called;
//   - a function given after the track started (an option change) gets the
//     text renderer it needs;
//   - sub-picture-text (SD_CTRL_PICTURE_TEXT) finds a picture by the hash
//     read_pictures gave it.
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include "mpv_talloc.h"

static int failures;
static const char *scenario = "";
#define CHECK(cond, ...) \
    do { \
        if (!(cond)) { \
            printf("FAIL: %s: ", scenario); \
            printf(__VA_ARGS__); \
            printf("\n"); \
            failures++; \
        } \
    } while (0)

// ---- stand-ins for what the extracted functions reach -------------------

#define MP_NOPTS_VALUE (-0x1p+63)
#define MPMIN(a, b) ((a) > (b) ? (b) : (a))
#define MPMAX(a, b) ((a) > (b) ? (a) : (b))
static void log_sink(const char *fmt, ...) { (void)fmt; }
#define MP_WARN(ctx, ...) ((void)(ctx), log_sink(__VA_ARGS__))
#define MP_VERBOSE(ctx, ...) ((void)(ctx), log_sink(__VA_ARGS__))

#define CONTROL_OK 1
#define CONTROL_UNKNOWN -1
enum sd_ctrl {
    SD_CTRL_SUB_STEP,
    SD_CTRL_SET_VIDEO_PARAMS,
    SD_CTRL_SET_ANIMATED_CHECK,
    SD_CTRL_SET_VIDEO_DEF_FPS,
    SD_CTRL_UPDATE_OPTS,
    SD_CTRL_RESET_SOFT,
    SD_CTRL_APPLY_DVDNAV,
    SD_CTRL_PICTURE_TEXT,
};
struct sd_picture_text {
    double pts;
    uint64_t hash;
    const char *text;
};

// libavcodec
enum AVCodecID {
    AV_CODEC_ID_NONE,
    AV_CODEC_ID_DVD_SUBTITLE,
    AV_CODEC_ID_HDMV_PGS_SUBTITLE,
    AV_CODEC_ID_DVB_TELETEXT,
};
#define AV_NOPTS_VALUE ((int64_t)UINT64_C(0x8000000000000000))
#define AV_TIME_BASE 1000000
#define AV_OPT_SEARCH_CHILDREN 1
typedef struct AVRational { int num, den; } AVRational;
typedef struct AVPacket { int dummy; } AVPacket;
typedef struct AVCodecContext {
    enum AVCodecID codec_id;
    int width, height;
} AVCodecContext;
typedef struct AVSubtitle {
    uint32_t start_display_time, end_display_time;
    unsigned num_rects;
    int64_t pts;
    int color;   // the stand-in picture: its rectangle's colour
    int x, y;    // and its place on the canvas
} AVSubtitle;
static void avsubtitle_free(AVSubtitle *sub) { (void)sub; }
static int av_opt_set(void *o, const char *n, const char *v, int f) { return 0; }

// The next subtitle avcodec_decode_subtitle2 gives.
static AVSubtitle next_sub;
static int avcodec_decode_subtitle2(AVCodecContext *c, AVSubtitle *sub,
                                    int *got, const AVPacket *pkt)
{
    *sub = next_sub;
    *got = 1;
    return 0;
}

struct demux_packet {
    double pts;
    double sub_duration;
};
static void mp_set_av_packet(AVPacket *dst, struct demux_packet *mpkt,
                             AVRational *tb) {}
struct mp_codec_params { int dummy; };
static void mp_codec_info_from_av(const AVCodecContext *c,
                                  struct mp_codec_params *p) {}

struct sub_bitmap {
    void *bitmap;
    int stride;
    int w, h;
    int x, y;
};
struct mp_image { int dummy; };
struct mp_image_params { int w, h; };
struct bitmap_packer { int dummy; };
struct mp_dvdnav_highlight { int dummy; };
struct stream_nav_state {
    bool menu_active;
    uint32_t change_id;
    struct mp_dvdnav_highlight hl;
};

struct mp_subtitle_opts {
    int teletext_page;
    bool sub_fix_timing;
    double sub_fix_timing_threshold;
    int64_t sub_picture_text_cb;
    int64_t sub_picture_text_ctx;
};

struct sd;
struct sd_functions {
    int (*control)(struct sd *sd, enum sd_ctrl cmd, void *arg);
};
struct sd {
    struct mp_subtitle_opts *opts;
    const struct sd_functions *driver;
    void *priv;
    const char *lang;
};

// The text renderer: counts what it is told.
static int text_controls;
static int text_sd_control(struct sd *sd, enum sd_ctrl cmd, void *arg)
{
    text_controls++;
    return CONTROL_OK;
}
static const struct sd_functions text_driver = {.control = text_sd_control};

// dec_sub's lock, as the stand-in for where each call runs: decode() runs
// with it held (the playloop), read_pictures() without (the render).
static bool lock_held;

#include "sd_lavc_types.inc"

// The bitmap reader: one 4x2 rectangle of the picture's colour.
static void read_sub_bitmaps(struct sd *sd, struct sub *sub)
{
    struct sd_lavc_priv *priv = sd->priv;
    sub->count = sub->avsub.num_rects ? 1 : 0;
    if (!sub->count)
        return;
    MP_TARRAY_GROW(priv, sub->inbitmaps, 0);
    uint32_t *px = talloc_array(priv, uint32_t, 8);
    for (int n = 0; n < 8; n++)
        px[n] = sub->avsub.color;
    sub->inbitmaps[0] = (struct sub_bitmap){
        .bitmap = px, .stride = 16, .w = 4, .h = 2,
        .x = sub->avsub.x, .y = sub->avsub.y,
    };
    sub->src_w = 1920;
    sub->src_h = 1080;
}

static int text_inits;
static void init_text(struct sd *sd)
{
    struct sd_lavc_priv *priv = sd->priv;
    struct sd *t = talloc_zero(priv, struct sd);
    t->driver = &text_driver;
    priv->text_sd = t;
    priv->queue_len = QUEUE_TEXT;
    text_inits++;
}
static void rerender_queued_subs(struct sd *sd) {}
static double step_sub(struct sd *sd, double now, int movement) { return now; }

#include "sd_lavc_text.inc"

// ---- the app's functions --------------------------------------------------

struct app {
    int calls;
    double pts[32];
    uint64_t hash[32];
    const char *reply;   // text it knows at once, or NULL
    bool freed;          // the app let it go (cleared the option)
};

static int app_fn(void *ctx, double pts, uint64_t hash, const char *lang,
                  const char *codec, int canvas_w, int canvas_h,
                  int x, int y, int w, int h, int stride,
                  const uint8_t *bgra, char *text, int text_size)
{
    struct app *app = ctx;
    CHECK(!lock_held, "the app's function ran under dec_sub's lock");
    CHECK(!app->freed, "a function the app cleared was called (pts %g)", pts);
    CHECK(w == 4 && h == 2 && stride == 16, "picture %dx%d stride %d", w, h, stride);
    if (app->calls < 32) {
        app->pts[app->calls] = pts;
        app->hash[app->calls] = hash;
    }
    app->calls++;
    if (!app->reply)
        return 0;
    snprintf(text, text_size, "%s", app->reply);
    return 1;
}

// A second function, to see which one is called.
static int app_fn2(void *ctx, double pts, uint64_t hash, const char *lang,
                   const char *codec, int canvas_w, int canvas_h,
                   int x, int y, int w, int h, int stride,
                   const uint8_t *bgra, char *text, int text_size)
{
    return app_fn(ctx, pts, hash, lang, codec, canvas_w, canvas_h, x, y, w, h,
                  stride, bgra, text, text_size);
}

static void set_fn(struct mp_subtitle_opts *opts, void *fn, struct app *app)
{
    opts->sub_picture_text_cb = (int64_t)(intptr_t)fn;
    opts->sub_picture_text_ctx = (int64_t)(intptr_t)app;
}

// ---- driving ----------------------------------------------------------------

struct track {
    struct sd sd;
    struct sd_lavc_priv *priv;
    struct mp_subtitle_opts opts;
};

static void track_open(struct track *t, void *fn, struct app *app)
{
    *t = (struct track){0};
    t->priv = talloc_zero(NULL, struct sd_lavc_priv);
    t->priv->avctx = talloc_zero(t->priv, AVCodecContext);
    t->priv->avctx->codec_id = AV_CODEC_ID_HDMV_PGS_SUBTITLE;
    t->priv->avctx->width = 1920;
    t->priv->avctx->height = 1080;
    t->priv->avpkt = talloc_zero(t->priv, AVPacket);
    t->priv->codec = talloc_zero(t->priv, struct mp_codec_params);
    t->priv->queue_len = QUEUE_PLAIN;
    for (int n = 0; n < MAX_QUEUE; n++)
        clear_sub(&t->priv->subs[n]);
    if (fn)
        set_fn(&t->opts, fn, app);
    t->sd = (struct sd){.opts = &t->opts, .priv = t->priv, .lang = "eng"};
    // What init() does: the text renderer when the app gave a function.
    if (t->opts.sub_picture_text_cb && picture_codec(t->priv->avctx->codec_id))
        init_text(&t->sd);
}

static void track_close(struct track *t)
{
    for (int n = 0; n < MAX_QUEUE; n++)
        clear_sub(&t->priv->subs[n]);
    talloc_free(t->priv);
}

// A display set at start (seconds), shown until the next one.
static void feed(struct track *t, double start, int color, int y)
{
    next_sub = (AVSubtitle){
        .pts = (int64_t)(start * AV_TIME_BASE),
        .num_rects = 1,
        .color = color,
        .x = 800, .y = y,
    };
    struct demux_packet pkt = {.pts = start};
    lock_held = true;
    decode(&t->sd, &pkt);
    lock_held = false;
}

static void render(struct track *t)
{
    read_pictures(&t->sd);
}

static struct sub *find(struct track *t, double pts)
{
    for (int n = 0; n < MAX_QUEUE; n++) {
        struct sub *s = &t->priv->subs[n];
        if (s->valid && s->pts == pts)
            return s;
    }
    return NULL;
}

int main(void)
{
    struct track t;

    {
        scenario = "decode only queues; the render hands each picture once";
        struct app app = {0};
        track_open(&t, app_fn, &app);
        feed(&t, 1.0, 0xff111111, 900);
        feed(&t, 2.0, 0xff222222, 900);
        feed(&t, 3.0, 0xff333333, 900);
        CHECK(app.calls == 0, "decode() called the app's function %d times", app.calls);
        for (int n = 0; n < MAX_QUEUE; n++) {
            CHECK(!t.priv->subs[n].hash, "decode() hashed a picture (slot %d)", n);
            CHECK(!t.priv->subs[n].read, "decode() marked a picture read (slot %d)", n);
        }
        render(&t);
        CHECK(app.calls == 3, "%d calls, want 3", app.calls);
        CHECK(app.pts[0] == 1.0 && app.pts[1] == 2.0 && app.pts[2] == 3.0,
              "not oldest first: %g %g %g", app.pts[0], app.pts[1], app.pts[2]);
        CHECK(find(&t, 1.0) && find(&t, 1.0)->hash == app.hash[0], "hash not kept");
        render(&t);
        CHECK(app.calls == 3, "a second render asked again (%d calls)", app.calls);
        feed(&t, 4.0, 0xff444444, 900);
        CHECK(app.calls == 3, "decode() called the app's function");
        render(&t);
        CHECK(app.calls == 4 && app.pts[3] == 4.0, "the new picture was not handed over");
        track_close(&t);
    }

    {
        scenario = "text known at once";
        struct app app = {.reply = "\nHello\n"};
        track_open(&t, app_fn, &app);
        feed(&t, 1.0, 0xff111111, 100);
        render(&t);
        struct sub *s = find(&t, 1.0);
        CHECK(s && s->text && !strcmp(s->text, "Hello"), "text %s",
              s && s->text ? s->text : "(none)");
        CHECK(s && s->top, "a picture in the top half is not marked top");
        track_close(&t);
    }

    {
        scenario = "an acquisition point keeps the text without asking";
        struct app app = {.reply = "Same line"};
        track_open(&t, app_fn, &app);
        feed(&t, 1.0, 0xff555555, 900);
        feed(&t, 2.0, 0xff555555, 900);   // the same picture, from where it ended
        render(&t);
        CHECK(app.calls == 1, "%d calls, want 1", app.calls);
        struct sub *s = find(&t, 2.0);
        CHECK(s && s->text && !strcmp(s->text, "Same line"), "the repeat has no text");
        track_close(&t);
    }

    {
        scenario = "a cleared function is never called again";
        struct app app = {0};
        track_open(&t, app_fn, &app);
        feed(&t, 1.0, 0xff111111, 900);
        render(&t);
        CHECK(app.calls == 1, "%d calls, want 1", app.calls);
        // The app clears the option and frees its context.
        t.opts.sub_picture_text_cb = 0;
        t.opts.sub_picture_text_ctx = 0;
        uint64_t flags = 0;
        control(&t.sd, SD_CTRL_UPDATE_OPTS, &flags);
        app.freed = true;
        feed(&t, 2.0, 0xff222222, 900);
        feed(&t, 3.0, 0xff333333, 900);
        render(&t);
        CHECK(app.calls == 1, "%d calls after the function was cleared", app.calls);
        track_close(&t);
    }

    {
        scenario = "a replaced function and context are the ones called";
        struct app old_app = {0}, new_app = {0};
        track_open(&t, app_fn, &old_app);
        feed(&t, 1.0, 0xff111111, 900);
        render(&t);
        set_fn(&t.opts, app_fn2, &new_app);
        uint64_t flags = 0;
        control(&t.sd, SD_CTRL_UPDATE_OPTS, &flags);
        old_app.freed = true;
        feed(&t, 2.0, 0xff222222, 900);
        render(&t);
        CHECK(old_app.calls == 1, "the old function was called %d times", old_app.calls);
        CHECK(new_app.calls == 1, "the new function was called %d times", new_app.calls);
        track_close(&t);
    }

    {
        scenario = "a function given after the track started";
        struct app app = {0};
        text_inits = 0;
        track_open(&t, NULL, NULL);
        CHECK(!t.priv->text_sd && t.priv->queue_len == QUEUE_PLAIN, "text renderer without a function");
        feed(&t, 1.0, 0xff111111, 900);
        render(&t);
        set_fn(&t.opts, app_fn, &app);
        uint64_t flags = 0;
        control(&t.sd, SD_CTRL_UPDATE_OPTS, &flags);
        CHECK(text_inits == 1 && t.priv->text_sd, "no text renderer after the function came");
        control(&t.sd, SD_CTRL_UPDATE_OPTS, &flags);
        CHECK(text_inits == 1, "the text renderer was made again");
        feed(&t, 2.0, 0xff222222, 900);
        render(&t);
        CHECK(app.calls >= 1 && app.pts[app.calls - 1] == 2.0,
              "the picture after the function came was not handed over");
        track_close(&t);
    }

    {
        scenario = "a DVB picture track gets no text renderer";
        struct app app = {0};
        text_inits = 0;
        track_open(&t, NULL, NULL);
        t.priv->avctx->codec_id = AV_CODEC_ID_DVB_TELETEXT;
        set_fn(&t.opts, app_fn, &app);
        uint64_t flags = 0;
        control(&t.sd, SD_CTRL_UPDATE_OPTS, &flags);
        CHECK(text_inits == 0 && !t.priv->text_sd, "text renderer for another codec");
        track_close(&t);
    }

    {
        scenario = "sub-picture-text finds the picture by its hash";
        struct app app = {0};
        track_open(&t, app_fn, &app);
        feed(&t, 1.0, 0xff111111, 900);
        feed(&t, 2.0, 0xff222222, 900);
        render(&t);
        struct sd_picture_text a = {.pts = 2.0, .hash = app.hash[1], .text = "Later"};
        control(&t.sd, SD_CTRL_PICTURE_TEXT, &a);
        struct sub *s1 = find(&t, 1.0), *s2 = find(&t, 2.0);
        CHECK(s2 && s2->text && !strcmp(s2->text, "Later"), "no text for the picture");
        CHECK(s1 && !s1->text, "text went to another picture");
        track_close(&t);
    }

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("sd_lavc picture text: all checks passed\n");
    return 0;
}
