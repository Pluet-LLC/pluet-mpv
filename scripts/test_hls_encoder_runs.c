// HLS playlists of a server that converts a stream as it is asked for it and
// starts an encoder for each segment it has not made (Emby): the fragments of
// a run start a clock at 0, and only the initialization section the server
// serves while that run goes says where it starts (an empty edit); the next
// run replaces it, segments made before stay as they were made, and the first
// segment is always a run's start at 0 (FFmpeg patch 0320). The test is that
// server, behind the demuxer's io_open: every packet has to come out at its
// place in the film, read through (the server starts a run again at the
// second segment, as Emby does), after the player's warm-up has started a run
// far into the film before the demuxer opens (a quality switch), after seeks
// to segments not made yet, and back into segments made by runs before. A
// server whose fragments carry their own time (Jellyfin) has its section asked
// for no more often than without the patch.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libavformat/avformat.h"
#include "libavutil/intreadwrite.h"
#include "libavutil/mem.h"

#define SEGMENTS 40
#define GOP      48             // frames in a segment
#define DUR      3750           // of a frame, 90 kHz: 24 per second, 2 s segments
#define ADUR     1800           // of an audio packet (20 ms)
#define PREROLL  45000          // a run's sound starts 0.5 s before its picture
#define MOVIE_TS 1000           // the movie time scale (empty edits in ms)

static int failures;
static int emby;                // else: the fragments carry their own time

static void die(const char *what) { fprintf(stderr, "%s\n", what); exit(2); }
static void check(int ok, const char *what, const char *name, double a, double b)
{
    if (!ok && failures++ < 30)
        fprintf(stderr, "FAIL %s: %s (%.4f, %.4f)\n", name, what, a, b);
}

// H.264 as far as a parser looks (as in test_hls_init_section.c)
static uint8_t bits[128];
static int nb_bits;
static void u(int n, unsigned v)
{
    for (; n-- > 0; nb_bits++)
        bits[nb_bits >> 3] |= (v >> n & 1) << (7 - (nb_bits & 7));
}
static void ue(unsigned v)
{
    int n = 0;

    for (; (v + 1) >> (n + 1); n++)
        ;
    u(n, 0);
    u(n + 1, v + 1);
}
static int nal(uint8_t *out, int header)
{
    int size, n = 0, zeros = 0;

    u(1, 1);
    size = (nb_bits + 7) >> 3;
    out[n++] = 0, out[n++] = 0, out[n++] = 0, out[n++] = 1, out[n++] = header;
    for (int i = 0; i < size; i++) {
        if (zeros >= 2 && bits[i] <= 3)
            out[n++] = 3, zeros = 0;
        zeros = bits[i] ? 0 : zeros + 1;
        out[n++] = bits[i];
    }
    memset(bits, 0, sizeof(bits));
    nb_bits = 0;
    return n;
}
static int parameter_sets(uint8_t *out)
{
    int n;

    u(8, 66), u(8, 0), u(8, 30), ue(0);
    ue(4), ue(2), ue(1), u(1, 0);
    ue(3), ue(3), u(1, 1), u(1, 1), u(1, 0);
    u(1, 1);
    u(1, 0), u(1, 0), u(1, 0), u(1, 0);
    u(1, 1), u(32, DUR), u(32, 180000), u(1, 1);
    u(1, 0), u(1, 0), u(1, 0), u(1, 0);
    n = nal(out, 0x67);
    ue(0), ue(0), u(1, 0), u(1, 0), ue(0), ue(0), ue(0), u(1, 0), u(2, 0);
    ue(0), ue(0), ue(0), u(1, 0), u(1, 0), u(1, 0);
    return n + nal(out + n, 0x68);
}
static int picture(uint8_t *out, int n)
{
    int size = n ? 0 : parameter_sets(out);

    ue(0), ue(n ? 5 : 7), ue(0), u(8, n & 255);
    if (!n)
        ue(0);
    u(32, 0x55555555);
    return size + nal(out + size, n ? 0x41 : 0x65);
}

// A muxer whose header (the initialization section) is in a dynamic buffer
static AVFormatContext *muxer(void)
{
    AVFormatContext *mux = NULL;
    AVDictionary *opts = NULL;

    if (avformat_alloc_output_context2(&mux, NULL, "mp4", NULL) < 0)
        die("no muxer");
    AVStream *v = avformat_new_stream(mux, NULL), *a = avformat_new_stream(mux, NULL);
    v->time_base = a->time_base = (AVRational){1, 90000};
    v->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    v->codecpar->codec_id = AV_CODEC_ID_H264;
    v->codecpar->extradata = av_mallocz(256 + AV_INPUT_BUFFER_PADDING_SIZE);
    v->codecpar->extradata_size = parameter_sets(v->codecpar->extradata);
    v->codecpar->width = v->codecpar->height = 64;
    a->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
    a->codecpar->codec_id = AV_CODEC_ID_MP2;
    a->codecpar->sample_rate = 48000;
    a->codecpar->frame_size = 960;
    av_channel_layout_default(&a->codecpar->ch_layout, 2);
    mux->avoid_negative_ts = 0;
    mux->max_delay = 0;
    av_dict_set(&opts, "movflags", "frag_custom+empty_moov+default_base_moof+frag_discont", 0);
    av_dict_set(&opts, "use_editlist", "0", 0);
    av_dict_set_int(&opts, "video_track_timescale", 90000, 0);
    avio_open_dyn_buf(&mux->pb);
    if (avformat_write_header(mux, &opts) < 0)
        die("cannot write the header");
    av_dict_free(&opts);
    return mux;
}

static void put(AVFormatContext *mux, AVPacket *pkt, int audio, int64_t ts, int dur, int n)
{
    uint8_t data[512] = { 0 };
    int size = audio ? 24 : picture(data, n % GOP);

    av_new_packet(pkt, size);
    memcpy(pkt->data, data, size);
    pkt->pts = pkt->dts = ts;
    pkt->duration = dur;
    pkt->flags = audio || !(n % GOP) ? AV_PKT_FLAG_KEY : 0;
    pkt->stream_index = audio;
    if (av_write_frame(mux, pkt) < 0)
        die("cannot write a packet");
    av_packet_unref(pkt);
}

// Where a run's picture and sound start (90 kHz)
static int64_t run_video(int run) { return (int64_t)run * GOP * DUR; }
static int64_t run_audio(int run) { return run ? run_video(run) - PREROLL : 0; }

// An edit list at the start of every trak: (empty, -1) when there is one,
// then (0, 0)
static int with_edits(const uint8_t *in, int len, uint8_t *out, const int64_t *empty, int *trak)
{
    int n = 0;

    while (len >= 8) {
        int size = AV_RB32(in);
        uint32_t type = AV_RB32(in + 4);

        if (size < 8 || size > len)
            die("a box");
        if (type == MKBETAG('m','o','o','v') || type == MKBETAG('t','r','a','k')) {
            int at = n, t = type == MKBETAG('t','r','a','k') ? (*trak)++ : -1;

            n += 8;
            if (t >= 0) {
                int count = empty[t] > 0 ? 2 : 1;

                AV_WB32(out + n, 16 + 8 + 12 * count), AV_WB32(out + n + 4, MKBETAG('e','d','t','s'));
                AV_WB32(out + n + 8, 16 + 12 * count), AV_WB32(out + n + 12, MKBETAG('e','l','s','t'));
                AV_WB32(out + n + 16, 0), AV_WB32(out + n + 20, count);
                n += 24;
                if (count == 2) {
                    AV_WB32(out + n, empty[t]), AV_WB32(out + n + 4, 0xFFFFFFFF), AV_WB32(out + n + 8, 1 << 16);
                    n += 12;
                }
                AV_WB32(out + n, 0), AV_WB32(out + n + 4, 0), AV_WB32(out + n + 8, 1 << 16);
                n += 12;
            }
            n += with_edits(in + 8, size - 8, out + n, empty, trak);
            AV_WB32(out + at, n - at), AV_WB32(out + at + 4, type);
        } else {
            memcpy(out + n, in, size);
            n += size;
        }
        in += size, len -= size;
    }
    return n;
}

static uint8_t *init_of(int run, int *len)
{
    AVFormatContext *mux = muxer();
    uint8_t *buf, *out;
    int64_t empty[2] = { 0 };
    int size, trak = 0;

    size = avio_close_dyn_buf(mux->pb, &buf);
    mux->pb = NULL;
    avformat_free_context(mux);
    if (emby) {
        empty[0] = run_video(run) * MOVIE_TS / 90000;
        empty[1] = run_audio(run) * MOVIE_TS / 90000;
    }
    out = av_malloc(size + 256);
    *len = with_edits(buf, size, out, empty, &trak);
    av_free(buf);
    return out;
}

// Segment k as run `run` makes it: its picture from its place, its sound from
// its place (from the run's start, for its first segment), on the run's clock
static uint8_t *segment_of(int run, int k, int *len)
{
    AVFormatContext *mux = muxer();
    AVPacket *pkt = av_packet_alloc();
    uint8_t *buf, *junk;
    int64_t v0 = emby ? run_video(run) : 0, a0 = emby ? run_audio(run) : 0;
    int64_t to = run_video(k + 1), an = emby && k == run ? run_audio(run) : run_video(k);

    avio_close_dyn_buf(mux->pb, &junk);
    av_free(junk);
    avio_open_dyn_buf(&mux->pb);
    for (int i = 0; i < GOP; i++) {
        int n = k * GOP + i;

        put(mux, pkt, 0, (int64_t)n * DUR - v0, DUR, n);
        for (; an < (int64_t)(n + 1) * DUR && an < to; an += ADUR)
            put(mux, pkt, 1, an - a0, ADUR, 0);
    }
    av_write_frame(mux, NULL);
    *len = avio_close_dyn_buf(mux->pb, &buf);
    avio_open_dyn_buf(&mux->pb);
    av_write_trailer(mux);
    avio_close_dyn_buf(mux->pb, &junk);
    av_free(junk);
    mux->pb = NULL;
    av_packet_free(&pkt);
    avformat_free_context(mux);
    return buf;
}

// The server: the segments it has made, the run going on, and whether that
// run is the one an initialization request started (Emby: it makes the
// first segment only)
static struct { uint8_t *data; int len; } disk[SEGMENTS];
static int current = -1, made = -1, probe_run, init_asks;
// The player stops a read (a seek, Back) as the server starts its encoder
// again: the segment's read breaks off, and every read after it, until the
// player has done
static int interrupted, break_at = -1, break_late;
// The server answers the section with this many bytes of zeros (one that
// does not read), while it is set
static int bad_init;
static int interrupt_cb(void *opaque) { return interrupted; }

static void server_reset(void)
{
    for (int k = 0; k < SEGMENTS; k++)
        av_freep(&disk[k].data);
    current = made = -1;
    probe_run = 0;
    init_asks = 0;
    interrupted = 0;
    break_at = -1;
    break_late = 0;
    bad_init = 0;
}

static uint8_t *serve(const char *url, int *len)
{
    const char *name = strrchr(url, '/') ? strrchr(url, '/') + 1 : url;
    int k;

    if (!strcmp(name, "main.m3u8")) {
        char *text = av_malloc(8192);

        snprintf(text, 8192, "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:2\n#EXT-X-PLAYLIST-TYPE:VOD\n"
                 "#EXT-X-MEDIA-SEQUENCE:0\n#EXT-X-MAP:URI=\"init.mp4\"\n");
        for (k = 0; k < SEGMENTS; k++)
            snprintf(text + strlen(text), 100, "#EXTINF:%.4f,\n%d.mp4\n", GOP * DUR / 90000.0, k);
        strcat(text, "#EXT-X-ENDLIST\n");
        *len = strlen(text);
        return (uint8_t *)text;
    }
    if (!strcmp(name, "init.mp4") && bad_init) {
        init_asks++;
        *len = bad_init;
        return av_mallocz(bad_init);
    }
    if (!strcmp(name, "init.mp4")) {
        init_asks++;
        if (current < 0) {
            current = 0, made = 0, probe_run = 1;
            disk[0].data = segment_of(0, 0, &disk[0].len);
        }
        return init_of(emby ? current : 0, len);
    }
    k = atoi(name);
    if (k < 0 || k >= SEGMENTS)
        die("no such segment");
    if (!disk[k].data) {
        if (!emby || (current >= 0 && !probe_run && k == made + 1))
            made = k;
        else
            current = k, made = k, probe_run = 0;
        disk[k].data = segment_of(emby ? current : 0, k, &disk[k].len);
    }
    *len = disk[k].len;
    return av_memdup(disk[k].data, disk[k].len);
}

struct mem { uint8_t *data; int len, pos, breaks; };
// Where a segment's first moof ends: what is read to place it
static int moof_end(const uint8_t *p, int len)
{
    for (int at = 0; at + 8 <= len && AV_RB32(p + at) >= 8; at += AV_RB32(p + at))
        if (AV_RB32(p + at + 4) == MKBETAG('m','o','o','f'))
            return at + AV_RB32(p + at);
    return 1;
}
static int mem_read(void *opaque, uint8_t *buf, int size)
{
    struct mem *m = opaque;
    int n = FFMIN(size, m->len - m->pos);

    if (interrupted)
        return AVERROR_EXIT;
    if (m->breaks && m->pos >= m->breaks) {
        // (Its encoder is started again meanwhile, for the next segment.)
        m->breaks = 0;
        interrupted = 1;
        current = made = FFMIN(made + 1, SEGMENTS - 1);
        probe_run = 0;
        return AVERROR_EXIT;
    }
    if (n <= 0)
        return AVERROR_EOF;
    memcpy(buf, m->data + m->pos, n);
    m->pos += n;
    return n;
}
static int64_t mem_seek(void *opaque, int64_t offset, int whence)
{
    struct mem *m = opaque;

    if (whence == AVSEEK_SIZE)
        return m->len;
    if (whence == SEEK_CUR)
        offset += m->pos;
    else if (whence == SEEK_END)
        offset += m->len;
    if (offset < 0 || offset > m->len)
        return AVERROR(EINVAL);
    return m->pos = offset;
}
static int io_open(AVFormatContext *s, AVIOContext **pb, const char *url, int flags, AVDictionary **opts)
{
    const char *name = strrchr(url, '/') ? strrchr(url, '/') + 1 : url;
    int size = 4096;
    struct mem *m;
    uint8_t *buf;

    // (Before anything is allocated: an open refused while the read is
    // broken off has no io_close to free it.)
    if (interrupted)
        return AVERROR_EXIT;
    if (!(m = av_mallocz(sizeof(*m))))
        die("out of memory");
    m->data = serve(url, &m->len);
    if (break_at >= 0 && atoi(name) == break_at && strcmp(name, "init.mp4")) {
        // In what is read to place it, or after: as the demuxer opens again
        m->breaks = break_late ? moof_end(m->data, m->len) : 1, break_at = -1;
        size = 16;
    }
    if (!(buf = av_malloc(size)) || !(*pb = avio_alloc_context(buf, size, 0, m, mem_read, NULL, mem_seek)))
        die("out of memory");
    return 0;
}
static int io_close(AVFormatContext *s, AVIOContext *pb)
{
    struct mem *m = pb->opaque;

    av_free(m->data);
    av_free(m);
    av_freep(&pb->buffer);
    avio_context_free(&pb);
    return 0;
}

static AVFormatContext *open_(void)
{
    AVFormatContext *f = avformat_alloc_context();
    AVDictionary *opts = NULL;

    f->io_open = io_open;
    f->io_close2 = io_close;
    f->interrupt_callback.callback = interrupt_cb;
    av_dict_set(&opts, "allowed_extensions", "ALL", 0);
    av_dict_set(&opts, "extension_picky", "0", 0);
    if (avformat_open_input(&f, "/server/main.m3u8", NULL, &opts) < 0)
        die("cannot open the playlist");
    av_dict_free(&opts);
    return f;
}

static double sec(AVFormatContext *f, AVPacket *pkt) { return pkt->pts * av_q2d(f->streams[pkt->stream_index]->time_base); }
static int is_video(AVFormatContext *f, AVPacket *pkt) { return f->streams[pkt->stream_index]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO; }

// Read n frames from where the demuxer is: each has to be the next one, the
// first frame `first`; the first sound no more than the pre-roll before it
static void read_frames(AVFormatContext *f, int first, int n, const char *name, const char *what)
{
    AVPacket *pkt = av_packet_alloc();
    const double frame = DUR / 90000.0;
    int got = 0;
    double audio = -1;

    while (got < n && av_read_frame(f, pkt) >= 0) {
        if (is_video(f, pkt)) {
            check(fabs(sec(f, pkt) - (first + got) * frame) < 0.0015, what, name, sec(f, pkt), (first + got) * frame);
            if (!got && audio >= 0)
                check(audio > sec(f, pkt) - PREROLL / 90000.0 - 0.0015 && audio < sec(f, pkt) + 0.05,
                      "the sound isn't with the picture", name, audio, sec(f, pkt));
            got++;
        } else if (audio < 0) {
            audio = sec(f, pkt);
        }
        av_packet_unref(pkt);
    }
    check(got == n, "frames", name, got, n);
    av_packet_free(&pkt);
}

static void seek_to(AVFormatContext *f, int k, double into, const char *name)
{
    int stream = av_find_best_stream(f, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    double t = (k * GOP + into * GOP) * DUR / 90000.0;
    char what[64];

    if (av_seek_frame(f, stream, llrint(t / av_q2d(f->streams[stream]->time_base)), AVSEEK_FLAG_BACKWARD) < 0)
        die("cannot seek");
    snprintf(what, sizeof(what), "a frame after a seek to %d", k);
    read_frames(f, k * GOP, GOP + GOP / 2, name, what);
}

static void test(void)
{
    const char *name = emby ? "encoder runs" : "own time";
    AVFormatContext *f;
    int len;

    // Read through, from the start
    server_reset();
    f = open_();
    read_frames(f, 0, SEGMENTS * GOP, name, "a frame read through isn't in its place");
    avformat_close_input(&f);

    // A run far into the film before the demuxer opens (the player's warm-up
    // for a quality switch asks for the first segments and the one at the
    // place), then the seek to the place
    server_reset();
    av_free(serve("/server/init.mp4", &len));
    av_free(serve("/server/0.mp4", &len));
    av_free(serve("/server/1.mp4", &len));
    av_free(serve("/server/25.mp4", &len));
    f = open_();
    read_frames(f, 0, 3, name, "the first frame after the warm-up");
    seek_to(f, 25, 0.4, name);
    avformat_close_input(&f);

    // Seeks: to segments not made, back into ones made by runs before, at
    // their start and in their middle; and with a fresh demuxer
    server_reset();
    f = open_();
    read_frames(f, 0, 1, name, "the first frame");
    seek_to(f, 10, 0.5, name);
    read_frames(f, 11 * GOP + GOP / 2, 2 * GOP, name, "a frame read on after a seek");
    seek_to(f, 30, 0.1, name);
    seek_to(f, 11, 0.7, name);
    seek_to(f, 10, 0.2, name);
    seek_to(f, 30, 0.9, name);
    seek_to(f, 5, 0.3, name);
    avformat_close_input(&f);
    f = open_();
    read_frames(f, 0, 1, name, "the first frame, opened again");
    seek_to(f, 12, 0.3, name);
    avformat_close_input(&f);

    // A read broken off in a segment as its encoder starts again (Back, or
    // a seek, while the server restarts it), where the segment is placed or
    // after, as the demuxer opens again for its section: the demuxer gives
    // the error, then plays on after the next seek
    for (int late = 0; late < 2; late++) {
        int stream, reads = 0, ret = 0;
        AVPacket *pkt = av_packet_alloc();

        server_reset();
        f = open_();
        read_frames(f, 0, 3, name, "the first frame");
        stream = av_find_best_stream(f, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
        break_at = 20, break_late = late;
        if (av_seek_frame(f, stream, llrint(20 * GOP * DUR / 90000.0 / av_q2d(f->streams[stream]->time_base)),
                          AVSEEK_FLAG_BACKWARD) < 0)
            die("cannot seek");
        while (reads++ < 10 * GOP && (ret = av_read_frame(f, pkt)) >= 0)
            av_packet_unref(pkt);
        check(ret < 0, "a broken read went on", name, ret, late);
        for (int i = 0; i < 3; i++)
            check(av_read_frame(f, pkt) < 0, "a read after a broken one gave a frame", name, i, late);
        av_packet_free(&pkt);
        interrupted = 0;
        seek_to(f, 26, 0.3, name);
        seek_to(f, 8, 0.6, name);
        avformat_close_input(&f);
    }

    // A section that does not read when the demuxer opens again for it (a
    // broken or hostile server): there is no demuxer for the playlist then
    // (FFmpeg 0314/0320 keep it so until the next read opens it again). The
    // reads give the error, a seek in that state is taken as any other, and
    // once the server answers right the playlist plays on from the seek.
    {
        int stream, reads = 0, ret = 0;
        AVPacket *pkt = av_packet_alloc();

        server_reset();
        f = open_();
        read_frames(f, 0, 3, name, "the first frame");
        stream = av_find_best_stream(f, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
        bad_init = 1024;
        if (av_seek_frame(f, stream, llrint(30 * GOP * DUR / 90000.0 / av_q2d(f->streams[stream]->time_base)),
                          AVSEEK_FLAG_BACKWARD) < 0)
            die("cannot seek");
        while (reads++ < 10 * GOP && (ret = av_read_frame(f, pkt)) >= 0)
            av_packet_unref(pkt);
        check(ret < 0, "a section that does not read went on", name, ret, 0);
        for (int i = 0; i < 3; i++)
            check(av_read_frame(f, pkt) < 0, "a read with no section gave a frame", name, i, 0);
        // Seeks while there is no demuxer, the section still bad, then good
        if (av_seek_frame(f, stream, llrint(14 * GOP * DUR / 90000.0 / av_q2d(f->streams[stream]->time_base)),
                          AVSEEK_FLAG_BACKWARD) < 0)
            die("cannot seek");
        check(av_read_frame(f, pkt) < 0, "a read with the section still bad gave a frame", name, 0, 0);
        av_packet_unref(pkt);
        av_packet_free(&pkt);
        bad_init = 0;
        seek_to(f, 22, 0.3, name);
        seek_to(f, 6, 0.6, name);
        avformat_close_input(&f);
    }

    // Its own time: the section once at the opening and once for each seek
    if (!emby) {
        server_reset();
        f = open_();
        read_frames(f, 0, 3 * GOP, name, "a frame");
        seek_to(f, 20, 0.5, name);
        seek_to(f, 2, 0.5, name);
        check(init_asks == 3, "the section was asked for more often", name, init_asks, 3);
        avformat_close_input(&f);
    }
}

int main(int argc, char **argv)
{
    av_log_set_level(argc > 1 ? AV_LOG_VERBOSE : AV_LOG_FATAL);
    for (emby = 0; emby < 2; emby++)
        test();
    server_reset();
    if (failures)
        printf("%d failures\n", failures);
    else
        printf("ok\n");
    return failures > 0;
}
