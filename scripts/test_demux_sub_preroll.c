// See test_demux_sub_preroll.sh. The subtitle preroll's functions and
// struct sub_preroll are the patched tree's own; the demuxer under them is a
// model of a transport stream: packets in the order of their time, a seek
// goes to the first packet at or after the time asked for (any stream's, as
// libavformat's do in TS), an exact one to the keyframe at or before it.
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "demux/packet.h"

#define MP_NOPTS_VALUE (-0x1p+63)
#define MP_PTS_OR_DEF(a, def) ((a) == MP_NOPTS_VALUE ? (def) : (a))
#define MP_VERBOSE(ctx, ...) ((void)(ctx))
#define MPMAX(a, b) ((a) > (b) ? (a) : (b))
#define MP_TARRAY_APPEND(ctx, p, idx, ...) do {                     \
        (p) = realloc((p), sizeof(*(p)) * ((idx) + 1));             \
        assert(p);                                                  \
        (p)[(idx)++] = (__VA_ARGS__);                               \
    } while (0)
#define MP_TARRAY_REMOVE_AT(p, idx, at) do {                        \
        memmove(&(p)[at], &(p)[(at) + 1], sizeof(*(p)) * ((idx) - (at) - 1)); \
        (idx)--;                                                    \
    } while (0)

#define SEEK_FACTOR   (1 << 1)
#define SEEK_FORWARD  (1 << 2)
#define SEEK_HR       (1 << 5)

enum stream_type { STREAM_VIDEO, STREAM_AUDIO, STREAM_SUB };

struct mp_codec_params { const char *codec; };
struct demux_stream { bool selected; };
struct sh_stream {
    enum stream_type type;
    bool image, attached_picture, dependent_track;
    struct mp_codec_params *codec;
    struct demux_stream *ds;
};
struct demuxer;
typedef struct demuxer_desc {
    const char *name;
    bool (*read_packet)(struct demuxer *demux, struct demux_packet **pkt);
    void (*seek)(struct demuxer *demux, double pts, int flags);
} demuxer_desc_t;
struct demux_opts { double sub_preroll_secs; };
struct demux_internal;
// A disc's stream: its navigation state (stream/stream.h).
enum { STREAM_CTRL_GET_NAV_STATE = 1 };
struct stream_nav_state { bool nav_active, menu_active, still_active, drain_pending, jump_waits, can_return; };
struct stream { bool answers; struct stream_nav_state nav; };
static int stream_control(struct stream *s, int cmd, void *arg)
{
    if (cmd != STREAM_CTRL_GET_NAV_STATE || !s->answers)
        return 0;
    *(struct stream_nav_state *)arg = s->nav;
    return 1;
}
struct demuxer {
    const demuxer_desc_t *desc;
    const char *filetype;
    struct demux_internal *in;
    struct demux_opts *opts;
    struct stream *stream;
};
struct demux_packet_pool;

#include "sub_preroll_types.inc"

struct demux_internal {
    struct demux_packet_pool *packet_pool;
    struct demuxer *d_thread, *d_user;
    struct sh_stream **streams;
    int num_streams;
    bool back_demuxing, nav_active;
    size_t max_bytes;
    bool sub_preroll_seek;
    double sub_preroll_seek_pts;
    struct sub_preroll sub_preroll;
    bool interrupted;   // (the model's: a new seek is queued)
};

static int freed;
static void demux_packet_pool_push(struct demux_packet_pool *pool, struct demux_packet *dp)
{
    free(dp);
    freed++;
}
size_t demux_packet_estimate_total_size(struct demux_packet *dp) { return dp->len + 100; }
static struct sh_stream *demux_get_stream(struct demuxer *d, int index)
{
    assert(index >= 0 && index < d->in->num_streams);
    return d->in->streams[index];
}
bool demux_stream_is_selected(struct sh_stream *sh) { return sh && sh->ds->selected; }
static bool demux_read_interrupted(struct demuxer *d) { return d->in->interrupted; }

static void lower_seek(struct demuxer *d, double pts, int flags);
static bool lower_read(struct demuxer *d, struct demux_packet **pkt);
const demuxer_desc_t demuxer_desc_lavf = {"lavf", lower_read, lower_seek};
const demuxer_desc_t demuxer_desc_matroska = {"mkv", lower_read, lower_seek};
const demuxer_desc_t demuxer_desc_timeline = {"timeline", lower_read, lower_seek};

#include "sub_preroll.inc"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

// The file: video (stream 0, 25 fps, a keyframe every gop seconds, each
// picture shown 0.08 s after it is decoded), sound (1, every 32 ms), a
// picture subtitle (2) and a second sound track nobody chose (3).
enum { V, A, S, A2, NUM_STREAMS };
#define MAX_PKTS 4000
static struct demux_packet file[MAX_PKTS];
static int num_file, read_pos, reads;
static double gop, duration = 20;
static double seek_pts[8];
static int seek_flags[8], num_seeks;

static int by_time(const void *a, const void *b)
{
    const struct demux_packet *x = a, *y = b;
    if (x->dts != y->dts)
        return x->dts < y->dts ? -1 : 1;
    return x->stream - y->stream;
}

static void make_file(double g, const double *subs, int num_subs)
{
    gop = g;
    num_file = 0;
    for (int n = 0; n < duration * 25; n++) {
        double t = n / 25.0;
        file[num_file++] = (struct demux_packet){.stream = V, .dts = t, .pts = t + 0.08,
            .keyframe = fmod(t + 1e-9, gop) < 1e-6, .len = 1000};
    }
    for (int s = A; s <= A2; s += A2 - A) {
        for (int n = 0; n * 0.032 < duration; n++) {
            file[num_file++] = (struct demux_packet){.stream = s, .dts = n * 0.032,
                .pts = n * 0.032, .keyframe = true, .len = 100};
        }
    }
    for (int n = 0; n < num_subs; n++) {
        file[num_file++] = (struct demux_packet){.stream = S, .dts = subs[n],
            .pts = subs[n], .keyframe = true, .len = 50};
    }
    qsort(file, num_file, sizeof(file[0]), by_time);
    for (int n = 0; n < num_file; n++)
        file[n].pos = n;
    read_pos = num_file;
}

static void lower_seek(struct demuxer *d, double pts, int flags)
{
    assert(num_seeks < 8);
    seek_pts[num_seeks] = pts;
    seek_flags[num_seeks++] = flags;
    if (flags & SEEK_HR) {
        // An exact seek: from the keyframe at or before the time.
        read_pos = 0;
        for (int n = 0; n < num_file; n++) {
            if (file[n].stream == V && file[n].keyframe && file[n].pts <= pts)
                read_pos = n;
        }
        return;
    }
    read_pos = num_file;
    for (int n = 0; n < num_file; n++) {
        if (file[n].dts >= pts) {
            read_pos = n;
            break;
        }
    }
}

static bool lower_read(struct demuxer *d, struct demux_packet **pkt)
{
    if (d->in->interrupted || read_pos >= num_file)
        return false;
    struct demux_packet *dp = malloc(sizeof(*dp));
    *dp = file[read_pos++];
    reads++;
    *pkt = dp;
    return true;
}

static struct demux_stream dss[NUM_STREAMS];
static struct mp_codec_params codecs[NUM_STREAMS] = {
    {"h264"}, {"ac3"}, {"hdmv_pgs_subtitle"}, {"ac3"},
};
static struct sh_stream shs[NUM_STREAMS], *sh_list[NUM_STREAMS];
static struct stream disc;
static struct demux_opts opts = {.sub_preroll_secs = 7};
static struct demuxer d_thread, d_user;
static struct demux_internal in;

static void rig(const demuxer_desc_t *desc, const char *filetype)
{
    for (int n = 0; n < NUM_STREAMS; n++) {
        dss[n] = (struct demux_stream){.selected = n != A2};
        shs[n] = (struct sh_stream){.codec = &codecs[n], .ds = &dss[n],
            .type = n == V ? STREAM_VIDEO : n == S ? STREAM_SUB : STREAM_AUDIO};
        sh_list[n] = &shs[n];
    }
    sub_preroll_reset(&in);
    free(in.sub_preroll.held);
    free(in.sub_preroll.out);
    in = (struct demux_internal){.d_thread = &d_thread, .d_user = &d_user,
        .streams = sh_list, .num_streams = NUM_STREAMS, .max_bytes = 150 << 20};
    d_thread = (struct demuxer){.desc = desc, .filetype = filetype, .in = &in, .stream = &disc};
    disc = (struct stream){0};
    d_user = (struct demuxer){.desc = desc, .in = &in, .opts = &opts};
    opts.sub_preroll_secs = 7;
    num_seeks = 0;
    reads = freed = 0;
}

// execute_seek() of a seek queue_seek() made (player) or the demuxer's own.
static void seek(double pts, int flags, bool player)
{
    in.sub_preroll_seek = player;
    in.sub_preroll_seek_pts = pts;
    int f = flags;
    double low = sub_preroll_start(&in, pts, &f);
    in.d_thread->desc->seek(in.d_thread, low, f);
}

// What the demuxer hands on, per stream, until the end of the file.
struct got {
    double dts[MAX_PKTS];
    bool key[MAX_PKTS];
    int num;
} got[NUM_STREAMS];
static int handed, order_first_video, order_last_sub;

static void drain(int max)
{
    memset(got, 0, sizeof(got));
    handed = 0;
    order_first_video = order_last_sub = -1;
    for (int n = 0; n < max; n++) {
        struct demux_packet *dp = NULL;
        if (!read_lower_packet(&in, &dp))
            break;
        if (!dp)
            continue;
        struct got *g = &got[dp->stream];
        g->dts[g->num] = dp->dts;
        g->key[g->num++] = dp->keyframe;
        if (dp->stream == V && order_first_video < 0)
            order_first_video = handed;
        if (dp->stream == S && g->num == 1)
            order_last_sub = handed;
        handed++;
        free(dp);
    }
}

static bool contiguous(int s)
{
    for (int n = 1; n < got[s].num; n++) {
        double step = s == V ? 0.04 : 0.032;
        if (fabs(got[s].dts[n] - got[s].dts[n - 1] - step) > 1e-6)
            return false;
    }
    return true;
}

static int count_sub(double t)
{
    int c = 0;
    for (int n = 0; n < got[S].num; n++)
        c += fabs(got[S].dts[n] - t) < 1e-9;
    return c;
}

int main(void)
{
    static const double subs[] = {2.0, 9.0, 12.0, 14.0};

    // Into the middle of the subtitle 2.0-9.0, a keyframe every second: the
    // demuxer goes 7 s before the target without the exact flag; what it hands
    // on is the subtitle at 2.0 (first), then the picture from the keyframe at
    // 7.0 and the sound from there on, as an exact seek gives them.
    rig(&demuxer_desc_lavf, "mpegts");
    make_file(1.0, subs, 4);
    seek(7.5, SEEK_HR, true);
    CHECK(num_seeks == 1 && fabs(seek_pts[0] - 0.5) < 1e-9 && seek_flags[0] == 0);
    CHECK(in.sub_preroll.active);
    drain(100000);
    CHECK(got[S].num == 4 && count_sub(2.0) == 1 && count_sub(9.0) == 1 &&
          count_sub(14.0) == 1);
    CHECK(order_last_sub == 0 && order_first_video > 0);
    CHECK(got[V].num > 0 && got[V].key[0] && fabs(got[V].dts[0] - 7.0) < 1e-9);
    CHECK(contiguous(V) && fabs(got[V].dts[got[V].num - 1] - 19.96) < 1e-6);
    CHECK(got[A].num > 0 && got[A].dts[0] >= 7.0 && got[A].dts[0] < 7.032 && contiguous(A));
    // (The track nobody chose: dropped while held; demux.c drops the rest.)
    CHECK(got[A2].num > 0 && got[A2].dts[0] > 7.5);
    CHECK(!in.sub_preroll.active && in.sub_preroll.num_held == 0);
    // Every packet read is handed on or dropped, once.
    CHECK(handed + freed == reads);
    // Held at most a GOP of pictures (and the subtitles), never the stretch.
    CHECK(num_seeks == 1);

    // The target at a keyframe's own time, and one in the GOP's last picture.
    rig(&demuxer_desc_lavf, "mpegts");
    make_file(1.0, subs, 4);
    seek(7.08, SEEK_HR, true);
    drain(100000);
    CHECK(got[V].key[0] && fabs(got[V].dts[0] - 7.0) < 1e-9 && count_sub(2.0) == 1);
    rig(&demuxer_desc_lavf, "mpegts");
    make_file(1.0, subs, 4);
    seek(8.07, SEEK_HR, true);
    drain(100000);
    CHECK(got[V].key[0] && fabs(got[V].dts[0] - 7.0) < 1e-9 && count_sub(2.0) == 1);

    // Near the start: from the start of the file.
    rig(&demuxer_desc_lavf, "mpegts");
    make_file(1.0, subs, 4);
    seek(2.5, SEEK_HR, true);
    drain(100000);
    CHECK(count_sub(2.0) == 1 && got[V].key[0] && fabs(got[V].dts[0] - 2.0) < 1e-9);
    CHECK(handed + freed == reads);

    // The picture comes as its keyframe's held packets do: a long GOP (5 s)
    // held whole, from its keyframe.
    rig(&demuxer_desc_lavf, "mpegts");
    make_file(5.0, subs, 4);
    seek(8.5, SEEK_HR, true);
    drain(100000);
    CHECK(count_sub(2.0) == 1 && count_sub(9.0) == 1);
    CHECK(got[V].key[0] && fabs(got[V].dts[0] - 5.0) < 1e-9 && contiguous(V));
    CHECK(num_seeks == 1 && handed + freed == reads);

    // No keyframe in the stretch read (a keyframe every 10 s, 3 s read): an
    // ordinary exact seek to the target again, nothing handed on twice.
    rig(&demuxer_desc_lavf, "mpegts");
    opts.sub_preroll_secs = 3;
    make_file(10.0, subs, 4);
    seek(7.5, SEEK_HR, true);
    drain(100000);
    CHECK(num_seeks == 2 && fabs(seek_pts[1] - 7.5) < 1e-9 && seek_flags[1] == SEEK_HR);
    CHECK(got[V].key[0] && fabs(got[V].dts[0]) < 1e-9 && contiguous(V));
    CHECK(count_sub(2.0) == 1 && count_sub(9.0) == 1 && got[S].num == 4);
    CHECK(handed + freed == reads);

    // The file ends before the video passes the target: what's held goes on.
    rig(&demuxer_desc_lavf, "mpegts");
    make_file(1.0, subs, 4);
    seek(19.97, SEEK_HR, true);
    drain(100000);
    CHECK(got[V].num == 25 && got[V].key[0] && fabs(got[V].dts[0] - 19.0) < 1e-9);
    CHECK(count_sub(14.0) == 1 && handed + freed == reads);

    // A seek queued while reading the stretch: the read stops there, the new
    // seek frees what was held.
    rig(&demuxer_desc_lavf, "mpegts");
    make_file(1.0, subs, 4);
    seek(7.5, SEEK_HR, true);
    for (int n = 0; n < 50; n++) {
        struct demux_packet *dp = NULL;
        CHECK(read_lower_packet(&in, &dp) && !dp);
    }
    in.interrupted = true;
    struct demux_packet *none = NULL;
    CHECK(!read_lower_packet(&in, &none) && !none && in.sub_preroll.active);
    in.interrupted = false;
    CHECK(in.sub_preroll.num_held > 0);
    seek(3.0, SEEK_HR, true);
    CHECK(freed == 50 && reads == 50);
    drain(100000);
    // (The keyframe decoded at 3.0 is shown at 3.08, after the target.)
    CHECK(count_sub(2.0) == 1 && got[V].key[0] && fabs(got[V].dts[0] - 2.0) < 1e-9);

    // Too much held (a GOP larger than the forward buffer): go on from the
    // keyframe held.
    rig(&demuxer_desc_lavf, "mpegts");
    make_file(10.0, subs, 4);
    in.max_bytes = 30000;
    seek(6.5, SEEK_HR, true);
    drain(100000);
    CHECK(num_seeks == 1 && got[V].key[0] && fabs(got[V].dts[0]) < 1e-9 && contiguous(V));
    CHECK(count_sub(2.0) == 1 && handed + freed == reads);

    // The picture switched off while the stretch is read: nothing to wait for.
    rig(&demuxer_desc_lavf, "mpegts");
    make_file(1.0, subs, 4);
    seek(7.5, SEEK_HR, true);
    for (int n = 0; n < 20; n++) {
        struct demux_packet *dp = NULL;
        read_lower_packet(&in, &dp);
        CHECK(!dp);
    }
    dss[V].selected = false;
    drain(100000);
    CHECK(!in.sub_preroll.active && count_sub(2.0) == 1);
    CHECK(handed + freed == reads);

    // Left alone: Matroska (its own preroll), MP4 (a track index each), the
    // timeline (its pieces do it), no subtitle on, captions only, a keyframe
    // seek, a forward or factor seek, the demuxer's own seeks (refresh, cache
    // joins: in->sub_preroll_seek unset or another time), the preroll off,
    // disc menus, backward playback.
    struct plain_case {
        const demuxer_desc_t *desc;
        const char *type;
        int flags;
        bool player, no_sub, off, nav, back;
        const char *sub_codec;
    } plain[] = {
        {.desc = &demuxer_desc_matroska, .type = "mkv", .flags = SEEK_HR, .player = true},
        {.desc = &demuxer_desc_lavf, .type = "mov,mp4,m4a,3gp,3g2,mj2", .flags = SEEK_HR, .player = true},
        {.desc = &demuxer_desc_timeline, .flags = SEEK_HR, .player = true},
        {.desc = &demuxer_desc_lavf, .type = "mpegts", .flags = SEEK_HR, .player = true, .no_sub = true},
        {.desc = &demuxer_desc_lavf, .type = "mpegts", .flags = SEEK_HR, .player = true, .sub_codec = "eia_608"},
        {.desc = &demuxer_desc_lavf, .type = "mpegts", .flags = 0, .player = true},
        {.desc = &demuxer_desc_lavf, .type = "mpegts", .flags = SEEK_HR | SEEK_FORWARD, .player = true},
        {.desc = &demuxer_desc_lavf, .type = "mpegts", .flags = SEEK_HR | SEEK_FACTOR, .player = true},
        {.desc = &demuxer_desc_lavf, .type = "mpegts", .flags = SEEK_HR, .player = false},
        {.desc = &demuxer_desc_lavf, .type = "mpegts", .flags = SEEK_HR, .player = true, .off = true},
        {.desc = &demuxer_desc_lavf, .type = "mpegts", .flags = SEEK_HR, .player = true, .nav = true},
        {.desc = &demuxer_desc_lavf, .type = "mpegts", .flags = SEEK_HR, .player = true, .back = true},
    };
    for (int i = 0; i < sizeof(plain) / sizeof(plain[0]); i++) {
        struct plain_case *c = &plain[i];
        rig(c->desc, c->type);
        make_file(1.0, subs, 4);
        dss[S].selected = !c->no_sub;
        if (c->sub_codec)
            codecs[S].codec = c->sub_codec;
        opts.sub_preroll_secs = c->off ? 0 : 7;
        in.nav_active = c->nav;
        in.back_demuxing = c->back;
        int before = failures;
        seek(7.5, c->flags, c->player);
        CHECK(!in.sub_preroll.active);
        CHECK(num_seeks == 1 && fabs(seek_pts[0] - 7.5) < 1e-9 && seek_flags[0] == c->flags);
        drain(100000);
        CHECK(handed == reads && freed == 0);
        codecs[S].codec = "hdmv_pgs_subtitle";
        if (failures != before)
            printf("(left alone, case %d)\n", i);
    }
    // A disc: its titles are read back as any file; a menu (whose seeks are
    // program skips), a still, a jump the disc made itself, or a stream that
    // gives no state are left to it. A jump that waits for playback to reach
    // it (0440) is none of a seek's business, if the disc can go back.
    for (int i = 0; i < 7; i++) {
        rig(&demuxer_desc_lavf, "mpeg");
        make_file(1.0, subs, 4);
        in.nav_active = true;
        disc = (struct stream){.answers = i != 4, .nav = {.nav_active = true,
            .menu_active = i == 1, .still_active = i == 2, .drain_pending = i == 3 || i >= 5,
            .jump_waits = i >= 5, .can_return = i == 5}};
        int before = failures;
        seek(7.5, SEEK_HR, true);
        if (i == 0 || i == 5) {
            CHECK(in.sub_preroll.active && fabs(seek_pts[0] - 0.5) < 1e-9 && seek_flags[0] == 0);
            drain(100000);
            CHECK(count_sub(2.0) == 1 && got[V].key[0] && fabs(got[V].dts[0] - 7.0) < 1e-9);
            CHECK(handed + freed == reads);
        } else {
            CHECK(!in.sub_preroll.active && num_seeks == 1 && fabs(seek_pts[0] - 7.5) < 1e-9 &&
                  seek_flags[0] == SEEK_HR);
            drain(100000);
            CHECK(handed == reads && freed == 0);
        }
        if (failures != before)
            printf("(disc, case %d)\n", i);
    }

    // Not before the start: a target less than the preroll from 0 reads from
    // 0 (a disc takes no time before its title); a negative one goes on back.
    rig(&demuxer_desc_lavf, "mpegts");
    make_file(1.0, subs, 4);
    seek(3.5, SEEK_HR, true);
    CHECK(in.sub_preroll.active && num_seeks == 1 && seek_pts[0] == 0);
    drain(100000);
    CHECK(count_sub(2.0) == 1 && got[V].key[0] && fabs(got[V].dts[0] - 3.0) < 1e-9);
    CHECK(handed + freed == reads);
    rig(&demuxer_desc_lavf, "mpegts");
    make_file(1.0, subs, 4);
    int nf = SEEK_HR;
    in.sub_preroll_seek = true;
    in.sub_preroll_seek_pts = -1.0;
    CHECK(fabs(sub_preroll_start(&in, -1.0, &nf) - -8.0) < 1e-9 && nf == 0);
    sub_preroll_reset(&in);

    // A demuxer's own seek at the very time of a player's that is pending in
    // name only: once execute_seek() has taken it, it's gone.
    rig(&demuxer_desc_lavf, "mpegts");
    make_file(1.0, subs, 4);
    seek(7.5, SEEK_HR, true);
    CHECK(!in.sub_preroll_seek);
    int f = SEEK_HR;
    sub_preroll_start(&in, 7.5, &f);
    CHECK(!in.sub_preroll.active && f == SEEK_HR);

    sub_preroll_reset(&in);
    free(in.sub_preroll.held);
    free(in.sub_preroll.out);
    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("subtitle preroll: all checks passed\n");
    return 0;
}
