// Seeks in HLS playlists (FFmpeg patch 0305), through the patched hls and mov
// demuxers. The test writes its own fragmented MP4 segments: 24000/1001 video
// with two frames of reordering and a keyframe every 72 frames (3.003 s), and
// audio that starts 21 ms before it, in the same segments or in a rendition of
// its own. A backward seek has to land on the last keyframe at or before its
// target, wherever the playlist puts the segments within a rounding error.
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libavformat/avformat.h"
#include "libavutil/intreadwrite.h"
#include "libavutil/mem.h"

#define SEGMENTS 8
#define GOP 72
#define SEG (GOP * 1001 / 24000.0)
#define VIDEO_START 0.084          // the first frame's pts
#define AUDIO_START (VIDEO_START - 0.021)

static int failures;

static void die(const char *what) { fprintf(stderr, "%s\n", what); exit(2); }

static void save(const char *dir, const char *name, const uint8_t *data, int size)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(data, 1, size, f) != (size_t)size || fclose(f))
        die("cannot write a segment");
}

// One program (video, audio or both): <name>_init.mp4 and <name>_<n>.m4s.
static void write_media(const char *dir, const char *name, bool video, bool audio,
                        double shift)
{
    AVFormatContext *mux = NULL;
    if (avformat_alloc_output_context2(&mux, NULL, "mp4", NULL) < 0)
        die("no mp4 muxer");
    AVStream *vst = NULL, *ast = NULL;
    if (video) {
        vst = avformat_new_stream(mux, NULL);
        vst->time_base = (AVRational){1, 24000};
        vst->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
        vst->codecpar->codec_id = AV_CODEC_ID_MPEG4;
        vst->codecpar->width = vst->codecpar->height = 64;
    }
    if (audio) {
        ast = avformat_new_stream(mux, NULL);
        ast->time_base = (AVRational){1, 48000};
        ast->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
        ast->codecpar->codec_id = AV_CODEC_ID_AAC;
        ast->codecpar->sample_rate = 48000;
        ast->codecpar->frame_size = 1024;
        ast->codecpar->extradata = av_mallocz(2 + AV_INPUT_BUFFER_PADDING_SIZE);
        ast->codecpar->extradata_size = 2;
        AV_WB16(ast->codecpar->extradata, 0x1190); // AAC LC, 48 kHz, stereo
        av_channel_layout_default(&ast->codecpar->ch_layout, 2);
    }
    mux->avoid_negative_ts = 0;
    AVDictionary *opts = NULL;
    av_dict_set(&opts, "movflags", "frag_custom+empty_moov+default_base_moof+frag_discont", 0);
    av_dict_set(&opts, "use_editlist", "0", 0);
    char file[256];
    uint8_t *buf;
    int size;
    avio_open_dyn_buf(&mux->pb);
    if (avformat_write_header(mux, &opts) < 0)
        die("cannot write the header");
    size = avio_close_dyn_buf(mux->pb, &buf);
    snprintf(file, sizeof(file), "%s_init.mp4", name);
    save(dir, file, buf, size);
    av_free(buf);
    AVPacket *pkt = av_packet_alloc();
    int an = 0;
    for (int s = 0; s < SEGMENTS; s++) {
        avio_open_dyn_buf(&mux->pb);
        for (int i = 0; i < GOP; i++) {
            int n = s * GOP + i;
            // Video first in the fragment, its dts two frames before its pts.
            if (video) {
                av_new_packet(pkt, 40);
                memset(pkt->data, 0x11, 40);
                // The last of three frames goes before the two it refers to.
                int in = i == 0 ? 0 : (i - 1) % 3 == 0 ? FFMIN(i + 2, GOP - 1) : i - 1;
                int64_t base = llrint((VIDEO_START + shift) * 24000);
                pkt->dts = base + (n - 2) * 1001;
                pkt->pts = base + (s * GOP + in) * 1001;
                pkt->duration = 1001;
                pkt->flags = i == 0 ? AV_PKT_FLAG_KEY : 0;
                pkt->stream_index = vst->index;
                if (av_interleaved_write_frame(mux, pkt) < 0)
                    die("cannot write video");
            }
            while (audio && an * 1024 / 48000.0 < (n + 1) * 1001 / 24000.0) {
                av_new_packet(pkt, 64);
                memset(pkt->data, 0, 64);
                pkt->dts = pkt->pts = llrint((AUDIO_START + shift) * 48000) + an++ * 1024;
                pkt->duration = 1024;
                pkt->flags = AV_PKT_FLAG_KEY;
                pkt->stream_index = ast->index;
                if (av_interleaved_write_frame(mux, pkt) < 0)
                    die("cannot write audio");
            }
        }
        av_interleaved_write_frame(mux, NULL);
        av_write_frame(mux, NULL);
        size = avio_close_dyn_buf(mux->pb, &buf);
        snprintf(file, sizeof(file), "%s_%d.m4s", name, s);
        save(dir, file, buf, size);
        av_free(buf);
    }
    av_packet_free(&pkt);
    avio_open_dyn_buf(&mux->pb);
    av_write_trailer(mux);
    avio_close_dyn_buf(mux->pb, &buf);
    av_free(buf);
    mux->pb = NULL;
    avformat_free_context(mux);
    av_dict_free(&opts);
}

static void write_playlist(const char *dir, const char *file, const char *media,
                           double extinf)
{
    char text[4096];
    int n = snprintf(text, sizeof(text), "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:4\n"
                     "#EXT-X-PLAYLIST-TYPE:VOD\n#EXT-X-MAP:URI=\"%s_init.mp4\"\n", media);
    for (int s = 0; s < SEGMENTS; s++)
        n += snprintf(text + n, sizeof(text) - n, "#EXTINF:%.6f,\n%s_%d.m4s\n", extinf, media, s);
    n += snprintf(text + n, sizeof(text) - n, "#EXT-X-ENDLIST\n");
    save(dir, file, (uint8_t *)text, n);
}

static void check(const char *dir, const char *file, const char *what, double shift)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, file);
    AVFormatContext *ctx = NULL;
    if (avformat_open_input(&ctx, path, NULL, NULL) < 0 ||
        avformat_find_stream_info(ctx, NULL) < 0)
        die("cannot open the playlist");
    int video = -1, audio = -1;
    for (unsigned i = 0; i < ctx->nb_streams; i++) {
        if (ctx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
            video = i;
        if (ctx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
            audio = i;
    }
    int refused = 0, late = 0, early = 0, sound = 0, tests = 0;
    double worst = 0;
    double start = VIDEO_START + shift;
    AVPacket *pkt = av_packet_alloc();
    for (double t = start - 0.15; t < start + (SEGMENTS - 0.5) * SEG; t += 0.0173) {
        tests++;
        int64_t target = llrint(t / av_q2d(ctx->streams[video]->time_base));
        if (av_seek_frame(ctx, video, target, AVSEEK_FLAG_BACKWARD) < 0) {
            refused++;
            continue;
        }
        double key = NAN, snd = NAN;
        for (int i = 0; i < 2000 && (isnan(key) || isnan(snd)) && av_read_frame(ctx, pkt) >= 0; i++) {
            double pts = pkt->pts * av_q2d(ctx->streams[pkt->stream_index]->time_base);
            if (pkt->stream_index == video && isnan(key) && (pkt->flags & AV_PKT_FLAG_KEY))
                key = pts;
            if (pkt->stream_index == audio && isnan(snd))
                snd = pts;
            av_packet_unref(pkt);
        }
        double want = start + floor((FFMAX(t, start) - start + 1e-4) / SEG) * SEG;
        if (isnan(key) || key > want + 0.002) {
            late++;
            worst = fmax(worst, isnan(key) ? INFINITY : key - t);
        } else if (key < want - 0.002 && t - want > 0.05) {
            early++; // a target right at a segment's start may begin one earlier
        }
        if (isnan(snd) || snd > FFMAX(t, start) + 0.05)
            sound++;
    }
    av_packet_free(&pkt);
    avformat_close_input(&ctx);
    bool ok = !refused && !late && !early && !sound;
    printf("%s: %s, %d seeks: %d refused, %d late (worst %.3f s), %d too early, %d without sound\n",
           ok ? "ok" : "FAIL", what, tests, refused, late, worst, early, sound);
    failures += !ok;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        die("usage: test <directory>");
    av_log_set_level(AV_LOG_FATAL);
    const char *dir = argv[1];
    write_media(dir, "mux", true, true, 0);
    write_media(dir, "vid", true, false, 0);
    write_media(dir, "aud", false, true, 0);
    write_media(dir, "far", true, true, 100);
    write_playlist(dir, "exact.m3u8", "mux", SEG);
    write_playlist(dir, "over.m3u8", "mux", SEG + 0.0001);
    write_playlist(dir, "over5.m3u8", "mux", SEG + 0.005);
    write_playlist(dir, "rounded.m3u8", "mux", 3.0031);
    write_playlist(dir, "far.m3u8", "far", SEG + 0.0001);
    write_playlist(dir, "vid.m3u8", "vid", SEG);
    write_playlist(dir, "aud.m3u8", "aud", SEG);
    const char master[] =
        "#EXTM3U\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",NAME=\"a\",DEFAULT=YES,URI=\"aud.m3u8\"\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=100000,AUDIO=\"a\"\nvid.m3u8\n";
    save(dir, "sep.m3u8", (const uint8_t *)master, strlen(master));
    check(dir, "exact.m3u8", "exact durations", 0);
    check(dir, "over.m3u8", "durations 0.1 ms too long", 0);
    check(dir, "over5.m3u8", "durations 5 ms too long", 0);
    check(dir, "rounded.m3u8", "durations rounded up", 0);
    check(dir, "far.m3u8", "timestamps from 100 s", 100);
    check(dir, "sep.m3u8", "audio in its own playlist", 0);
    return failures ? 1 : 0;
}
