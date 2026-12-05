// The last segment of a VOD playlist of fragments with an initialization
// section that a server never serves (Emby lists segments up to the next whole
// segment length past the film's end, and the last may hold nothing: its
// request is never answered). FFmpeg patch 0321: asked for once the segments
// before it were read to their ends (not before: a request for the next
// segment waits for its answer before the current one is read), an answer that
// does not come in 10 s ends the stream there, with every frame before it
// given out. A last segment that comes, even late, is read; an event playlist,
// or a last segment sought into, waits as long as the server does. The test is
// that server, behind the demuxer's io_open.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libavformat/avformat.h"
#include "libavutil/intreadwrite.h"
#include "libavutil/mem.h"
#include "libavutil/time.h"

#define SEGMENTS 6
#define LAST     (SEGMENTS - 1)
#define GOP      48             // frames in a segment
#define DUR      3750           // of a frame, 90 kHz: 24 per second, 2 s segments
#define ADUR     1800           // of an audio packet (20 ms)

static int failures;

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

static uint8_t *init_of(int *len)
{
    AVFormatContext *mux = muxer();
    uint8_t *buf;

    *len = avio_close_dyn_buf(mux->pb, &buf);
    mux->pb = NULL;
    avformat_free_context(mux);
    return buf;
}

// Segment k, its fragments on the film's clock
static uint8_t *segment_of(int k, int *len)
{
    AVFormatContext *mux = muxer();
    AVPacket *pkt = av_packet_alloc();
    uint8_t *buf, *junk;
    int64_t an = (int64_t)k * GOP * DUR, to = (int64_t)(k + 1) * GOP * DUR;

    avio_close_dyn_buf(mux->pb, &junk);
    av_free(junk);
    avio_open_dyn_buf(&mux->pb);
    for (int i = 0; i < GOP; i++) {
        int n = k * GOP + i;

        put(mux, pkt, 0, (int64_t)n * DUR, DUR, n);
        for (; an < (int64_t)(n + 1) * DUR && an < to; an += ADUR)
            put(mux, pkt, 1, an, ADUR, 0);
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

// The server: whether the last segment is never served (it gives up waiting
// itself after `gives_up` s) or served after `late` s, and whether the
// playlist is an event's
enum { SERVED, NEVER };
static int last_mode, event;
static double late, gives_up;
// What the server saw: the requests for the last segment, when the first came,
// how long it was held, whether it was asked for before the one before it was
// read to its end, and whether the player gave up on it
static int last_asks, asked_early, cut;
static int64_t asked_at;
static double held;
static int read_to_end[SEGMENTS];

static void server_reset(int mode, int ev, double l, double g)
{
    last_mode = mode, event = ev, late = l, gives_up = g;
    last_asks = asked_early = cut = 0;
    asked_at = 0;
    held = 0;
    memset(read_to_end, 0, sizeof(read_to_end));
}

static uint8_t *serve(AVFormatContext *s, const char *url, int *len, int *ret)
{
    const char *name = strrchr(url, '/') ? strrchr(url, '/') + 1 : url;
    int k;

    *ret = 0;
    if (!strcmp(name, "main.m3u8")) {
        char *text = av_malloc(8192);

        snprintf(text, 8192, "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:2\n#EXT-X-PLAYLIST-TYPE:%s\n"
                 "#EXT-X-MEDIA-SEQUENCE:0\n#EXT-X-MAP:URI=\"init.mp4\"\n", event ? "EVENT" : "VOD");
        for (k = 0; k < SEGMENTS; k++)
            snprintf(text + strlen(text), 100, "#EXTINF:%.4f,\n%d.mp4\n", GOP * DUR / 90000.0, k);
        strcat(text, "#EXT-X-ENDLIST\n");
        *len = strlen(text);
        return (uint8_t *)text;
    }
    if (!strcmp(name, "init.mp4"))
        return init_of(len);
    k = atoi(name);
    if (k < 0 || k >= SEGMENTS)
        die("no such segment");
    if (k == LAST) {
        int64_t start = av_gettime_relative();
        double wait = last_mode == NEVER ? gives_up : late;

        if (!last_asks++)
            asked_at = start;
        asked_early |= !read_to_end[LAST - 1];
        // The answer waits, as a server's does, while the player lets it
        while ((av_gettime_relative() - start) / 1e6 < wait) {
            if (s->interrupt_callback.callback && s->interrupt_callback.callback(s->interrupt_callback.opaque)) {
                cut = 1;
                held = (av_gettime_relative() - start) / 1e6;
                *ret = AVERROR_EXIT;
                return NULL;
            }
            av_usleep(10000);
        }
        held = (av_gettime_relative() - start) / 1e6;
        if (last_mode == NEVER) {
            *ret = AVERROR(ETIMEDOUT);
            return NULL;
        }
    }
    return segment_of(k, len);
}

struct mem { uint8_t *data; int len, pos, k; };
static int mem_read(void *opaque, uint8_t *buf, int size)
{
    struct mem *m = opaque;
    int n = FFMIN(size, m->len - m->pos);

    if (n <= 0) {
        if (m->k >= 0)
            read_to_end[m->k] = 1;
        return AVERROR_EOF;
    }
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
    struct mem *m = av_mallocz(sizeof(*m));
    const char *name = strrchr(url, '/') ? strrchr(url, '/') + 1 : url;
    uint8_t *buf;
    int ret;

    m->k = strstr(name, ".mp4") && strcmp(name, "init.mp4") ? atoi(name) : -1;
    m->data = serve(s, url, &m->len, &ret);
    if (ret < 0) {
        av_free(m);
        return ret;
    }
    buf = av_malloc(4096);
    *pb = avio_alloc_context(buf, 4096, 0, m, mem_read, NULL, mem_seek);
    return *pb ? 0 : AVERROR(ENOMEM);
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
    av_dict_set(&opts, "extension_picky", "0", 0);
    // A player's HTTP: the next segment asked for as one is read
    av_dict_set(&opts, "http_multiple", "1", 0);
    av_dict_set(&opts, "http_persistent", "0", 0);
    if (avformat_open_input(&f, "http://server/main.m3u8", NULL, &opts) < 0)
        die("cannot open the playlist");
    av_dict_free(&opts);
    return f;
}

static double sec(AVFormatContext *f, AVPacket *pkt) { return pkt->pts * av_q2d(f->streams[pkt->stream_index]->time_base); }
static int is_video(AVFormatContext *f, AVPacket *pkt) { return f->streams[pkt->stream_index]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO; }

// Reads to the end from frame `first`: how many frames came, each in its place
static int read_to_eof(AVFormatContext *f, int first, const char *name, int *end)
{
    AVPacket *pkt = av_packet_alloc();
    const double frame = DUR / 90000.0;
    int got = 0, ret;

    while ((ret = av_read_frame(f, pkt)) >= 0) {
        if (is_video(f, pkt)) {
            check(fabs(sec(f, pkt) - (first + got) * frame) < 0.0015, "a frame isn't in its place", name,
                  sec(f, pkt), (first + got) * frame);
            got++;
        }
        av_packet_unref(pkt);
    }
    *end = ret;
    av_packet_free(&pkt);
    return got;
}

static void read_through(int mode, int ev, double l, double g, const char *name, int frames, double min, double max)
{
    AVFormatContext *f;
    int end, got;
    int64_t start = av_gettime_relative();

    server_reset(mode, ev, l, g);
    f = open_();
    got = read_to_eof(f, 0, name, &end);
    check(got == frames, "frames read", name, got, frames);
    check(end == AVERROR_EOF, "the stream doesn't end as a stream ends", name, end, AVERROR_EOF);
    check(last_asks >= 1, "the last segment was never asked for", name, last_asks, 1);
    check(held >= min && held <= max, "the wait for the last segment", name, held, min);
    // (An event playlist's is asked for as upstream asks, and again.)
    if (!ev) {
        check(!asked_early, "the last segment was asked for before the one before it was read", name, asked_early, 0);
        check((av_gettime_relative() - start) / 1e6 < max + 5, "the time it took", name,
              (av_gettime_relative() - start) / 1e6, max + 5);
    }
    avformat_close_input(&f);
}

int main(int argc, char **argv)
{
    av_log_set_level(argc > 1 ? AV_LOG_VERBOSE : AV_LOG_FATAL);

    // Never served: every frame before it, then the end, 10 s after it was
    // asked for (the server would have held it 30 s)
    read_through(NEVER, 0, 0, 30, "never served", LAST * GOP, 9.9, 11);
    check(cut, "the player didn't stop waiting for the last segment", "never served", cut, 1);
    // Served at once (Jellyfin), and served late: all of it
    read_through(SERVED, 0, 0, 0, "served", SEGMENTS * GOP, 0, 0.5);
    read_through(SERVED, 0, 3, 0, "served late", SEGMENTS * GOP, 2.9, 3.5);
    check(!cut, "the player stopped waiting for a last segment that came", "served late", cut, 0);
    // An event playlist: waited for as long as the server holds it
    read_through(NEVER, 1, 0, 12, "event playlist", LAST * GOP, 11.9, 12.5);
    check(!cut, "the player stopped waiting in an event playlist", "event playlist", cut, 0);

    // Sought into: the ones before it were not read here, so it is waited for
    {
        AVFormatContext *f;
        int end, got, stream;
        double t = LAST * GOP * DUR / 90000.0 + 0.2;

        server_reset(NEVER, 0, 0, 12);
        f = open_();
        stream = av_find_best_stream(f, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
        if (av_seek_frame(f, stream, llrint(t / av_q2d(f->streams[stream]->time_base)), AVSEEK_FLAG_BACKWARD) < 0)
            die("cannot seek");
        got = read_to_eof(f, LAST * GOP, "sought into", &end);
        check(!got, "frames after a seek into a segment never served", "sought into", got, 0);
        check(!cut && held >= 11.9, "the player stopped waiting after a seek into the last segment", "sought into",
              held, 12);
        avformat_close_input(&f);
    }

    if (failures)
        printf("%d failures\n", failures);
    else
        printf("ok\n");
    return failures > 0;
}
