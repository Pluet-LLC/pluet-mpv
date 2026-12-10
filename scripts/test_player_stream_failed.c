// See test_player_stream_failed.sh.
#include <stdbool.h>
#include <stdio.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static int errors_logged;
#define MP_ERR(ctx, ...) ((void)(ctx), errors_logged++)
#define MPV_ERROR_LOADING_FAILED (-13)
enum stop_play_reason { KEEP_PLAYING = 0, AT_END_OF_FILE, PT_NEXT_ENTRY, PT_CURRENT_ENTRY, PT_STOP,
                        PT_QUIT, PT_ERROR };
enum playback_status { STATUS_SYNCING, STATUS_READY, STATUS_PLAYING, STATUS_DRAINING, STATUS_EOF };
struct seek_params { int type; };
struct mp_decoder_wrapper;
struct track { struct mp_decoder_wrapper *dec; };
struct vo_chain { bool is_coverart; struct track *track; };
struct ao_chain { struct track *track; };
struct vo { bool has_frame; };
struct demuxer { bool failed, eof; };
struct demux_reader_state { bool eof; };
struct MPContext {
    struct seek_params seek;
    bool paused;
    struct vo *video_out;
    struct vo_chain *vo_chain;
    struct ao_chain *ao_chain;
    bool disc_nav_still_frame;
    enum playback_status audio_status, video_status;
    enum stop_play_reason stop_play;
    int error_playing;
    struct demuxer *demuxer;
};
static bool vo_has_frame(struct vo *vo) { return vo->has_frame; }
static bool demux_stream_failed(struct demuxer *d) { return d->failed; }
static void demux_get_reader_state(struct demuxer *d, struct demux_reader_state *s) { s->eof = d->eof; }

#include "handle_eof.inc"

int main(void)
{
    struct mp_decoder_wrapper *dec = (void *)1;
    struct track vt = {dec}, at = {dec};
    struct vo_chain vo_c = {.track = &vt};
    struct ao_chain ao_c = {.track = &at};
    struct vo vo = {.has_frame = true};
    struct demuxer d = {.eof = true};
    struct MPContext m = {.video_out = &vo, .vo_chain = &vo_c, .ao_chain = &ao_c, .demuxer = &d,
                          .audio_status = STATUS_EOF, .video_status = STATUS_EOF};

    // The file's own end.
    handle_eof(&m);
    CHECK(m.stop_play == AT_END_OF_FILE && !m.error_playing && !errors_logged);

    // The stream gave up (a seek whose data never came): ended as failed.
    m.stop_play = KEEP_PLAYING;
    d.failed = true;
    handle_eof(&m);
    CHECK(m.stop_play == PT_ERROR && m.error_playing == MPV_ERROR_LOADING_FAILED && errors_logged == 1);

    // Also while paused on a picture, where the file's own end waits.
    m.stop_play = KEEP_PLAYING;
    m.error_playing = 0;
    m.paused = true;
    d.failed = false;
    handle_eof(&m);
    CHECK(m.stop_play == KEEP_PLAYING);
    d.failed = true;
    handle_eof(&m);
    CHECK(m.stop_play == PT_ERROR && m.error_playing == MPV_ERROR_LOADING_FAILED);
    m.paused = false;

    // Not before what was already read has played out, ...
    m.stop_play = KEEP_PLAYING;
    m.error_playing = 0;
    m.audio_status = STATUS_PLAYING;
    handle_eof(&m);
    CHECK(m.stop_play == KEEP_PLAYING && !m.error_playing);
    m.audio_status = STATUS_EOF;
    m.video_status = STATUS_DRAINING;
    handle_eof(&m);
    CHECK(m.stop_play == KEEP_PLAYING);
    m.video_status = STATUS_EOF;
    // ... not while another seek is waiting (it may work), ...
    m.seek.type = 1;
    handle_eof(&m);
    CHECK(m.stop_play == KEEP_PLAYING);
    m.seek.type = 0;
    // ... not over another reason to stop, and not with nothing playing.
    m.stop_play = PT_STOP;
    handle_eof(&m);
    CHECK(m.stop_play == PT_STOP && !m.error_playing);
    m.stop_play = KEEP_PLAYING;
    m.vo_chain = NULL;
    m.ao_chain = NULL;
    handle_eof(&m);
    CHECK(m.stop_play == KEEP_PLAYING && !m.error_playing);

    printf("player stream failed: %s\n", failures ? "failed" : "ok");
    return failures != 0;
}
