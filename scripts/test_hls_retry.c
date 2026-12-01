// See test_hls_retry.sh.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libavformat/avformat.h"
#include "libavutil/error.h"
#include "libavutil/mem.h"
#include "libavutil/time.h"

#define SEGMENTS 6
#define FRAMES 10
#define FRAME 64

static int failures, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int fail_segment, fail_count, fail_error;
static int opens[SEGMENTS];
static int64_t interrupt_at;

struct mem { uint8_t *data; int size, pos; };

static int mem_read(void *opaque, uint8_t *buf, int size)
{
    struct mem *m = opaque;
    size = FFMIN(size, m->size - m->pos);
    if (size <= 0)
        return AVERROR_EOF;
    memcpy(buf, m->data + m->pos, size);
    m->pos += size;
    return size;
}

static int io_open(AVFormatContext *s, AVIOContext **pb, const char *url, int flags, AVDictionary **o)
{
    struct mem *m = av_mallocz(sizeof(*m));
    if (strstr(url, ".m3u8")) {
        m->data = av_mallocz(4096);
        m->size = snprintf((char *)m->data, 4096, "#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXT-X-MEDIA-SEQUENCE:0\n#EXT-X-PLAYLIST-TYPE:VOD\n");
        for (int n = 0; n < SEGMENTS; n++)
            m->size += snprintf((char *)m->data + m->size, 4096 - m->size, "#EXTINF:0.213,\nseg%d.aac\n", n);
        m->size += snprintf((char *)m->data + m->size, 4096 - m->size, "#EXT-X-ENDLIST\n");
    } else {
        int n = atoi(strstr(url, "seg") + 3);
        if (opens[n]++ < fail_count && n == fail_segment) {
            av_free(m);
            return fail_error;
        }
        // ADTS, AAC LC 48 kHz stereo, with the segment's number in it.
        m->size = FRAMES * FRAME;
        m->data = av_mallocz(m->size);
        for (int f = 0; f < FRAMES; f++) {
            uint8_t *p = m->data + f * FRAME;
            memcpy(p, (uint8_t[]){0xff, 0xf1, 0x4c, 0x80, FRAME >> 3, (FRAME & 7) << 5 | 0x1f, 0xfc}, 7);
            memset(p + 7, 0x10 + n, FRAME - 7);
        }
    }
    *pb = avio_alloc_context(av_malloc(4096), 4096, 0, m, mem_read, NULL, NULL);
    return 0;
}

static int io_close2(AVFormatContext *s, AVIOContext *pb)
{
    struct mem *m = pb->opaque;
    av_free(m->data);
    av_free(m);
    av_free(pb->buffer);
    avio_context_free(&pb);
    return 0;
}

static int interrupted(void *opaque)
{
    return interrupt_at && av_gettime_relative() > interrupt_at;
}

// Plays it all. Returns a bit for every segment that was delivered.
static int play(const char *retries, int segment, int count, int error, double *secs)
{
    fail_segment = segment;
    fail_count = count;
    fail_error = error;
    memset(opens, 0, sizeof(opens));
    int64_t start = av_gettime_relative();
    AVFormatContext *c = avformat_alloc_context();
    c->io_open = io_open;
    c->io_close2 = io_close2;
    c->interrupt_callback.callback = interrupted;
    AVDictionary *opts = NULL;
    if (retries)
        av_dict_set(&opts, "seg_max_retry", retries, 0);
    av_dict_set(&opts, "http_persistent", "0", 0);
    av_dict_set(&opts, "allowed_extensions", "ALL", 0);
    av_dict_set(&opts, "extension_picky", "0", 0);
    av_dict_set(&opts, "protocol_whitelist", "file,crypto,data,http", 0);
    int seen = 0;
    int r = avformat_open_input(&c, "file:list.m3u8", NULL, &opts);
    av_dict_free(&opts);
    AVPacket *pkt = av_packet_alloc();
    while (r >= 0) {
        r = av_read_frame(c, pkt);
        if (r >= 0)
            seen |= 1 << ((pkt->data[pkt->size - 1] & 0xf));
        av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
    avformat_close_input(&c);
    *secs = (av_gettime_relative() - start) / 1e6;
    return seen;
}

int main(void)
{
    av_log_set_level(AV_LOG_QUIET);
    const int all = (1 << SEGMENTS) - 1, s5xx = AVERROR_HTTP_SERVER_ERROR, s404 = AVERROR_HTTP_NOT_FOUND;
    double t;
    int seen;
    seen = play("4", -1, 0, 0, &t);
    CHECK(seen == all && t < 0.1, "nothing fails: %x, %f s", seen, t);
    // Without the option: as it was.
    seen = play(NULL, 0, 1, s5xx, &t);
    CHECK(seen == (all & ~1) && t < 0.1, "no retries: %x, %f s", seen, t);
    // The first segment, and one in between.
    for (int n = 0; n < 5; n += 4) {
        for (int k = 1; k <= 4; k++) {
            seen = play("4", n, k, s5xx, &t);
            double wait = (double[]){0, 0.1, 0.4, 1.1, 2.6}[k];
            CHECK(seen == all && t > wait - 0.05 && t < wait + 0.5, "segment %d fails %d times: %x, %f s", n, k, seen, t);
            CHECK(opens[n] == k + 1, "%d opens", opens[n]);
        }
        seen = play("4", n, 2, s404, &t);
        CHECK(seen == all, "segment %d not there yet: %x", n, seen);
        // It's gone: skipped, and the others are played.
        seen = play("4", n, 1000, s404, &t);
        CHECK(seen == (all & ~(1 << n)) && opens[n] == 3 && t < 0.8, "segment %d gone: %x, %d opens, %f s", n, seen, opens[n], t);
        seen = play("4", n, 1000, s5xx, &t);
        CHECK(seen == (all & ~(1 << n)) && opens[n] == 5 && t < 3.2, "segment %d fails: %x, %d opens, %f s", n, seen, opens[n], t);
    }
    // Interrupted while waiting.
    interrupt_at = av_gettime_relative() + 600000;
    seen = play("4", 3, 1000, s5xx, &t);
    CHECK(t < 0.8 && seen == 7, "interrupted after %f s: %x", t, seen);
    printf("hls retry: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
