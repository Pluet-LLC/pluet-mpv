// See test_vt_rotate.sh. Plays each clip given through vo_avfoundation with
// VideoToolbox and says what the output got: its size, the colours of its
// corners (R G B W, from the top left, clockwise) and its pixel format.
//   test_vt_rotate <clip>...
#import <AVFoundation/AVFoundation.h>
#include <mpv/client.h>
#include <stdio.h>
#include <string.h>

static char corner(const unsigned char *p)
{
    int b = p[0], g = p[1], r = p[2];
    if (r > 160 && g > 160 && b > 160) return 'W';
    if (r > g && r > b) return 'R';
    return g > b ? 'G' : 'B';
}

static int play(const char *file)
{
    CALayer *root = [CALayer layer];
    root.frame = CGRectMake(0, 0, 640, 360);
    AVSampleBufferDisplayLayer *layer = [AVSampleBufferDisplayLayer new];
    layer.frame = root.bounds;
    [root addSublayer:layer];
    mpv_handle *h = mpv_create();
    int64_t wid = (int64_t)(intptr_t)layer;
    mpv_set_option(h, "wid", MPV_FORMAT_INT64, &wid);
    const char *o[][2] = {{"vo", "avfoundation"}, {"ao", "null"}, {"hwdec", "videotoolbox"},
                          {"hwdec-codecs", "all"}, {"keep-open", "yes"}, {"msg-level", "all=warn"},
                          {"terminal", "yes"}};
    for (unsigned n = 0; n < sizeof(o) / sizeof(o[0]); n++)
        if (mpv_set_option_string(h, o[n][0], o[n][1]) < 0) printf("no --%s=%s\n", o[n][0], o[n][1]);
    if (mpv_initialize(h) < 0) return 1;
    mpv_command(h, (const char *[]){"loadfile", file, NULL});
    for (NSDate *end = [NSDate dateWithTimeIntervalSinceNow:4]; end.timeIntervalSinceNow > 0;) {
        [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
        while (mpv_wait_event(h, 0)->event_id) {}
    }
    mpv_node r;
    int bad = 1;
    char *hw = mpv_get_property_string(h, "hwdec-current"), *fmt = mpv_get_property_string(h, "video-out-params/hw-pixelformat");
    char *drops = mpv_get_property_string(h, "frame-drop-count");
    if (mpv_command_ret(h, (const char *[]){"screenshot-raw", "video", NULL}, &r) >= 0) {
        int64_t w = 0, ht = 0, stride = 0;
        const unsigned char *d = NULL;
        for (int i = 0; i < r.u.list->num; i++) {
            const char *k = r.u.list->keys[i];
            mpv_node *v = &r.u.list->values[i];
            if (!strcmp(k, "w")) w = v->u.int64;
            if (!strcmp(k, "h")) ht = v->u.int64;
            if (!strcmp(k, "stride")) stride = v->u.int64;
            if (!strcmp(k, "data")) d = v->u.ba->data;
        }
        int64_t x0 = w / 8, x1 = w - w / 8, y0 = ht / 8, y1 = ht - ht / 8;
#define AT(x, y) corner(d + (y) * stride + (x) * 4)
        printf("%lldx%lld %c%c%c%c %s %s drops=%s\n", w, ht, AT(x0, y0), AT(x1, y0), AT(x1, y1), AT(x0, y1),
               hw ? hw : "-", fmt ? fmt : "-", drops ? drops : "-");
        mpv_free_node_contents(&r);
        bad = 0;
    } else {
        puts("no picture");
    }
    mpv_free(hw); mpv_free(fmt); mpv_free(drops);
    mpv_terminate_destroy(h);
    return bad;
}

int main(int argc, char **argv)
{
    int bad = 0;
    @autoreleasepool {
        for (int n = 1; n < argc; n++) {
            fflush(stdout);
            bad |= play(argv[n]);
        }
    }
    return bad;
}
