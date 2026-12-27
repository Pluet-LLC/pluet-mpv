// The core's answer to a picture that cannot be shown (player/playloop.c,
// patch 0445). See test_avf_layer_failures.sh.
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define MP_ERR(...) ((void)0)
#define MP_WARN(...) ((void)0)
#define MP_NOPTS_VALUE (-0x1p+63)
enum { VO_EVENT_RESIZE = 1 << 1, VO_EVENT_WIN_STATE = 1 << 3, VO_EVENT_AMBIENT_LIGHTING_CHANGED = 1 << 4,
       VO_EVENT_DPI = 1 << 6, VO_EVENT_FOCUS = 1 << 7, VO_EVENT_REOPEN_DECODER = 1 << 8,
       VO_EVENT_PICTURE_FAILED = 1 << 9, VO_EVENTS_USER = 0x3ff };
enum { MP_EVENT_WIN_RESIZE, MP_EVENT_WIN_STATE, MP_EVENT_WIN_STATE2, MP_EVENT_FOCUS,
       MP_EVENT_AMBIENT_LIGHTING_CHANGED };
enum { MPV_ERROR_VO_INIT_FAILED = -15 };
enum { KEEP_PLAYING, AT_END_OF_FILE, PT_ERROR };
enum { VDCTRL_REINIT = 7 };
enum { MPSEEK_NONE, MPSEEK_ABSOLUTE };
enum { MPSEEK_DEFAULT, MPSEEK_EXACT };
struct mp_decoder_wrapper { int reinits; };
struct track { struct mp_decoder_wrapper *dec; };
struct vo_chain { struct track *track; bool is_coverart; };
struct vo { int events; };
struct MPContext {
    struct vo_chain *vo_chain;
    struct vo *video_out;
    int stop_play, error_playing;
    double video_pts;
    struct { int type; } seek;
};
static int vo_query_and_reset_events(struct vo *vo, int events)
{
    int r = vo->events & events;
    vo->events &= ~r;
    return r;
}
static void mp_notify(struct MPContext *mpctx, int event, void *arg) { (void)mpctx; (void)event; (void)arg; }
static int mp_decoder_wrapper_control(struct mp_decoder_wrapper *d, int cmd, void *arg)
{
    (void)arg;
    d->reinits += cmd == VDCTRL_REINIT;
    return 1;
}
static int seeks, seek_exact;
static double seek_to;
static void queue_seek(struct MPContext *mpctx, int type, double amount, int exact, int flags)
{
    (void)mpctx; (void)flags;
    seeks += type == MPSEEK_ABSOLUTE;
    seek_to = amount;
    seek_exact = exact;
}
#include "core.inc"

static int failures;
#define CHECK(x) do { if (!(x)) { failures++; printf("FAIL %d: %s\n", __LINE__, #x); } } while (0)

int main(void)
{
    struct mp_decoder_wrapper dec = {0};
    struct track track = {&dec};
    struct vo_chain chain = {&track, false};
    struct vo vo = {0};
    struct MPContext mpctx = {.vo_chain = &chain, .video_out = &vo, .video_pts = 1234.5};

    vo.events = VO_EVENT_RESIZE;
    handle_vo_events(&mpctx);
    CHECK(!dec.reinits && !seeks && !mpctx.stop_play);

    // The decoder afresh, from exactly where the video is.
    vo.events = VO_EVENT_REOPEN_DECODER;
    handle_vo_events(&mpctx);
    CHECK(dec.reinits == 1 && seeks == 1 && seek_to == 1234.5 && seek_exact == MPSEEK_EXACT);
    CHECK(!mpctx.stop_play && !mpctx.error_playing);
    // A seek the viewer made meanwhile is theirs.
    mpctx.seek.type = MPSEEK_ABSOLUTE;
    vo.events = VO_EVENT_REOPEN_DECODER;
    handle_vo_events(&mpctx);
    CHECK(dec.reinits == 2 && seeks == 1);
    mpctx.seek.type = MPSEEK_NONE;

    // A picture beside a song is not the song's end.
    chain.is_coverart = true;
    vo.events = VO_EVENT_REOPEN_DECODER | VO_EVENT_PICTURE_FAILED;
    handle_vo_events(&mpctx);
    CHECK(dec.reinits == 2 && !mpctx.stop_play);
    chain.is_coverart = false;

    // An end that is on its way stays what it is.
    mpctx.stop_play = AT_END_OF_FILE;
    vo.events = VO_EVENT_PICTURE_FAILED;
    handle_vo_events(&mpctx);
    CHECK(mpctx.stop_play == AT_END_OF_FILE && !mpctx.error_playing);
    mpctx.stop_play = KEEP_PLAYING;

    vo.events = VO_EVENT_PICTURE_FAILED;
    handle_vo_events(&mpctx);
    CHECK(mpctx.stop_play == PT_ERROR && mpctx.error_playing == MPV_ERROR_VO_INIT_FAILED);

    // No video (any more).
    mpctx = (struct MPContext){.video_out = &vo};
    vo.events = VO_EVENT_REOPEN_DECODER | VO_EVENT_PICTURE_FAILED;
    handle_vo_events(&mpctx);
    CHECK(!mpctx.stop_play);

    puts(failures ? "layer failures, the core: FAILED" : "layer failures, the core: all passed");
    return failures != 0;
}
