// Behavioral regression for what the libass series' static-event layout cache
// and tag-flags memo are keyed on. A frame drawn by a renderer that has seen
// the event before must be the frame a fresh renderer draws from the same
// track, after:
//   - the event's Text is rewritten in place (same pointer, same length),
//   - its Style, MarginL/R/V or Effect change,
//   - a style it uses is edited in place,
// and an event whose \t only the real parse sees (a drawing ends at the
// next '{' even after a backslash, where the tag scan reads an escape) must
// not be frozen at the frame its layout was first cached on.
#include "libass/ass.h"
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static const char header[] =
    "[Script Info]\nScriptType: v4.00+\nPlayResX: 640\nPlayResY: 360\n\n"
    "[V4+ Styles]\n"
    "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
    "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
    "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
    "Style: Default,Sans,%d,&H00FFFFFF,&H000000FF,&H00000000,&H80000000,0,0,0,0,100,100,0,0,1,2,1,2,10,10,10,1\n"
    "Style: Top,Sans,30,&H0000FFFF,&H000000FF,&H00000000,&H80000000,0,0,0,0,100,100,0,0,1,2,1,8,10,10,10,1\n\n"
    "[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";

typedef struct {
    int font_size;              // the Default style's
    const char *style;
    int margin_l, margin_r, margin_v;
    const char *effect;
    const char *text;
} Cue;

static void quiet(int level, const char *fmt, va_list args, void *data)
{
    (void)level; (void)fmt; (void)args; (void)data;
}

static uint64_t frame_hash(const ASS_Image *img)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (; img; img = img->next) {
        uint32_t fields[] = {
            img->w, img->h, img->color, img->dst_x, img->dst_y,
        };
        for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
            for (int shift = 0; shift < 32; shift += 8) {
                hash ^= (fields[i] >> shift) & 255;
                hash *= UINT64_C(1099511628211);
            }
        }
        for (int y = 0; y < img->h; y++) {
            for (int x = 0; x < img->w; x++) {
                hash ^= img->bitmap[(size_t)y * img->stride + x];
                hash *= UINT64_C(1099511628211);
            }
        }
    }
    return hash;
}

static ASS_Renderer *new_renderer(ASS_Library *lib)
{
    ASS_Renderer *r = ass_renderer_init(lib);
    ass_set_threads(r, 2);
    ass_set_frame_size(r, 1280, 720);
    ass_set_fonts(r, NULL, "sans-serif", ASS_FONTPROVIDER_AUTODETECT, NULL, 1);
    return r;
}

static ASS_Track *new_track(ASS_Library *lib, const Cue *cue)
{
    char script[4096];
    int n = snprintf(script, sizeof(script), header, cue->font_size);
    n += snprintf(script + n, sizeof(script) - n,
                  "Dialogue: 0,0:00:00.00,0:00:10.00,%s,,%d,%d,%d,%s,%s\n",
                  cue->style, cue->margin_l, cue->margin_r, cue->margin_v,
                  cue->effect, cue->text);
    return ass_read_memory(lib, script, n, NULL);
}

// What a renderer that never saw the track draws at `now`.
static uint64_t fresh_hash(ASS_Library *lib, const Cue *cue, long long now)
{
    ASS_Renderer *r = new_renderer(lib);
    ASS_Track *t = new_track(lib, cue);
    uint64_t hash = t ? frame_hash(ass_render_frame(r, t, now, NULL)) : 0;
    if (t)
        ass_free_track(t);
    ass_renderer_done(r);
    return hash;
}

static long long now = 1000;

// libass puts a built-in style of its own first, so look styles up by name.
static int style_index(ASS_Track *t, const char *name)
{
    for (int i = t->n_styles - 1; i >= 0; i--)
        if (!strcmp(t->styles[i].Name, name))
            return i;
    return -1;
}

// Draw the live track twice (the second time from whatever the first cached)
// and compare both with a fresh renderer's frame of `cue`.
static int expect(ASS_Library *lib, ASS_Renderer *r, ASS_Track *t,
                  const Cue *cue, uint64_t before, const char *label)
{
    uint64_t want = fresh_hash(lib, cue, now);
    int failed = 0;
    if (want == before) {
        fprintf(stderr, "FAIL: %s: the edit draws nothing different\n", label);
        failed = 1;
    }
    for (int i = 0; i < 2; i++, now += 40) {
        if (i)
            want = fresh_hash(lib, cue, now);   // a banner moves
        uint64_t got = frame_hash(ass_render_frame(r, t, now, NULL));
        if (got != want) {
            fprintf(stderr, "FAIL: %s: render %d differs from a fresh renderer's\n",
                    label, i);
            failed = 1;
        }
    }
    printf("%s: %s\n", label, failed ? "stale" : "redrawn");
    return failed;
}

static int test_event_edits(ASS_Library *lib)
{
    Cue cue = {
        .font_size = 40, .style = "Default", .effect = "",
        // \org turns collision handling off for the event (VSFilter's rule),
        // which otherwise keeps a line where it first stood when its MarginV
        // changes, in stock libass too: that memory is not the layout cache's.
        .text = "{\\org(0,0)}Hello there, layout cache",
    };
    ASS_Renderer *r = new_renderer(lib);
    ASS_Track *t = new_track(lib, &cue);
    if (!t) {
        fprintf(stderr, "FAIL: the script did not parse\n");
        return 1;
    }
    ASS_Event *ev = &t->events[0];
    int failed = 0;

    uint64_t prev = 0;
    for (int i = 0; i < 2; i++, now += 40)
        prev = frame_hash(ass_render_frame(r, t, now, NULL));
    if (prev != fresh_hash(lib, &cue, now)) {
        fprintf(stderr, "FAIL: the unedited event differs from a fresh renderer's\n");
        failed = 1;
    }
    if (!ass_render_frame(r, t, now, NULL)) {
        fprintf(stderr, "FAIL: no images; are fonts available?\n");
        failed = 1;
    }

    // In place: same pointer, same length, other bytes.
    char *text = strstr(ev->Text, "Hello");
    memcpy(text, "Jello where", 11);
    cue.text = "{\\org(0,0)}Jello where, layout cache";
    failed |= expect(lib, r, t, &cue, prev, "text rewritten in place");
    prev = fresh_hash(lib, &cue, now);

    int top = style_index(t, "Top"), def = style_index(t, "Default");
    if (top < 0 || def < 0 || ev->Style != def) {
        fprintf(stderr, "FAIL: the script's styles are not where the test expects\n");
        return 1;
    }
    ev->Style = top;
    cue.style = "Top";
    failed |= expect(lib, r, t, &cue, prev, "style index");
    prev = fresh_hash(lib, &cue, now);
    ev->Style = def;
    cue.style = "Default";
    failed |= expect(lib, r, t, &cue, prev, "style index back");
    prev = fresh_hash(lib, &cue, now);

    ev->MarginV = 80;
    cue.margin_v = 80;
    failed |= expect(lib, r, t, &cue, prev, "MarginV");
    prev = fresh_hash(lib, &cue, now);

    ev->MarginL = 300;
    cue.margin_l = 300;
    failed |= expect(lib, r, t, &cue, prev, "MarginL");
    prev = fresh_hash(lib, &cue, now);

    ev->MarginR = 300;
    cue.margin_r = 300;
    failed |= expect(lib, r, t, &cue, prev, "MarginR");
    prev = fresh_hash(lib, &cue, now);

    // A banner scrolls with time; the cached static layout must not stand in.
    free(ev->Effect);
    ev->Effect = strdup("Banner;5");
    cue.effect = "Banner;5";
    failed |= expect(lib, r, t, &cue, prev, "Effect");
    free(ev->Effect);
    ev->Effect = strdup("");
    cue.effect = "";
    failed |= expect(lib, r, t, &cue, fresh_hash(lib, &(Cue){
            .font_size = 40, .style = "Default", .margin_l = 300, .margin_r = 300,
            .margin_v = 80, .effect = "Banner;5", .text = cue.text }, now),
        "Effect cleared");
    prev = fresh_hash(lib, &cue, now);

    // The style itself, edited in place.
    t->styles[def].FontSize = 60;
    cue.font_size = 60;
    failed |= expect(lib, r, t, &cue, prev, "style edited in place");

    ass_free_track(t);
    ass_renderer_done(r);
    return failed;
}

static int test_drawing_transform(ASS_Library *lib)
{
    // The first drawing ends at the '{' its trailing backslash precedes; the
    // block is a tag block to the parser, so the second drawing fades from
    // white to red over the first second.
    Cue cue = {
        .font_size = 40, .style = "Default", .effect = "",
        .text = "{\\an7\\pos(100,100)\\p1}m 0 0 l 10 0 10 10 0 10 \\"
                "{\\t(0,1000,\\c&H0000FF&)}m 20 0 l 120 0 120 100 20 100",
    };
    ASS_Renderer *r = new_renderer(lib);
    ASS_Track *t = new_track(lib, &cue);
    if (!t) {
        fprintf(stderr, "FAIL: the drawing script did not parse\n");
        return 1;
    }
    int failed = 0;
    // Two frames to settle a cached layout, if one is (wrongly) made.
    uint64_t start = frame_hash(ass_render_frame(r, t, 0, NULL));
    ass_render_frame(r, t, 40, NULL);
    for (long long at = 250; at <= 1000; at += 250) {
        uint64_t got = frame_hash(ass_render_frame(r, t, at, NULL));
        uint64_t want = fresh_hash(lib, &cue, at);
        if (got != want || got == start) {
            fprintf(stderr, "FAIL: \\t after an escaped-looking brace in a drawing: "
                    "frame at %lld ms is %s\n", at,
                    got == start ? "the first frame's" : "not a fresh renderer's");
            failed = 1;
        }
    }
    printf("\\t in a drawing: %s\n", failed ? "frozen" : "animated");
    ass_free_track(t);
    ass_renderer_done(r);
    return failed;
}

int main(void)
{
    ASS_Library *lib = ass_library_init();
    ass_set_message_cb(lib, quiet, NULL);
    int failed = test_event_edits(lib);
    failed |= test_drawing_transform(lib);
    ass_library_done(lib);
    if (failed)
        return 1;
    printf("PASS: edited events, edited styles and a drawing's \\t are drawn as a fresh renderer draws them\n");
    return 0;
}
