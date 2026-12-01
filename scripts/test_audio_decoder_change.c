// See test_audio_decoder_change.sh.
#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

// --- player/command.c ---
#define UPDATE_AD (UINT64_C(1) << 19)
struct sh_stream { int dummy; };
struct track { struct sh_stream *stream; bool selected; };
struct ao_chain { struct track *track; };
struct MPContext { struct ao_chain *ao_chain; };

static char calls[32];
static int ao_queued;           // the output holds sound
static void call(char c) { size_t n = strlen(calls); if (n < sizeof(calls) - 1) calls[n] = c; }
static void clear_audio_output_buffers(struct MPContext *m) { ao_queued = 0; call('c'); }
static void uninit_audio_chain(struct MPContext *m) { m->ao_chain = NULL; call('u'); }
static void reselect_demux_stream(struct MPContext *m, struct track *t, bool refresh_only)
{
    call(refresh_only ? 'r' : t->selected ? 's' : 'd');
}
static void reinit_audio_chain(struct MPContext *m) { call(ao_queued ? 'D' : 'i'); }

#include "update_ad.inc"

// --- demux/demux.c ---
#define MP_NOPTS_VALUE (-0x1p+63)
#define SEEK_HR 32
#define MP_VERBOSE(...) ((void)0)
#define MP_PTS_MIN(a, b) ((a) == MP_NOPTS_VALUE ? (b) : (b) == MP_NOPTS_VALUE ? (a) : fmin(a, b))
enum stream_type { STREAM_VIDEO, STREAM_AUDIO, STREAM_SUB };
struct demuxer;
struct demuxer_desc { void (*seek)(struct demuxer *d, double pts, int flags); };
struct demuxer { const struct demuxer_desc *desc; bool seekable, partially_seekable; };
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
    struct track t = {.stream = &sh, .selected = true};
    struct ao_chain c = {.track = &t};
    struct MPContext m = {.ao_chain = &c};

    // Nothing happens for other options, or without sound.
    update_ad(&m, 1);
    CHECK(!calls[0] && m.ao_chain == &c);

    // The queued sound is dropped before the chain goes, and the stream is
    // read again (as a track switch has it) before the new chain.
    ao_queued = 1;
    update_ad(&m, UPDATE_AD);
    CHECK(!strcmp(calls, "cudsi"));
    CHECK(t.selected);

    // A track that isn't selected any more (it failed) isn't by this.
    memset(calls, 0, sizeof(calls));
    m.ao_chain = &c;
    t.selected = false;
    update_ad(&m, UPDATE_AD);
    CHECK(!strcmp(calls, "cui") && !t.selected);

    memset(calls, 0, sizeof(calls));
    m.ao_chain = NULL;
    update_ad(&m, UPDATE_AD);
    CHECK(!calls[0]);

    // A refresh seek at the end of the file: the demuxer isn't at its end any
    // more, and reads without being asked again. A stream that isn't reset
    // (the video) has asked already.
    struct demuxer_desc desc = {.seek = seek_stub};
    struct demuxer d = {.desc = &desc, .seekable = true};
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
