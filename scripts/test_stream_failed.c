// See test_stream_failed.sh.
#include <inttypes.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

#define mp_assert(x) ((void)0)
enum { MSGL_ERR, MSGL_V };
static int errors, warnings;
// (The arguments are looked at, not printed: a value only a message uses is
// still used.)
#define MP_ERR(s, ...) ((void)(s), (void)sizeof(printf(__VA_ARGS__)), errors++)
#define MP_WARN(s, ...) ((void)(s), (void)sizeof(printf(__VA_ARGS__)), warnings++)
#define MP_VERBOSE(s, ...) ((void)(s), (void)sizeof(printf(__VA_ARGS__)))
#define MP_TRACE(s, ...) ((void)(s))
enum { STREAM_READ, STREAM_WRITE };
#define MP_MSG(s, level, ...) ((void)(s), (level) == MSGL_ERR ? errors++ : 0)

struct mp_cancel { bool set; };
typedef struct stream {
    bool is_network, seekable;
    struct mp_cancel *cancel;
    int (*fill_buffer)(struct stream *s, void *buffer, int max_len);
    int (*seek)(struct stream *s, int64_t pos);
    int64_t pos, size;
    int eof;
    atomic_bool io_failed;
    bool seek_failed;
    int buf_start, buf_cur, buf_end;
    int mode, requested_buffer_size;
    bool fast_skip;
    int skips;
    uint64_t total_stream_seeks, total_unbuffered_read_bytes;
    atomic_uint_fast64_t *input_bytes;
    double network_retry;
    int (*has_ahead)(void *ctx, double *secs);
    void *has_ahead_ctx;
    // the stream under test
    int seek_fails, seeks, reads, read_gives;
    int64_t at;
    bool cancel_in_seek;
    // 0415: reads that fail before one gives read_gives, and the waits
    int fails_first;
    double waited;
} stream_t;
#define MPMIN(a, b) ((a) > (b) ? (b) : (a))
// The wait between reads asked again (0415): counted, not slept.
static double cancel_waited;
static int64_t clock_ns;
static bool mp_cancel_wait(struct mp_cancel *c, double timeout)
{
    cancel_waited += timeout;
    clock_ns += (int64_t)(timeout * 1e9 + 0.5);
    return c->set;
}
static int64_t mp_time_ns(void) { return clock_ns; }
#define MP_TIME_NS_TO_S(ns) ((ns) / (double)1000000000)
static bool mp_cancel_test(struct mp_cancel *c) { return c->set; }
static int64_t stream_get_size(stream_t *s) { return s->size; }
static void stream_drop_buffers(stream_t *s) { s->buf_start = s->buf_cur = s->buf_end = 0; s->eof = 0; }
static int64_t stream_tell(stream_t *s) { return s->pos - (s->buf_end - s->buf_cur); }
// (Reading up to a place close ahead instead of seeking: not what is tested.)
static bool stream_skip_read(stream_t *s, int64_t len) { s->skips++; return false; }

#include "stream_failed.inc"

static int t_fill(stream_t *s, void *buffer, int max_len)
{
    s->reads++;
    if (s->fails_first > 0) {
        s->fails_first--;
        return -1;
    }
    return s->read_gives;
}

#ifdef READ_AGAIN
// What the demuxer says it has ahead: ahead_left answers of 1 (packets
// ahead), then 0 (none); -1 from the start with stop_reading (a seek).
static int ahead_left, ahead_asked;
static bool stop_reading;
static int t_has_ahead(void *ctx, double *secs)
{
    ahead_asked++;
    if (stop_reading)
        return -1;
    *secs = ahead_left > 0 ? 60 : 0;
    if (ahead_left > 0) {
        ahead_left--;
        return 1;
    }
    return 0;
}
#endif
static int t_seek(stream_t *s, int64_t pos)
{
    s->seeks++;
    if (s->cancel_in_seek)
        s->cancel->set = true;
    if (s->seek_fails > 0) {
        s->seek_fails--;
        return 0;
    }
    s->at = pos;
    return 1;
}

int main(void)
{
    char buf[16];
    struct mp_cancel cancel = {0};
    stream_t s = {.is_network = true, .seekable = true, .cancel = &cancel, .fill_buffer = t_fill,
                  .seek = t_seek, .size = 1000, .read_gives = 16};

    // Reading and seeking that work.
    CHECK(stream_read_unbuffered(&s, buf, 16) == 16 && s.pos == 16 && !s.io_failed);
    CHECK(stream_seek_unbuffered(&s, 500) && s.pos == 500 && s.seeks == 1 && !s.io_failed);

    // A seek that fails once is asked again, and nothing shows.
    s.seek_fails = 1;
    CHECK(stream_seek_unbuffered(&s, 700) && s.pos == 700 && s.at == 700 && s.seeks == 3);
    CHECK(!s.io_failed && !s.seek_failed && warnings == 1 && errors == 0);

    // One that fails twice has failed: the stream says so, stays where it
    // was, and gives the end instead of what is there.
    s.seek_fails = 2;
    s.buf_end = 8;
    CHECK(!stream_seek_unbuffered(&s, 200) && s.seeks == 5 && s.pos == 700);
    CHECK(s.io_failed && s.seek_failed && errors == 1 && s.buf_cur == s.buf_end);
    int reads = s.reads;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 0 && s.eof && s.reads == reads && s.pos == 700);
    CHECK(s.io_failed);
    // A seek that works ends it.
    CHECK(stream_seek_unbuffered(&s, 200) && s.pos == 200 && !s.seek_failed && !s.io_failed);
    CHECK(stream_read_unbuffered(&s, buf, 16) == 16 && s.pos == 216);

    // 0410: so does a seek to where the stream stands. It is the caller
    // going back after a seek it can do without (an index at the end of the
    // file): the stream gives that place without moving, is not failed any
    // more, and reads on from there. (It stayed failed, and the file ended
    // as failed for an index it plays without.)
    s.seek_fails = 2;
    int back_seeks = s.seeks;
    CHECK(!stream_seek_unbuffered(&s, 900) && s.seeks == back_seeks + 2 && s.pos == 216);
    CHECK(s.io_failed && s.seek_failed);
    CHECK(stream_seek_unbuffered(&s, 216) && s.seeks == back_seeks + 2 && s.pos == 216);
    CHECK(!s.seek_failed && !s.io_failed);
    reads = s.reads;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 16 && s.reads == reads + 1 && s.pos == 232 && !s.eof);
    // The same through stream_seek(), with data still buffered: the place
    // the caller was at lies in the buffer (the failed seek left the read
    // position at its end), and is given from there.
    s.buf_start = 0, s.buf_cur = 6, s.buf_end = 16;     // at 222 of 216..232
    int64_t stood = stream_tell(&s);
    CHECK(stood == 222);
    s.seek_fails = 2;
    back_seeks = s.seeks;
    CHECK(!stream_seek(&s, 900) && s.seeks == back_seeks + 2 && s.io_failed && s.seek_failed);
    CHECK(s.buf_cur == s.buf_end && stream_tell(&s) == 232);
    // Not going back: the end, and failed, as 0383 has it. Nothing is
    // skipped over by reading either.
    reads = s.reads;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 0 && s.reads == reads && s.io_failed);
    s.requested_buffer_size = 64;
    s.seek_fails = 2;
    CHECK(!stream_seek(&s, 240) && s.skips == 0 && s.seek_failed && s.io_failed);
    back_seeks += 2;
    // Going back:
    CHECK(stream_seek(&s, stood) && s.seeks == back_seeks + 2 && stream_tell(&s) == 222 && s.buf_cur == 6);
    CHECK(!s.seek_failed && !s.io_failed && !s.eof);
    s.buf_cur = s.buf_end;      // (the buffered part read)
    CHECK(stream_read_unbuffered(&s, buf, 16) == 16 && s.pos == 248 && !s.io_failed);
    // To the stream's own place (nothing buffered) as well.
    stream_drop_buffers(&s);
    s.seek_fails = 2;
    CHECK(!stream_seek(&s, 900) && s.seek_failed && s.io_failed);
    CHECK(stream_seek(&s, 248) && !s.seek_failed && !s.io_failed && s.pos == 248);
    // A read that failed is not a seek that failed: a seek to where the
    // stream stands leaves it, and the next read asks again as before.
    s.read_gives = 0;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 0 && s.io_failed && !s.seek_failed);
    CHECK(stream_seek(&s, 248) && s.io_failed);
    s.read_gives = 16;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 16 && !s.io_failed && !s.eof);
    CHECK(stream_seek_unbuffered(&s, 216) && s.pos == 216);

    // A read that gives nothing short of the size has failed, said once; the
    // next that works clears it.
    errors = 0;
    s.read_gives = -1;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 0 && s.eof && s.io_failed && errors == 1);
    CHECK(stream_read_unbuffered(&s, buf, 16) == 0 && s.io_failed && errors == 1);
    s.read_gives = 16;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 16 && !s.io_failed && !s.eof);

    // The end of the data is no failure, for a read or a seek.
    s.seek_fails = 0;
    CHECK(stream_seek_unbuffered(&s, 1000));
    s.read_gives = 0;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 0 && s.eof && !s.io_failed);
    s.seek_fails = 5;
    int seeks = s.seeks;
    CHECK(!stream_seek_unbuffered(&s, 2000) && s.seeks == seeks + 1 && !s.io_failed && !s.seek_failed);
    // Nor an unknown size.
    s.size = -1;
    CHECK(stream_seek_unbuffered(&s, 100) == false && !s.io_failed && !s.seek_failed);
    s.seek_fails = 0;
    CHECK(stream_seek_unbuffered(&s, 100));
    s.read_gives = -1;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 0 && !s.io_failed);
    s.size = 1000;

    // A cancelled request (a stop, another seek) is no failure and is not
    // asked again.
    s.read_gives = 16;
    s.seek_fails = 5;
    s.cancel_in_seek = true;
    seeks = s.seeks;
    CHECK(!stream_seek_unbuffered(&s, 300) && s.seeks == seeks + 1 && !s.io_failed && !s.seek_failed);
    s.cancel_in_seek = false;
    reads = s.reads;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 0 && s.reads == reads && !s.io_failed);
    cancel.set = false;

    // A stream that is no network stream is as before.
    s.is_network = false;
    seeks = s.seeks;
    CHECK(!stream_seek_unbuffered(&s, 300) && s.seeks == seeks + 1 && !s.io_failed && !s.seek_failed);
    s.read_gives = -1;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 0 && !s.io_failed);

#ifdef READ_AGAIN
    // 0415: with --stream-network-retry and a demuxer that says what it has
    // ahead, a read that fails is asked again at the same place while
    // playback has packets ahead, and reads on from there: nothing failed.
    s.is_network = true;
    s.size = 1000;
    s.read_gives = 16;
    s.seek_fails = 0;
    s.read_gives = 16;
    stream_drop_buffers(&s);
    CHECK(stream_seek_unbuffered(&s, 400) && s.pos == 400 && !s.io_failed && !s.seek_failed);
    s.network_retry = 20;
    s.has_ahead = t_has_ahead;
    ahead_left = 1000;
    s.fails_first = 6;          // the server silent for six reads
    errors = 0;
    reads = s.reads;
    cancel_waited = 0;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 16 && s.pos == 416 && !s.io_failed && !s.eof);
    CHECK(s.reads == reads + 7 && errors == 0);
    // 0.5, 1, 2, then 4 s apart.
    CHECK(cancel_waited > 0.5 + 1 + 2 + 4 + 4 + 4 - 0.01 && cancel_waited < 0.5 + 1 + 2 + 4 + 4 + 4 + 0.01);

    // With nothing ahead it goes on network_retry seconds, then fails as
    // 0383 has it.
    ahead_left = 0;
    s.fails_first = 1000;
    s.network_retry = 10;
    cancel_waited = 0;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 0 && s.io_failed && s.eof && errors == 2);
    CHECK(cancel_waited >= 10 && cancel_waited < 16);
    s.fails_first = 0;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 16 && !s.io_failed);

    // A seek or a stop (has_ahead -1) ends the wait at once.
    stop_reading = true;
    s.fails_first = 1000;
    reads = s.reads;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 0 && s.reads == reads + 1);
    stop_reading = false;
    // As does a cancel.
    ahead_left = 1000;
    cancel.set = true;
    reads = s.reads;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 0 && s.reads == reads);
    cancel.set = false;
    s.fails_first = 0;

    // No --stream-network-retry: as before, failed at once.
    s.network_retry = 0;
    s.fails_first = 1;
    reads = s.reads;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 0 && s.io_failed && s.reads == reads + 1);
    s.fails_first = 0;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 16 && !s.io_failed);
    // Nor without a demuxer that says what it has.
    s.network_retry = 20;
    s.has_ahead = NULL;
    s.fails_first = 1;
    reads = s.reads;
    CHECK(stream_read_unbuffered(&s, buf, 16) == 0 && s.io_failed && s.reads == reads + 1);
    s.fails_first = 0;
#endif

    printf("stream failed: %s\n", failures ? "failed" : "ok");
    return failures != 0;
}
