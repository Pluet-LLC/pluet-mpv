// See test_audio_decoder_change.sh.
#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

// --- player/command.c, player/audio.c, player/loadfile.c ---
#define UPDATE_AD (UINT64_C(1) << 19)
#define MP_NOPTS_VALUE (-0x1p+63)
#define AUDIO_UPDATE_OUTPUT 1
#define AUDIO_UPDATE_CHAIN 2
#define AUDIO_UPDATE_REFRESH 4
enum seek_precision { MPSEEK_DEFAULT, MPSEEK_EXACT };
struct sh_stream { int dummy; };
struct demuxer;
struct demuxer_desc { void (*seek)(struct demuxer *d, double pts, int flags); };
struct demuxer { const struct demuxer_desc *desc; bool seekable, partially_seekable; };
struct track { struct sh_stream *stream; bool selected; struct demuxer *demuxer; };
struct ao_chain { struct track *track; };
struct ao { int dummy; };
struct MPContext { struct ao_chain *ao_chain; struct ao *ao; int audio_updates; };

static char calls[32];
static int ao_queued;           // the output holds sound
static int wakeups;
static bool cache_reaches;      // the demuxer's cache holds the place
static double reread_at;
static void call(char c) { size_t n = strlen(calls); if (n < sizeof(calls) - 1) calls[n] = c; }
static void mp_wakeup_core(struct MPContext *m) { wakeups++; }
static void clear_audio_output_buffers(struct MPContext *m) { ao_queued = 0; call('c'); }
static void ao_reset(struct ao *ao) { ao_queued = 0; call('x'); }
static void uninit_audio_out(struct MPContext *m) { m->ao = NULL; call('o'); }
static void uninit_audio_chain(struct MPContext *m) { m->ao_chain = NULL; call('u'); }
static void reload_audio_output(struct MPContext *m) { call('L'); }
static void issue_refresh_seek(struct MPContext *m, enum seek_precision p) { call(p == MPSEEK_EXACT ? 'S' : '?'); }
static double get_current_time(struct MPContext *m) { return 50; }
static double get_track_seek_offset(struct MPContext *m, struct track *t) { return 2; }
static bool demux_stream_rewind(struct demuxer *d, struct sh_stream *sh, double pts)
{
    reread_at = pts;
    if (cache_reaches)
        call('R');
    return cache_reaches;
}
static void demuxer_select_track(struct demuxer *d, struct sh_stream *sh, double pts, bool selected)
{
    call(selected ? 's' : 'd');
}
static void reinit_audio_chain(struct MPContext *m) { call(ao_queued ? 'D' : 'i'); }

#include "reread.inc"
#include "audio_updates.inc"
#include "update_ad.inc"

// --- demux/demux.c ---
#define SEEK_HR 32
#define MP_VERBOSE(...) ((void)0)
#define MP_PTS_MIN(a, b) ((a) == MP_NOPTS_VALUE ? (b) : (b) == MP_NOPTS_VALUE ? (a) : fmin(a, b))
enum stream_type { STREAM_VIDEO, STREAM_AUDIO, STREAM_SUB };
struct demux_queue { bool correct_dts, correct_pos; int64_t last_pos; double last_dts; };
struct demux_stream {
    enum stream_type type;
    bool selected, refreshing;
    double base_ts, last_ret_dts;
    int64_t last_ret_pos;
    struct demux_queue *queue;
};
struct demux_internal {
    struct demuxer *d_thread;
    struct sh { struct demux_stream *ds; } **streams;
    int num_streams;
    void *current_range;
    bool seeking, eof, reading;
    int seek_flags;
    double seek_pts;
};
static void ds_clear_reader_queue_state(struct demux_stream *ds) {}
static void clear_queue(struct demux_queue *q) {}
static void update_seek_ranges(void *r) {}

#include "refresh_seek.inc"

static void seek_stub(struct demuxer *d, double pts, int flags) {}

int main(void)
{
    struct sh_stream sh = {0};
    struct demuxer_desc desc = {.seek = seek_stub};
    struct demuxer d = {.desc = &desc, .seekable = true};
    struct track t = {.stream = &sh, .selected = true, .demuxer = &d};
    struct ao_chain c = {.track = &t};
    struct ao ao = {0};
    struct MPContext m = {.ao_chain = &c, .ao = &ao};

    // Nothing happens for other options, or without sound.
    update_ad(&m, 1);
    audio_run_updates(&m);
    CHECK(!calls[0] && m.ao_chain == &c && !wakeups);

    // The option change only asks; the core is woken to do it.
    ao_queued = 1;
    update_ad(&m, UPDATE_AD);
    CHECK(!calls[0] && m.ao_chain == &c && wakeups == 1);
    CHECK(m.audio_updates == AUDIO_UPDATE_CHAIN);

    // The queued sound is dropped before the chain goes, and the stream is
    // read again (as a track switch has it) before the new chain.
    audio_run_updates(&m);
    CHECK(!strcmp(calls, "cudsi"));
    CHECK(t.selected && !m.audio_updates && m.ao == &ao);
    // (From where playback is, in the track's own time.)
    CHECK(reread_at == 52);
    // Done once.
    audio_run_updates(&m);
    CHECK(!strcmp(calls, "cudsi"));

    // With the place still in the demuxer's cache the stream is not switched
    // off and on (which empties every stream's cache): its reader goes back.
    memset(calls, 0, sizeof(calls));
    m.ao_chain = &c;
    cache_reaches = true;
    update_ad(&m, UPDATE_AD);
    audio_run_updates(&m);
    CHECK(!strcmp(calls, "cuRi") && t.selected);
    cache_reaches = false;

    // A file that cannot be sought in: switching the stream off would only
    // drop what is queued of it.
    memset(calls, 0, sizeof(calls));
    m.ao_chain = &c;
    d.seekable = false;
    update_ad(&m, UPDATE_AD);
    audio_run_updates(&m);
    CHECK(!strcmp(calls, "cui") && t.selected);
    d.seekable = true;
    d.partially_seekable = true;
    m.ao_chain = &c;
    update_ad(&m, UPDATE_AD);
    audio_run_updates(&m);
    CHECK(!strcmp(calls, "cuicui") && t.selected);
    d.partially_seekable = false;

    // Two options that each want a new chain, changed in one step: one chain.
    memset(calls, 0, sizeof(calls));
    m.ao_chain = &c;
    update_ad(&m, UPDATE_AD);
    update_ad(&m, UPDATE_AD);
    audio_run_updates(&m);
    CHECK(!strcmp(calls, "cudsi"));

    // A new chain and an output reload asked for in one step: the output is
    // closed, the chain made once, and the new chain opens the new output
    // (no reload of its own, which would reset the new chain again).
    memset(calls, 0, sizeof(calls));
    m.ao_chain = &c;
    ao_queued = 1;
    audio_request_update(&m, AUDIO_UPDATE_OUTPUT);
    update_ad(&m, UPDATE_AD);
    audio_request_update(&m, AUDIO_UPDATE_OUTPUT);
    audio_run_updates(&m);
    CHECK(!strcmp(calls, "xoudsi") && !m.ao);
    m.ao = &ao;

    // An output reload alone, asked for twice: one reload.
    memset(calls, 0, sizeof(calls));
    m.ao_chain = &c;
    audio_request_update(&m, AUDIO_UPDATE_OUTPUT);
    audio_request_update(&m, AUDIO_UPDATE_OUTPUT);
    audio_run_updates(&m);
    CHECK(!strcmp(calls, "L"));
    // A new chain asked for, and the chain gone by then (the file ended):
    // the output reload still happens.
    memset(calls, 0, sizeof(calls));
    update_ad(&m, UPDATE_AD);
    audio_request_update(&m, AUDIO_UPDATE_OUTPUT);
    m.ao_chain = NULL;
    audio_run_updates(&m);
    CHECK(!strcmp(calls, "L"));

    // The exact seek a new filter list can ask for (its filters held sound):
    // done alone, and left out when the sound is read again anyway.
    memset(calls, 0, sizeof(calls));
    m.ao_chain = &c;
    audio_request_update(&m, AUDIO_UPDATE_REFRESH);
    audio_run_updates(&m);
    CHECK(!strcmp(calls, "S"));
    memset(calls, 0, sizeof(calls));
    audio_request_update(&m, AUDIO_UPDATE_REFRESH);
    update_ad(&m, UPDATE_AD);
    audio_run_updates(&m);
    CHECK(!strcmp(calls, "cudsi"));
    memset(calls, 0, sizeof(calls));
    m.ao_chain = &c;
    audio_request_update(&m, AUDIO_UPDATE_OUTPUT);
    audio_request_update(&m, AUDIO_UPDATE_REFRESH);
    audio_run_updates(&m);
    CHECK(!strcmp(calls, "L"));

    // A track that isn't selected any more (it failed) isn't by this.
    memset(calls, 0, sizeof(calls));
    m.ao_chain = &c;
    t.selected = false;
    update_ad(&m, UPDATE_AD);
    audio_run_updates(&m);
    CHECK(!strcmp(calls, "cui") && !t.selected);

    memset(calls, 0, sizeof(calls));
    m.ao_chain = NULL;
    update_ad(&m, UPDATE_AD);
    audio_run_updates(&m);
    CHECK(!calls[0]);

    // A refresh seek at the end of the file: the demuxer isn't at its end any
    // more, and reads without being asked again. A stream that isn't reset
    // (the video) has asked already.
    struct demux_queue q[2] = {{.correct_dts = true, .correct_pos = true},
                               {.correct_dts = true, .correct_pos = true}};
    struct demux_stream ds[2] = {
        {.type = STREAM_VIDEO, .selected = true, .base_ts = 20, .last_ret_pos = 500,
         .last_ret_dts = 21, .queue = &q[0]},
        {.type = STREAM_AUDIO, .selected = true, .base_ts = MP_NOPTS_VALUE, .last_ret_pos = -1,
         .last_ret_dts = MP_NOPTS_VALUE, .queue = &q[1]}};
    struct sh s[2] = {{&ds[0]}, {&ds[1]}}, *ps[2] = {&s[0], &s[1]};
    struct demux_internal in = {.d_thread = &d, .streams = ps, .num_streams = 2, .eof = true};
    initiate_refresh_seek(&in, &ds[1], 19.9);
    CHECK(in.seeking && in.seek_flags == SEEK_HR && fabs(in.seek_pts - 18.9) < 1e-9);
    CHECK(ds[0].refreshing && q[0].last_pos == 500 && !ds[1].refreshing);
    CHECK(!in.eof && in.reading);

    // One that can't be done changes nothing.
    in = (struct demux_internal){.d_thread = &d, .streams = ps, .num_streams = 2, .eof = true};
    d.seekable = false;
    initiate_refresh_seek(&in, &ds[1], 19.9);
    CHECK(!in.seeking && in.eof && !in.reading);

    printf("test_audio_decoder_change: %s\n", failures ? "failed" : "ok");
    return failures != 0;
}
