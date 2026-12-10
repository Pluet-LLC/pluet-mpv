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
#define MP_ERR(s, ...) ((void)(s), errors++)
#define MP_WARN(s, ...) ((void)(s), warnings++)
#define MP_VERBOSE(s, ...) ((void)(s))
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
    uint64_t total_stream_seeks, total_unbuffered_read_bytes;
    atomic_uint_fast64_t *input_bytes;
    // the stream under test
    int seek_fails, seeks, reads, read_gives;
    int64_t at;
    bool cancel_in_seek;
} stream_t;
static bool mp_cancel_test(struct mp_cancel *c) { return c->set; }
static int64_t stream_get_size(stream_t *s) { return s->size; }
static void stream_drop_buffers(stream_t *s) { s->buf_start = s->buf_cur = s->buf_end = 0; s->eof = 0; }

#include "stream_failed.inc"

static int t_fill(stream_t *s, void *buffer, int max_len)
{
    s->reads++;
    return s->read_gives;
}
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
    // A seek to where it stands is none; one that works ends it.
    CHECK(stream_seek_unbuffered(&s, 700) && s.seek_failed && s.io_failed);
    CHECK(stream_seek_unbuffered(&s, 200) && s.pos == 200 && !s.seek_failed && !s.io_failed);
    CHECK(stream_read_unbuffered(&s, buf, 16) == 16 && s.pos == 216);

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

    printf("stream failed: %s\n", failures ? "failed" : "ok");
    return failures != 0;
}
