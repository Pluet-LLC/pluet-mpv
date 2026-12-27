// See test_demux_stream_rewind.sh. demux_stream_rewind() and the layouts of
// struct demux_queue and struct demux_stream are the patched tree's own;
// find_seek_target() here is the rule the real one follows for a stream whose
// packets are all keyframes (sound): the last packet at or before the time.
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "demux/packet.h"

#define MP_NOPTS_VALUE (-0x1p+63)
#define MP_PTS_OR_DEF(a, def) ((a) == MP_NOPTS_VALUE ? (def) : (a))
#define MP_ADD_PTS(a, b) ((a) == MP_NOPTS_VALUE ? (a) : ((a) + (b)))
#define MPMAX(a, b) ((a) > (b) ? (a) : (b))
#define MP_VERBOSE(ctx, ...) ((void)(ctx))
#define mp_assert assert

typedef int mp_mutex;
static int locked;
static void mp_mutex_lock(mp_mutex *m) { (void)m; locked++; }
static void mp_mutex_unlock(mp_mutex *m) { (void)m; locked--; }

enum stream_type { STREAM_VIDEO, STREAM_AUDIO, STREAM_SUB };

struct demux_cached_range;
struct index_entry;
struct demux_internal;
struct demuxer { struct demux_internal *in; };
struct sh_stream {
    enum stream_type type;
    int index;
    double seek_preroll;
    struct demux_stream *ds;
};

struct demux_internal {
    mp_mutex lock;
    double ts_offset;
    bool seekable_cache;
    bool back_demuxing;
    bool seeking;
};

#include "rewind_types.inc"

static int wakeups;
static void wakeup_ds(struct demux_stream *ds) { if (ds->need_wakeup) wakeups++; ds->need_wakeup = false; }
static const char *stream_type_name(enum stream_type type) { (void)type; return "audio"; }

static double asked_pts;
static struct demux_packet *find_seek_target(struct demux_queue *queue, double pts, int flags)
{
    (void)flags;
    asked_pts = pts;
    struct demux_packet *target = NULL;
    for (struct demux_packet *dp = queue->head; dp; dp = dp->next) {
        if (target && dp->pts > pts)
            break;
        target = dp;
    }
    return target;
}

#include "rewind_entry.inc" // 0449: a queue entry may stand for several packets
#include "rewind.inc"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

#define N 100           // packets of 0.1 s: 10.0 .. 19.9
static struct demux_packet pk[N];

static void rig(struct demux_queue *q, struct demux_stream *ds)
{
    memset(pk, 0, sizeof(pk));
    for (int n = 0; n < N; n++) {
        pk[n].pts = pk[n].dts = 10.0 + n * 0.1;
        pk[n].pos = 1000 + n * 10;
        pk[n].keyframe = true;
        pk[n].next = n + 1 < N ? &pk[n + 1] : NULL;
    }
    q->head = &pk[0];
    q->tail = &pk[N - 1];
    q->seek_start = 10.0;
    q->seek_end = 20.0;
    // The decoder was given everything up to 17.0; the reader stands there.
    ds->reader_head = &pk[70];
    ds->last_ret_pos = pk[69].pos;
    ds->last_ret_dts = pk[69].dts;
    ds->base_ts = pk[69].pts;
    ds->selected = true;
    ds->eof = false;
    ds->refreshing = false;
    ds->need_wakeup = false;
    ds->skip_to_keyframe = false;
    ds->last_br_ts = 16.0;
    ds->last_br_bytes = 123;
    wakeups = 0;
}

int main(void)
{
    struct demux_internal in = {.seekable_cache = true};
    struct demuxer d = {.in = &in};
    struct demux_queue q = {0};
    struct demux_stream ds = {.in = &in, .queue = &q, .type = STREAM_AUDIO};
    struct sh_stream sh = {.type = STREAM_AUDIO, .ds = &ds};
    q.ds = &ds;
    ds.sh = &sh;

    // Playback is at 15.03: the reader starts again a second before, at the
    // packet that holds 14.03, and the packet before it is the last one given.
    rig(&q, &ds);
    CHECK(demux_stream_rewind(&d, &sh, 15.03));
    CHECK(ds.reader_head == &pk[40]);
    CHECK(ds.last_ret_pos == pk[39].pos && ds.last_ret_dts == pk[39].dts);
    CHECK(ds.base_ts == pk[40].pts && !ds.eof && !ds.skip_to_keyframe);
    CHECK(ds.last_br_ts == MP_NOPTS_VALUE && ds.last_br_bytes == 0);
    CHECK(wakeups == 1 && locked == 0);
    // Nothing was taken from the queue.
    CHECK(q.head == &pk[0] && q.tail == &pk[N - 1] && pk[0].next == &pk[1]);

    // The cache begins less than a second before: from its first packet, and
    // the reader was given nothing before it.
    rig(&q, &ds);
    CHECK(demux_stream_rewind(&d, &sh, 10.5));
    CHECK(ds.reader_head == &pk[0] && asked_pts == 10.0);
    CHECK(ds.last_ret_pos == -1 && ds.last_ret_dts == MP_NOPTS_VALUE);

    // A reader that had reached the end of the stream reads on from there.
    rig(&q, &ds);
    ds.reader_head = NULL;
    ds.eof = true;
    CHECK(demux_stream_rewind(&d, &sh, 19.95));
    CHECK(ds.reader_head == &pk[89] && !ds.eof);

    // The file's timestamps offset from the player's (--start with rebase).
    rig(&q, &ds);
    in.ts_offset = 100;
    CHECK(demux_stream_rewind(&d, &sh, 115.03));
    CHECK(ds.reader_head == &pk[40]);
    in.ts_offset = 0;

    // Not possible, and nothing is touched: the cache starts after the place,
    // no place given, a seek or a refresh under way, the cache off, playing
    // backwards, the stream not selected, nothing queued.
#define UNCHANGED() CHECK(ds.reader_head == &pk[70] && ds.last_ret_pos == pk[69].pos && \
                          ds.base_ts == pk[69].pts && wakeups == 0 && locked == 0)
    rig(&q, &ds);
    CHECK(!demux_stream_rewind(&d, &sh, 9.9));
    UNCHANGED();
    CHECK(!demux_stream_rewind(&d, &sh, MP_NOPTS_VALUE));
    UNCHANGED();
    in.seeking = true;
    CHECK(!demux_stream_rewind(&d, &sh, 15));
    UNCHANGED();
    in.seeking = false;
    ds.refreshing = true;
    CHECK(!demux_stream_rewind(&d, &sh, 15));
    UNCHANGED();
    ds.refreshing = false;
    in.seekable_cache = false;
    CHECK(!demux_stream_rewind(&d, &sh, 15));
    UNCHANGED();
    in.seekable_cache = true;
    in.back_demuxing = true;
    CHECK(!demux_stream_rewind(&d, &sh, 15));
    UNCHANGED();
    in.back_demuxing = false;
    ds.selected = false;
    CHECK(!demux_stream_rewind(&d, &sh, 15));
    UNCHANGED();
    ds.selected = true;
    q.seek_start = MP_NOPTS_VALUE;
    CHECK(!demux_stream_rewind(&d, &sh, 15));
    UNCHANGED();
    rig(&q, &ds);
    q.head = q.tail = NULL;
    ds.reader_head = NULL;
    CHECK(!demux_stream_rewind(&d, &sh, 15));
    CHECK(!ds.reader_head && wakeups == 0);

    printf("demux stream rewind: %s\n", failures ? "failed" : "ok");
    return failures != 0;
}
