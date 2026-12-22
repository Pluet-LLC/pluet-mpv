// See test_hls_connections.sh. Reads the playlist at argv[1] to its end:
// how | what a player does
//   ffmpeg  everything opened by FFmpeg itself
//   wrapped the playlist through an I/O context of the player's own, the rest
//           by its io_open, which has FFmpeg open it (mpv)
//   own     every address through I/O contexts of the player's own
#include <stdio.h>
#include <string.h>

#include "libavformat/avformat.h"
#include "libavutil/mem.h"

static int (*default_open)(AVFormatContext *s, AVIOContext **pb, const char *url, int flags, AVDictionary **o);
static int (*default_close)(AVFormatContext *s, AVIOContext *pb);
static int own;

static int from(void *opaque, uint8_t *buf, int size)
{
    int n = avio_read_partial(opaque, buf, size);
    return n ? n : AVERROR_EOF;
}

static AVIOContext *wrap(AVIOContext *inner)
{
    return avio_alloc_context(av_malloc(4096), 4096, 0, inner, from, NULL, NULL);
}

static int open_cb(AVFormatContext *s, AVIOContext **pb, const char *url, int flags, AVDictionary **o)
{
    AVIOContext *inner = NULL;
    int ret = default_open(s, own ? &inner : pb, url, flags, o);
    if (ret >= 0 && own)
        *pb = wrap(inner);
    return ret;
}

static int close_cb(AVFormatContext *s, AVIOContext *pb)
{
    if (own) {
        avio_close(pb->opaque);
        av_freep(&pb->buffer);
        avio_context_free(&pb);
        return 0;
    }
    return default_close(s, pb);
}

int main(int argc, char **argv)
{
    AVFormatContext *s = avformat_alloc_context();
    AVPacket *pkt = av_packet_alloc();
    AVIOContext *playlist = NULL;
    int ret, n = 0;

    avformat_network_init();
    if (argc < 3)
        return 2;
    own = !strcmp(argv[2], "own");
    if (strcmp(argv[2], "ffmpeg")) {
        default_open = s->io_open, default_close = s->io_close2;
        s->io_open = open_cb, s->io_close2 = close_cb;
        if (avio_open2(&playlist, argv[1], AVIO_FLAG_READ, NULL, NULL) < 0)
            return 2;
        s->pb = wrap(playlist);
    }
    if ((ret = avformat_open_input(&s, argv[1], NULL, NULL)) < 0) {
        fprintf(stderr, "open: %s\n", av_err2str(ret));
        return 1;
    }
    while ((ret = av_read_frame(s, pkt)) >= 0) {
        n++;
        av_packet_unref(pkt);
    }
    printf("%d\n", n);
    return ret != AVERROR_EOF;
}
