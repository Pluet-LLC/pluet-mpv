// See test_ao_hold.sh.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

#define MP_NOPTS_VALUE (-0x1p+63)
#define MP_VERBOSE(...) ((void)0)
#define MP_ERR(...) ((void)0)
enum playback_status { STATUS_SYNCING, STATUS_READY, STATUS_PLAYING, STATUS_DRAINING, STATUS_EOF };

struct mp_filter { int resets, wakeups; };
struct mp_output_chain { int resets; };
struct mp_decoder_wrapper { struct mp_filter *f; int reinits; bool spdif; };
struct sh_stream { int dummy; };
struct ao_chain;
struct track { struct mp_decoder_wrapper *dec; struct sh_stream *stream; };
struct ao { int resets; };
struct mp_aframe { int dummy; };
struct ao_chain {
    struct track *track;
    struct mp_output_chain *filter;
    struct mp_filter *ao_filter;
    struct ao *ao;
    bool ao_held;
    bool spdif_passthrough, spdif_failed;
};
struct vo_chain { bool is_sparse; };
struct MPOpts { bool ao_hold; double audio_delay; };
struct MPContext {
    struct MPOpts *opts;
    struct ao *ao;
    struct ao_chain *ao_chain;
    struct vo_chain *vo_chain;
    enum playback_status audio_status, video_status;
    bool restart_complete;
    double video_pts;
};

static int notified, frees, closed, wakeups, rereads, backed_off;
static double reread_at;
static char order[16];
static void step(char c) { size_t n = strlen(order); if (n < sizeof(order) - 1) order[n] = c; }
static void mp_notify_property(struct MPContext *m, const char *name)
{
    if (!strcmp(name, "ao-held"))
        notified++;
}
static void talloc_free(void *p) { frees++; }
static void ao_reset(struct ao *ao) { ao->resets++; step('x'); }
static void uninit_audio_out(struct MPContext *m)
{
    if (m->ao_chain)
        m->ao_chain->ao = NULL;
    m->ao = NULL;
    closed++;
    step('o');
}
static int reinit_audio_filters(struct MPContext *m) { return 1; }
static void reset_audio_state(struct MPContext *m) { m->audio_status = STATUS_SYNCING; }
static void mp_output_chain_reset_harder(struct mp_output_chain *c) { c->resets++; }
static void mp_filter_reset(struct mp_filter *f) { f->resets++; step('f'); }
static void mp_filter_wakeup(struct mp_filter *f) { f->wakeups++; }
static void mp_wakeup_core(struct MPContext *m) { wakeups++; }
static void reread_demux_stream(struct MPContext *m, struct track *t, double pts)
{
    rereads++;
    reread_at = pts;
    step('r');
}
static bool spdif_backed_off(struct MPContext *m, struct track *t) { return backed_off; }
static void mp_decoder_wrapper_set_spdif_flag(struct mp_decoder_wrapper *d, bool f) { d->spdif = f; }
static bool mp_decoder_wrapper_reinit(struct mp_decoder_wrapper *d) { d->reinits++; return true; }
static void error_on_track(struct MPContext *m, struct track *t) {}

// The part of reinit_audio_filters_and_output() between the checks that keep
// an open output and the opening of a new one. Returns 1 where the function
// goes on to open the output.
static int hold_part(struct MPContext *mpctx)
{
    struct MPOpts *opts = mpctx->opts;
    struct ao_chain *ao_c = mpctx->ao_chain;
    struct mp_aframe fmt, *out_fmt = &fmt;
#include "ao_hold.inc"
    return 1;
}

#include "ao_reload.inc"

int main(void)
{
    struct MPOpts opts = {0};
    struct mp_filter ao_filter = {0}, dec_filter = {0};
    struct mp_output_chain chain = {0};
    struct mp_decoder_wrapper dec = {.f = &dec_filter};
    struct sh_stream sh = {0};
    struct track track = {.dec = &dec, .stream = &sh};
    struct ao ao = {0};
    struct ao_chain c = {.track = &track, .filter = &chain, .ao_filter = &ao_filter,
                         .spdif_passthrough = true};
    struct vo_chain vo = {0};
    struct MPContext m = {.opts = &opts, .ao_chain = &c, .vo_chain = &vo,
                          .audio_status = STATUS_SYNCING, .video_status = STATUS_READY,
                          .video_pts = 600.04};

    // --- the hold
    // Not set: the output is opened, nothing is said.
    CHECK(hold_part(&m) == 1 && !c.ao_held && !notified && !frees);

    // Set: no output is opened, however often the playloop comes by; the
    // chain says once that it waits.
    opts.ao_hold = true;
    for (int n = 0; n < 5; n++)
        CHECK(hold_part(&m) == 0);
    CHECK(c.ao_held && notified == 1 && frees == 5 && closed == 0);
    // (The first sound stays decoded and waiting: nothing reset the chain.)
    CHECK(chain.resets == 0 && ao_filter.resets == 0 && dec_filter.resets == 0);

    // Cleared: the output opens, and the chain says it waits no longer.
    opts.ao_hold = false;
    CHECK(hold_part(&m) == 1 && !c.ao_held && notified == 2 && frees == 5);
    CHECK(hold_part(&m) == 1 && notified == 2);

    // --- a reload
    // No output open (held, or not opened yet): nothing to do, nothing lost.
    reload_audio_output(&m);
    CHECK(!order[0] && rereads == 0 && m.audio_status == STATUS_SYNCING);

    // Before the first play (paused on the first picture after a start or a
    // seek, the output open and filled): the output closes, the decoder is
    // flushed and given the stream again from the picture that is shown, less
    // the audio delay, so the sound starts with the picture on the new output.
    m.ao = c.ao = &ao;
    m.audio_status = STATUS_READY;
    opts.audio_delay = 0.04;
    reload_audio_output(&m);
    CHECK(!strcmp(order, "xoffr"));     // (the ao filter, then the decoder)
    CHECK(rereads == 1 && reread_at == 600.04 - 0.04);
    CHECK(!m.ao && !c.ao && m.audio_status == STATUS_SYNCING);
    CHECK(dec_filter.resets == 1 && ao_filter.resets == 1 && chain.resets == 1);
    CHECK(dec.reinits == 0 && wakeups == 1);

    // While playing: from where playback is (the caller's default).
    m.ao = c.ao = &ao;
    m.restart_complete = true;
    m.audio_status = STATUS_PLAYING;
    m.video_status = STATUS_PLAYING;
    reload_audio_output(&m);
    CHECK(rereads == 2 && reread_at == MP_NOPTS_VALUE);

    // Sound alone, a still picture (cover art) or a video that has ended, not
    // started yet: where playback is.
    m.restart_complete = false;
    m.ao = c.ao = &ao;
    m.vo_chain = NULL;
    reload_audio_output(&m);
    CHECK(rereads == 3 && reread_at == MP_NOPTS_VALUE);
    m.vo_chain = &vo;
    vo.is_sparse = true;
    m.ao = c.ao = &ao;
    reload_audio_output(&m);
    CHECK(rereads == 4 && reread_at == MP_NOPTS_VALUE);
    vo.is_sparse = false;
    m.video_status = STATUS_EOF;
    m.ao = c.ao = &ao;
    reload_audio_output(&m);
    CHECK(rereads == 5 && reread_at == MP_NOPTS_VALUE);
    m.video_status = STATUS_SYNCING;    // no picture yet
    m.ao = c.ao = &ao;
    reload_audio_output(&m);
    CHECK(rereads == 6 && reread_at == MP_NOPTS_VALUE);

    // A chain without a decoder of its own (a filter graph): nothing to read
    // again, the rest as before.
    track.dec = NULL;
    m.ao = c.ao = &ao;
    reload_audio_output(&m);
    CHECK(rereads == 6 && dec_filter.resets == 6);
    track.dec = &dec;

    // Passthrough that had failed is tried again on the new output, after the
    // stream was given again.
    c.spdif_failed = true;
    c.spdif_passthrough = false;
    m.ao = c.ao = &ao;
    reload_audio_output(&m);
    CHECK(rereads == 7 && dec.reinits == 1 && dec.spdif && c.spdif_passthrough);

    printf("ao hold and reload: %s\n", failures ? "failed" : "ok");
    return failures != 0;
}
