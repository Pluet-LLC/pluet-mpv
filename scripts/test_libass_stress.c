// See test_libass_stress.sh. Renders each script it is given with the
// series' threaded renderer the way mpv drives it, and more: several worker
// threads, frames at times across the script and back, the frame size
// changed, events edited in place and added between frames, the layout
// cache dropped, and image lists kept beyond the next frame with references
// taken and dropped on another thread while the renderer goes on. Meant to
// run under AddressSanitizer or ThreadSanitizer: it checks nothing itself
// but that every bitmap it is handed lies within its own memory.
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ass/ass.h"

static unsigned long long state = 0x9e3779b97f4a7c15ULL;
static unsigned rnd(unsigned n)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return n ? (unsigned)(state % n) : 0;
}

static void quiet(int level, const char *fmt, va_list va, void *data)
{
    (void)level, (void)fmt, (void)va, (void)data;
}

// Every pixel read, so the sanitizers check them; atomic, as two threads add.
static _Atomic uint64_t sink;
// Touch every pixel the renderer hands over.
static void walk(const ASS_Image *img, int w, int h)
{
    for (; img; img = img->next) {
        if (img->w < 0 || img->h < 0 || img->dst_x < 0 || img->dst_y < 0 ||
            img->dst_x + img->w > w || img->dst_y + img->h > h) {
            fprintf(stderr, "FAIL: an image outside the frame (%d,%d %dx%d in %dx%d)\n",
                    img->dst_x, img->dst_y, img->w, img->h, w, h);
            exit(1);
        }
        uint64_t sum = 0;
        for (int y = 0; y < img->h; y++)
            for (int x = 0; x < img->w; x++)
                sum += img->bitmap[y * img->stride + x];
        sink += sum;
    }
}

// Another thread holding a frame: it takes a reference while the renderer
// keeps one, reads the frame, and drops its own.
struct holder {
    pthread_t thread;
    ASS_Image *img;
    int w, h, running;
};
static void *hold(void *arg)
{
    struct holder *hd = arg;
    walk(hd->img, hd->w, hd->h);
    ass_frame_unref(hd->img);
    return NULL;
}

static char *load(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    char *data;
    long n;

    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    data = malloc(n + 1);
    if (data && fread(data, 1, n, f) != (size_t)n) {
        free(data);
        data = NULL;
    }
    fclose(f);
    if (data)
        data[n] = 0;
    *size = n;
    return data;
}

static void run(ASS_Library *lib, const char *path)
{
    static const int sizes[][2] = { { 1920, 1080 }, { 640, 360 }, { 1280, 720 }, { 1, 1 }, { 333, 777 } };
    size_t size;
    char *data = load(path, &size);
    ASS_Renderer *r;
    ASS_Track *t;
    ASS_Image *kept[4] = { 0 };
    struct holder holder = { 0 };
    int w = 1920, h = 1080;

    if (!data) {
        fprintf(stderr, "FAIL: cannot read %s\n", path);
        exit(1);
    }
    r = ass_renderer_init(lib);
    ass_set_threads(r, 1 + rnd(4));
    ass_set_frame_size(r, w, h);
    ass_set_storage_size(r, 1920, 1080);
    ass_set_fonts(r, NULL, "sans-serif", ASS_FONTPROVIDER_AUTODETECT, NULL, 1);
    t = ass_read_memory(lib, data, size, NULL);
    if (!t) {
        ass_renderer_done(r);
        free(data);
        return;
    }
    for (int frame = 0; frame < 24; frame++) {
        long long now = frame < 12 ? frame * 833LL : rnd(12000);
        ASS_Image *img;
        int changed;

        switch (rnd(10)) {
        case 0: {
            const int *s = sizes[rnd(5)];
            w = s[0], h = s[1];
            ass_set_frame_size(r, w, h);
            break;
        }
        case 1:
            if (t->n_events) {
                ASS_Event *ev = &t->events[rnd(t->n_events)];
                char *text = strdup(rnd(2) ? "{\\blur8\\bord4\\t(\\frz360)}edited {\\p1}m 0 0 l 90 0 90 90{\\p0} x"
                                           : "{\\clip(m 0 0 l 300 0 300 300)\\k20}a{\\k30}b");
                free(ev->Text);
                ev->Text = text;
                ev->Start = rnd(10000);
                ev->Duration = rnd(5000);
            }
            break;
        case 2: {
            static const char chunk[] = "1,0,Default,,0,0,0,,{\\an5\\fs80\\move(0,0,1900,1000)}added";
            ass_process_chunk(t, (char *)chunk, sizeof(chunk) - 1, rnd(10000), 1 + rnd(3000));
            break;
        }
        case 3:
            ass_renderer_clear_layout_cache(r);
            break;
        default:
            break;
        }
        img = ass_render_frame(r, t, now, &changed);
        walk(img, w, h);
        if (img && rnd(3) == 0) {
            int slot = rnd(4);
            // The other thread is done before this one drops anything: the
            // last reference is dropped on the thread that renders.
            if (holder.running) {
                pthread_join(holder.thread, NULL);
                holder.running = 0;
            }
            // Kept past later frames: dropped on this thread, later.
            ass_frame_unref(kept[slot]);
            ass_frame_ref(img);
            kept[slot] = img;
            // And read on another thread meanwhile, which drops its own
            // reference while this one still holds the frame.
            ass_frame_ref(img);
            holder.img = img, holder.w = w, holder.h = h;
            if (pthread_create(&holder.thread, NULL, hold, &holder)) {
                ass_frame_unref(img);
            } else {
                holder.running = 1;
            }
        }
    }
    if (holder.running)
        pthread_join(holder.thread, NULL);
    for (int i = 0; i < 4; i++)
        ass_frame_unref(kept[i]);
    ass_free_track(t);
    ass_renderer_done(r);
    free(data);
}

int main(int argc, char **argv)
{
    ASS_Library *lib = ass_library_init();

    ass_set_message_cb(lib, quiet, NULL);
    for (int i = 1; i < argc; i++)
        run(lib, argv[i]);
    ass_library_done(lib);
    printf("libass stress: %d scripts rendered\n", argc - 1);
    return 0;
}
