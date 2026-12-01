// HLS playlists whose later segments have another EXT-X-MAP than the first
// (FFmpeg patch 0314), through the patched hls and mov demuxers. The test writes
// three pieces of three segments as fragmented MP4: the second with a larger
// picture, other parameter sets and time scale and its streams the other way
// round, the third with the first one's parameters again. Read through, every
// packet has to come out once, in its stream and its place, while the stream
// has the parameters of its piece; after a seek too, and back into the first.
// With EXT-X-DISCONTINUITY and clocks of their own, and with neither.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libavformat/avformat.h"
#include "libavutil/mem.h"
#include "libavutil/opt.h"

#define PIECES   3
#define SEGMENTS 3
#define GOP      48
#define DUR      3754           // of a frame, 90 kHz: not a whole number of ms
#define ADUR     2160           // of an audio packet

static const double CLOCK[2][PIECES] = { { 10, 91000, 3 }, { 10, 10 + 144 * DUR / 90000.0, 10 + 288 * DUR / 90000.0 } };
static const int MBS[PIECES] = { 4, 8, 4 };     // the picture's size
static const int SCALE[PIECES] = { 90000, 30000, 24000 };
static int clocks, cur_piece;
static int failures;

static void die(const char *what) { fprintf(stderr, "%s\n", what); exit(2); }
static void check(int ok, const char *what, const char *name, double a, double b)
{
    if (!ok && failures++ < 20)
        fprintf(stderr, "FAIL %s: %s (%.3f, %.3f)\n", name, what, a, b);
}

static void save(const char *dir, const char *name, const uint8_t *data, int size)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(data, 1, size, f) != (size_t)size || fclose(f))
        die("cannot write a segment");
}

// H.264 as far as a parser looks: the parameter sets (baseline, 64x64, with
// the frame rate) and the beginning of a slice, with start codes.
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

    u(8, 66), u(8, 0), u(8, cur_piece == 1 ? 31 : 30), ue(0);     // profile, constraints, level, id
    ue(4), ue(2), ue(1), u(1, 0);           // 256 frame_nums, POC type 2
    ue(MBS[cur_piece] - 1), ue(MBS[cur_piece] - 1), u(1, 1), u(1, 1), u(1, 0);
    u(1, 1);                                // VUI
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

    ue(0), ue(n ? 5 : 7), ue(0), u(8, n & 255); // first_mb, type, pps, frame_num
    if (!n)
        ue(0);
    u(32, 0x55555555);
    return size + nal(out + size, n ? 0x41 : 0x65);
}

static void put(AVFormatContext *mux, AVPacket *pkt, int audio, int64_t ts, int64_t dur, int n)
{
    int stream = (cur_piece == 1) ^ audio;
    AVRational tb = mux->streams[stream]->time_base, b = {1, 90000};
    uint8_t data[512] = { 0 };
    int size = audio ? 24 : picture(data, n), key = audio || !n;

    av_new_packet(pkt, size);
    memcpy(pkt->data, data, size);
    pkt->pts = pkt->dts = av_rescale_q(ts, b, tb);
    pkt->duration = av_rescale_q(dur, b, tb);
    pkt->flags = key ? AV_PKT_FLAG_KEY : 0;
    pkt->stream_index = stream;
    if (av_write_frame(mux, pkt) < 0)
        die("cannot write a packet");
    av_packet_unref(pkt);
}

static void write_piece(const char *dir, int piece)
{
    const int mp4 = 1;
    AVFormatContext *mux = NULL;
    AVDictionary *opts = NULL;
    uint8_t *buf;
    char file[64];
    int size, an = 0;
    AVPacket *pkt = av_packet_alloc();

    if (avformat_alloc_output_context2(&mux, NULL, mp4 ? "mp4" : "mpegts", NULL) < 0)
        die("no muxer");
    cur_piece = piece;
    AVStream *v = avformat_new_stream(mux, NULL), *a = avformat_new_stream(mux, NULL);
    if (piece == 1)
        FFSWAP(AVStream *, v, a);
    v->time_base = a->time_base = (AVRational){1, 90000};
    v->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    v->codecpar->codec_id = AV_CODEC_ID_H264;
    v->codecpar->extradata = av_mallocz(256 + AV_INPUT_BUFFER_PADDING_SIZE);
    v->codecpar->extradata_size = parameter_sets(v->codecpar->extradata);
    v->codecpar->width = v->codecpar->height = 16 * MBS[piece];
    a->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
    a->codecpar->codec_id = AV_CODEC_ID_MP2;
    a->codecpar->sample_rate = 48000;
    a->codecpar->frame_size = 1152;
    av_channel_layout_default(&a->codecpar->ch_layout, 2);
    mux->avoid_negative_ts = 0;
    mux->max_delay = 0;
    if (mp4) {
        av_dict_set(&opts, "movflags", "frag_custom+empty_moov+default_base_moof+frag_discont", 0);
        av_dict_set(&opts, "use_editlist", "0", 0);
        av_dict_set_int(&opts, "video_track_timescale", SCALE[piece], 0);
    } else {
        av_dict_set(&opts, "mpegts_copyts", "1", 0);
    }
    avio_open_dyn_buf(&mux->pb);
    if (avformat_write_header(mux, &opts) < 0)
        die("cannot write the header");
    if (mp4) {
        size = avio_close_dyn_buf(mux->pb, &buf);
        snprintf(file, sizeof(file), "p%d_init.mp4", piece);
        save(dir, file, buf, size);
        av_free(buf);
        avio_open_dyn_buf(&mux->pb);
    }
    for (int s = 0; s < SEGMENTS; s++) {
        int64_t clock = llrint(CLOCK[clocks][piece] * 90000);

        if (s)
            avio_open_dyn_buf(&mux->pb);
        if (s && !mp4)
            av_opt_set(mux->priv_data, "mpegts_flags", "+resend_headers", 0);
        for (int i = 0; i < GOP; i++) {
            int n = s * GOP + i;

            put(mux, pkt, 0, clock + n * DUR, DUR, i);
            for (; an * ADUR < (n + 1) * DUR; an++)
                put(mux, pkt, 1, clock + an * ADUR, ADUR, 0);
        }
        av_write_frame(mux, NULL);
        size = avio_close_dyn_buf(mux->pb, &buf);
        snprintf(file, sizeof(file), "p%d_%d.%s", piece, s, mp4 ? "m4s" : "ts");
        save(dir, file, buf, size);
        av_free(buf);
    }
    avio_open_dyn_buf(&mux->pb);
    av_write_trailer(mux);
    avio_close_dyn_buf(mux->pb, &buf);
    av_free(buf);
    av_packet_free(&pkt);
    av_dict_free(&opts);
    avformat_free_context(mux);
}

static void write_playlist(const char *dir, const char *name)
{
    const int mp4 = 1;
    char text[4096] = "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:3\n#EXT-X-PLAYLIST-TYPE:VOD\n";

    for (int p = 0; p < PIECES; p++) {
        if (p && !clocks)
            strcat(text, "#EXT-X-DISCONTINUITY\n");
        if (mp4)
            snprintf(text + strlen(text), 100, "#EXT-X-MAP:URI=\"p%d_init.mp4\"\n", p);
        for (int s = 0; s < SEGMENTS; s++)
            snprintf(text + strlen(text), 100, "#EXTINF:%.4f,\np%d_%d.%s\n", GOP * DUR / 90000.0, p, s, mp4 ? "m4s" : "ts");
    }
    strcat(text, "#EXT-X-ENDLIST\n");
    save(dir, name, (const uint8_t *)text, strlen(text));
}

static AVFormatContext *open_(const char *dir, const char *name)
{
    AVFormatContext *f = NULL;
    AVDictionary *opts = NULL;
    char path[1024];

    snprintf(path, sizeof(path), "%s/%s", dir, name);
    av_dict_set(&opts, "allowed_extensions", "ALL", 0);
    av_dict_set(&opts, "extension_picky", "0", 0);
    if (avformat_open_input(&f, path, NULL, &opts) < 0)
        die("cannot open the playlist");
    av_dict_free(&opts);
    return f;
}

static double sec(AVFormatContext *f, AVPacket *pkt) { return pkt->pts * av_q2d(f->streams[pkt->stream_index]->time_base); }
static int is_video(AVFormatContext *f, AVPacket *pkt) { return f->streams[pkt->stream_index]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO; }

// The next video packet's time, or -1
static void check_parameters(AVFormatContext *f, AVPacket *pkt, int piece, const char *name);
static double next_video(AVFormatContext *f, AVPacket *pkt, double start, const char *name)
{
    for (;;) {
        double t = -1;
        int video;

        if (av_read_frame(f, pkt) < 0)
            return -1;
        video = is_video(f, pkt);
        if (video) {
            t = sec(f, pkt);
            if (name)
                check_parameters(f, pkt, (int)floor((t - start) * 90000 / DUR + 0.5) / (GOP * SEGMENTS), name);
        }
        av_packet_unref(pkt);
        if (video)
            return t;
    }
}

static void check_parameters(AVFormatContext *f, AVPacket *pkt, int piece, const char *name)
{
    const AVCodecParameters *par = f->streams[pkt->stream_index]->codecpar;
    uint8_t want[256] = { 0 };

    check(f->nb_streams == 2, "streams", name, f->nb_streams, 2);
    if (par->codec_type != AVMEDIA_TYPE_VIDEO)
        return;
    cur_piece = piece;
    parameter_sets(want);
    check(par->width == 16 * MBS[piece], "width", name, par->width, 16 * MBS[piece]);
    // (avcC: profile, constraints and level from its second byte)
    check(par->extradata_size > 8 && par->extradata[3] == want[7], "the level", name,
          par->extradata_size > 8 ? par->extradata[3] : -1, want[7]);
}

static void test(const char *dir, const char *name)
{
    const double frame = DUR / 90000.0, seg = GOP * frame;
    const int total = PIECES * SEGMENTS * GOP;
    AVFormatContext *f = open_(dir, name);
    AVPacket *pkt = av_packet_alloc();
    int n = 0, an = 0;
    double start = 0, prev = 0;

    for (; av_read_frame(f, pkt) >= 0; av_packet_unref(pkt)) {
        check(!(pkt->flags & AV_PKT_FLAG_DISCARD), "a packet is marked as one to discard", name, sec(f, pkt), n);
        if (is_video(f, pkt)) {
            if (!n)
                start = sec(f, pkt);
            check(fabs(sec(f, pkt) - start - n * frame) < 0.0015, "a frame isn't where the one before ends", name, sec(f, pkt) - start, n * frame);
            check(!!(pkt->flags & AV_PKT_FLAG_KEY) == !(n % GOP), "a keyframe", name, n, 0);
            check_parameters(f, pkt, n / (GOP * SEGMENTS), name);
            n++;
        } else {
            // (The audio of a piece ends up to a packet behind its video.)
            if (an)
                check(fabs(sec(f, pkt) - prev - ADUR / 90000.0) < 0.026, "a packet of sound isn't where the one before ends", name, sec(f, pkt), prev);
            prev = sec(f, pkt);
            an++;
        }
    }
    check(n == total, "frames", name, n, total);

    // Seeks, after reading through and in a demuxer that hasn't
    for (int fresh = 0; fresh < 2; fresh++) {
        for (int k = 0; k < 60; k++) {
            double target = start + fmod(k * 7.3791, total * frame), got, want;

            if (fresh) {
                avformat_close_input(&f);
                f = open_(dir, name);
                next_video(f, pkt, 0, NULL);
            }
            int stream = av_find_best_stream(f, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);

            if (av_seek_frame(f, stream, llrint(target / av_q2d(f->streams[stream]->time_base)), AVSEEK_FLAG_BACKWARD) < 0)
                die("cannot seek");
            got = next_video(f, pkt, start, name);
            want = start + floor((target - start) / seg) * seg;
            check(fabs(got - want) < 0.002, fresh ? "a seek at once" : "a seek", name, got - start, target - start);
            // On over the end of the segment
            for (int i = 0; i < GOP && got >= 0; i++)
                got = next_video(f, pkt, start, name);
            check(got < 0 || fabs(got - want - seg) < 0.002, "the segment after a seek", name, got - start, want + seg - start);
        }
    }
    av_packet_free(&pkt);
    avformat_close_input(&f);
}

int main(int argc, char **argv)
{
    if (argc < 2)
        die("usage: test <directory>");
    av_log_set_level(argc > 2 ? AV_LOG_VERBOSE : AV_LOG_FATAL);
    for (clocks = 0; clocks < 2; clocks++) {
        const char *name = clocks ? "one.m3u8" : "own.m3u8";
        for (int p = 0; p < PIECES; p++)
            write_piece(argv[1], p);
        write_playlist(argv[1], name);
        test(argv[1], name);
    }
    if (failures)
        printf("%d failures\n", failures);
    else
        printf("ok\n");
    return failures > 0;
}
