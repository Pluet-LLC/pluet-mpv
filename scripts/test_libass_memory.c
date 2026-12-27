// Memory errors of the pinned libass that upstream fixed after it (libass
// 0019), each made to happen under the address and undefined behaviour
// sanitizers, which end the run. One case per call, named by the argument, as
// the first error ends it. Run scripts/test_libass_memory.sh.
#include "libass/ass.h"
#include <sanitizer/asan_interface.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// libass' allocations (test_libass_alloc.h): the one numbered fail_at fails
// (-1: none).
static long allocs, fail_at = -1;
static int fails(void) { return allocs++ == fail_at; }
void *test_malloc(size_t size)
{
    void *p = fails() ? NULL : malloc(size);
    // (The sanitizer takes no bytes for one.)
    if (p && !size)
        ASAN_POISON_MEMORY_REGION(p, 1);
    return p;
}
void *test_calloc(size_t n, size_t size) { return fails() ? NULL : calloc(n, size); }
void *test_realloc(void *p, size_t size) { return fails() ? NULL : realloc(p, size); }
char *test_strdup(const char *s) { return fails() ? NULL : strdup(s); }
char *test_strndup(const char *s, size_t n) { return fails() ? NULL : strndup(s, n); }

#define HEAD \
    "[Script Info]\nScriptType: v4.00+\nPlayResX: 1280\nPlayResY: 720\nWrapStyle: 2\n\n" \
    "[V4+ Styles]\n" \
    "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, " \
    "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, " \
    "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n" \
    "Style: Default,Sans,24,&H00FFFFFF,&H000000FF,&H00000000,&H00404040,0,0,0,0,100,100,0,0,1,2,0,7,0,0,0,1\n\n" \
    "[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"

static void quiet(int level, const char *fmt, va_list args, void *data)
{
    (void)level; (void)fmt; (void)args; (void)data;
}

static ASS_Library *library(void)
{
    ASS_Library *lib = ass_library_init();
    if (!lib)
        exit(2);
    ass_set_message_cb(lib, quiet, NULL);
    return lib;
}

static ASS_Renderer *renderer(ASS_Library *lib, int provider)
{
    ASS_Renderer *r = ass_renderer_init(lib);
    if (!r)
        exit(2);
    ass_set_frame_size(r, 1280, 720);
    ass_set_fonts(r, NULL, "Sans", provider, NULL, 1);
    return r;
}

// An empty file in another code page: its terminator was written past the end
// of no memory at all.
static void empty_file(void)
{
    ASS_Library *lib = library();
    char nothing[1] = "";
    ASS_Track *track = ass_read_memory(lib, nothing, 0, "ISO-8859-1");
    if (track)
        ass_free_track(track);
    ass_library_done(lib);
}

// Brackets matched, not matched over a long line, and matched again over one
// shorter than that: the array of brackets had stayed at the first size.
static void brackets(void)
{
    ASS_Library *lib = library();
    ASS_Renderer *r = renderer(lib, ASS_FONTPROVIDER_AUTODETECT);
    static char script[65536];
    const struct { int on, words; } frames[] = {{1, 2}, {0, 800}, {1, 700}};
    for (int n = 0; n < 3; n++) {
        strcpy(script, HEAD "Dialogue: 0,0:00:00.00,0:00:10.00,Default,,0,0,0,,");
        for (int i = 0; i < frames[n].words; i++)
            strcat(script, "(\xd7\xa9\xd7\x9c) ");
        strcat(script, "\n");
        ASS_Track *track = ass_read_memory(lib, script, strlen(script), NULL);
        // (-1: a libass built without it, which has no such array.)
        ass_track_set_feature(track, ASS_FEATURE_BIDI_BRACKETS, frames[n].on);
        ass_render_frame(r, track, 1000, NULL);
        ass_free_track(track);
    }
    ass_renderer_done(r);
    ass_library_done(lib);
}

// A drawing's coordinate that becomes the most negative number, whose abs()
// is negative, and passed for one in range.
static void drawing(void)
{
    ASS_Library *lib = library();
    ASS_Renderer *r = renderer(lib, ASS_FONTPROVIDER_AUTODETECT);
    char script[] = HEAD
        "Dialogue: 0,0:00:00.00,0:00:10.00,Default,,0,0,0,,{\\p1\\fscx100\\bord3}"
        "m -33554432 -33554432 l 100 0 100 100 -33554432 100\n"
        "Dialogue: 0,0:00:00.00,0:00:10.00,Default,,0,0,0,,{\\clip(m -33554432 0 l 640 0 640 720 0 -33554432)}"
        "{\\p1}m 0 0 l 100 0 100 100 0 100\n";
    ASS_Track *track = ass_read_memory(lib, script, strlen(script), NULL);
    ass_render_frame(r, track, 1000, NULL);
    ass_free_track(track);
    ass_renderer_done(r);
    ass_library_done(lib);
}

// Numbers from a script past what the arithmetic they go into holds: a font
// weight, a banner's delay, a clip's scale, glyphs far off the screen; and a video
// with no room left.
static void numbers(void)
{
    ASS_Library *lib = library();
    ASS_Renderer *r = renderer(lib, ASS_FONTPROVIDER_AUTODETECT);
    char script[] = HEAD
        "Dialogue: 0,0:00:00.00,0:00:10.00,Default,,0,0,0,,{\\b2147483647}weight{\\b-2147483648} of it\n"
        "Dialogue: 0,0:00:00.00,0:00:10.00,Default,,0,0,0,Banner;2147483647;0;0,banner\n"
        "Dialogue: 0,0:00:00.00,0:00:10.00,Default,,0,0,0,Scroll up;0;700;2147483647,scroll\n"
        "Dialogue: 0,0:00:00.00,0:00:10.00,Default,,0,0,0,,{\\q0\\fsp1e9}a b c d e f g{\\fsp-1e9} h i j k\n"
        "Dialogue: 0,0:00:00.00,0:00:10.00,Default,,0,0,0,,{\\clip(-2147483648,m 0 0 l 90 0 90 90)}clip\n"
        "Dialogue: 0,0:00:00.00,0:00:10.00,Default,,0,0,0,,{\\q0\\fscx1e9\\fay1e6}a b c{\\frz45}d e f\n";
    char *at = strstr(script, "PlayResX: 1280");
    // (The first at the script's own size, the others in a space one wide.)
    for (int y = 720; y > 0; y -= 240) {
        ASS_Track *track = ass_read_memory(lib, script, strlen(script), NULL);
        ass_set_frame_size(r, 1280 * 720 / y, y);
        ass_render_frame(r, track, 1000, NULL);
        ass_free_track(track);
        memcpy(at, "PlayResX: 0001", 14);
    }
    // Margins that leave the video no room, and more than an int holds.
    ass_set_margins(r, 2000, 2000, 2000, 2000);
    ASS_Track *track = ass_read_memory(lib, script, strlen(script), NULL);
    ass_render_frame(r, track, 1000, NULL);
    ass_set_margins(r, -2147483647, -2147483647, -2147483647, -2147483647);
    ass_render_frame(r, track, 1000, NULL);
    ass_free_track(track);
    ass_renderer_done(r);
    ass_library_done(lib);
}

static char *read_file(const char *path, int *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        exit(2);
    fseek(f, 0, SEEK_END);
    *size = (int)ftell(f);
    rewind(f);
    char *data = malloc(*size);
    if (!data || fread(data, 1, *size, f) != (size_t)*size)
        exit(2);
    fclose(f);
    return data;
}

// A subtitle's own font, with every allocation that adding it makes failing
// in turn: freed twice, or its name freed that was never its own.
static void font(const char *path)
{
    int size;
    char *data = read_file(path, &size);
    // (The first round counts them.)
    long steps = 0, last = 0;
    for (long at = -1; at < last; at++) {
        ASS_Library *lib = library();
        for (int n = 0; n < 3; n++)
            ass_add_font(lib, "own", data, size);
        ASS_Renderer *r = ass_renderer_init(lib);
        ass_set_frame_size(r, 1280, 720);
        allocs = 0;
        fail_at = at;
        ass_set_fonts(r, NULL, NULL, ASS_FONTPROVIDER_NONE, NULL, 0);
        fail_at = -1;
        last = at < 0 ? allocs : last;
        steps++;
        ass_renderer_done(r);
        ass_library_done(lib);
    }
    free(data);
    printf("%ld allocations, ", steps);
}

// More lines than there was room for, with the allocations of that frame
// failing in turn.
static void lines(void)
{
    static char script[8192];
    strcpy(script, HEAD);
    for (int e = 0; e < 3; e++) {
        strcat(script, "Dialogue: 0,0:00:00.00,0:00:10.00,Default,,0,0,0,,");
        for (int i = 0; i < 150; i++)
            strcat(script, "a\\N");
        strcat(script, "\n");
    }
    // (The first round counts them.)
    long steps = 0, last = 0;
    for (long at = -1; at < last; at++) {
        ASS_Library *lib = library();
        ASS_Renderer *r = renderer(lib, ASS_FONTPROVIDER_AUTODETECT);
        ASS_Track *track = ass_read_memory(lib, script, strlen(script), NULL);
        allocs = 0;
        fail_at = at;
        ass_render_frame(r, track, 1000, NULL);
        fail_at = -1;
        last = at < 0 ? allocs : last;
        ass_render_frame(r, track, 2000, NULL);
        steps++;
        ass_free_track(track);
        ass_renderer_done(r);
        ass_library_done(lib);
    }
    printf("%ld allocations, ", steps);
}

int main(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "";
    if (!strcmp(what, "empty-file"))
        empty_file();
    else if (!strcmp(what, "brackets"))
        brackets();
    else if (!strcmp(what, "drawing"))
        drawing();
    else if (!strcmp(what, "numbers"))
        numbers();
    else if (!strcmp(what, "font") && argc > 2)
        font(argv[2]);
    else if (!strcmp(what, "lines"))
        lines();
    else
        return 2;
    printf("%s: ok\n", what);
    return 0;
}
