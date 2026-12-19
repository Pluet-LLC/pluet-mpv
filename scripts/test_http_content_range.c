// Behavioral regression for ffmpeg patch 0327 (a Content-Range without a last
// byte the range can end at), linked by test_http_content_range.sh against a
// minimal host build of the patched FFmpeg: the real libavformat http and tcp
// protocols, read through avio from an HTTP/1.1 server this file runs on
// loopback.
//
// RFC 9110 14.4 wants "bytes first-last/complete" (or "/*"). Servers in the
// field also send the last position left out, a '*' for it, one too large to
// count, or one at the complete length, and a Content-Length that does not
// match the range. Before 0327 the first two made every reply that did not
// start at byte 0 "end before start", so no seek worked; the third made the
// first reply fail, so nothing opened.
//
// What must hold, for every form, with a Content-Length or chunked, in the
// three request profiles mpv uses:
//   - every byte read is the resource's byte at that offset, through an open,
//     a seek to the index at the end, EOF there, and seeks into the middle
//     and backwards;
//   - a bounded first request (initial_request_size) is continued on the same
//     connection, and the requests stay few;
//   - a partial reply with no bytes in it is an error, after a handful of
//     requests, not a loop that asks for the same range forever.
#include <arpa/inet.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <libavformat/avformat.h>
#include <libavformat/avio.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>

#define SIZE (24ull * 1024 * 1024 + 777)
#define MiB (1024 * 1024)

static int failures, port, nb_conns, nb_reqs;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static void fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("FAIL: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    failures++;
}

static uint8_t byte_at(uint64_t i)
{
    return (uint8_t)((i * 40503u) >> 7 ^ (i >> 16) ^ 0x5a);
}

static int put(int fd, const void *buf, size_t len)
{
    const char *p = buf;
    while (len) {
        ssize_t n = send(fd, p, len, 0);
        if (n <= 0)
            return -1;
        p += n;
        len -= n;
    }
    return 0;
}

static int putf(int fd, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return put(fd, buf, n);
}

// How a reply's Content-Range is written. The path is "/<form>" or
// "/<form>-chunked".
enum form { NO_LAST, STAR_LAST, HUGE_LAST, PAST_END, UPPER_UNIT, LONG_RANGE, EMPTY };

static int form_of(const char *name, enum form *f)
{
    static const char *const names[] = {"nolast", "starlast", "hugelast", "pastend",
                                        "upper", "longrange", "empty"};
    for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) {
        size_t n = strlen(names[i]);
        if (!strncmp(name, names[i], n) && (!name[n] || name[n] == '-')) {
            *f = (enum form)i;
            return 0;
        }
    }
    return -1;
}

static void *serve(void *arg)
{
    int fd = (int)(intptr_t)arg, one = 1;
    char head[4096];
    size_t have = 0;
    static _Thread_local uint8_t body[32768];
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    for (;;) {
        char *end;
        while (!(end = strstr(head, "\r\n\r\n"))) {
            ssize_t n = have < sizeof(head) - 1 ? recv(fd, head + have, sizeof(head) - 1 - have, 0) : 0;
            if (n <= 0)
                goto done;
            have += n;
            head[have] = 0;
        }
        char path[64] = "";
        sscanf(head, "%*7s %63s", path);
        uint64_t first = 0, last = SIZE - 1;
        char *r = strstr(head, "\r\nRange: bytes=");
        if (r) {
            char *p;
            first = strtoull(r + 15, &p, 10);
            if (*p == '-' && p[1] >= '0' && p[1] <= '9')
                last = strtoull(p + 1, NULL, 10);
            if (last > SIZE - 1)
                last = SIZE - 1;
        }
        pthread_mutex_lock(&lock);
        nb_reqs++;
        pthread_mutex_unlock(&lock);
        have -= end + 4 - head;
        memmove(head, end + 4, have);
        head[have] = 0;

        enum form f;
        int chunked = strstr(path, "-chunked") != NULL;
        if (form_of(path + 1, &f) < 0) {
            putf(fd, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
            continue;
        }
        if (first >= SIZE) {
            if (putf(fd, "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */%" PRIu64
                     "\r\nContent-Length: 0\r\n\r\n", (uint64_t)SIZE) < 0)
                goto done;
            continue;
        }
        uint64_t len = f == EMPTY ? 0 : last - first + 1;
        char cr[128];
        switch (f) {
        case NO_LAST:
        case EMPTY:
            snprintf(cr, sizeof(cr), "bytes %" PRIu64 "-/%" PRIu64, first, (uint64_t)SIZE);
            break;
        case STAR_LAST:
            snprintf(cr, sizeof(cr), "bytes %" PRIu64 "-*/%" PRIu64, first, (uint64_t)SIZE);
            break;
        case HUGE_LAST:
            snprintf(cr, sizeof(cr), "bytes %" PRIu64 "-18446744073709551615/*", first);
            break;
        case PAST_END:
            snprintf(cr, sizeof(cr), "bytes %" PRIu64 "-%" PRIu64 "/%" PRIu64, first,
                     (uint64_t)SIZE, (uint64_t)SIZE);
            break;
        case UPPER_UNIT:
            snprintf(cr, sizeof(cr), "Bytes %" PRIu64 "-%" PRIu64 "/%" PRIu64, first, last,
                     (uint64_t)SIZE);
            break;
        case LONG_RANGE: // names more than the body it sends
            snprintf(cr, sizeof(cr), "bytes %" PRIu64 "-%" PRIu64 "/%" PRIu64, first,
                     (uint64_t)SIZE - 1, (uint64_t)SIZE);
            break;
        }
        char hdr[512];
        int n = snprintf(hdr, sizeof(hdr), "HTTP/1.1 206 Partial Content\r\nAccept-Ranges: bytes\r\n"
                         "Content-Range: %s\r\n", cr);
        if (chunked)
            n += snprintf(hdr + n, sizeof(hdr) - n, "Transfer-Encoding: chunked\r\n\r\n");
        else
            n += snprintf(hdr + n, sizeof(hdr) - n, "Content-Length: %" PRIu64 "\r\n\r\n", len);
        if (put(fd, hdr, n) < 0)
            goto done;
        for (uint64_t sent = 0; sent < len;) {
            size_t k = len - sent < sizeof(body) ? len - sent : sizeof(body);
            for (size_t i = 0; i < k; i++)
                body[i] = byte_at(first + sent + i);
            if ((chunked && putf(fd, "%zx\r\n", k) < 0) || put(fd, body, k) < 0 ||
                (chunked && put(fd, "\r\n", 2) < 0))
                goto done;
            sent += k;
        }
        if (chunked && put(fd, "0\r\n\r\n", 5) < 0)
            goto done;
    }
done:
    close(fd);
    return NULL;
}

static void *acceptor(void *arg)
{
    int lfd = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept(lfd, NULL, NULL);
        if (fd < 0)
            continue;
        pthread_mutex_lock(&lock);
        nb_conns++;
        pthread_mutex_unlock(&lock);
        pthread_t t;
        pthread_create(&t, NULL, serve, (void *)(intptr_t)fd);
        pthread_detach(t);
    }
    return NULL;
}

static void start_server(void)
{
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof(addr);
    if (lfd < 0 || bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(lfd, 64) < 0 ||
        getsockname(lfd, (struct sockaddr *)&addr, &len) < 0) {
        perror("server");
        exit(2);
    }
    port = ntohs(addr.sin_port);
    pthread_t t;
    pthread_create(&t, NULL, acceptor, (void *)(intptr_t)lfd);
}

// What mpv's stream_lavf sets on every open, then the profile under test.
#define MPV "reconnect=1:reconnect_delay_max=2:user_agent=libmpv:timeout=5000000"
#define LEGACY MPV
#define KEEPALIVE MPV ":multiple_requests=1:short_seek_size=262144"
#define BOUNDED MPV ":multiple_requests=1:initial_request_size=1048576:short_seek_size=1048576"

static AVIOContext *open_url(const char *name, const char *path, const char *opts, int *err)
{
    char url[128];
    AVDictionary *dict = NULL;
    AVIOContext *io = NULL;
    snprintf(url, sizeof(url), "http://127.0.0.1:%d%s", port, path);
    av_dict_parse_string(&dict, opts, "=", ":", 0);
    *err = avio_open2(&io, url, AVIO_FLAG_READ, NULL, &dict);
    av_dict_free(&dict);
    return *err < 0 ? NULL : io;
}

static void reset(void)
{
    pthread_mutex_lock(&lock);
    nb_conns = nb_reqs = 0;
    pthread_mutex_unlock(&lock);
}

static int counts(int *conns)
{
    pthread_mutex_lock(&lock);
    int r = nb_reqs;
    if (conns)
        *conns = nb_conns;
    pthread_mutex_unlock(&lock);
    return r;
}

static int read_check(const char *name, AVIOContext *io, uint64_t off, int len)
{
    static uint8_t buf[65536];
    for (int done = 0; done < len;) {
        int want = len - done < (int)sizeof(buf) ? len - done : (int)sizeof(buf);
        int n = avio_read(io, buf, want);
        if (n <= 0) {
            fail("%s: read at %" PRIu64 " returned %s", name, off + done, n ? av_err2str(n) : "0");
            return -1;
        }
        for (int i = 0; i < n; i++) {
            if (buf[i] != byte_at(off + done + i)) {
                fail("%s: wrong byte at %" PRIu64, name, off + done + i);
                return -1;
            }
        }
        done += n;
    }
    return 0;
}

static int seek_to(const char *name, AVIOContext *io, uint64_t off)
{
    int64_t r = avio_seek(io, off, SEEK_SET);
    if (r != (int64_t)off) {
        fail("%s: seek to %" PRIu64 " returned %" PRId64, name, off, r);
        return -1;
    }
    return 0;
}

static void expect_eof(const char *name, AVIOContext *io, const char *where)
{
    uint8_t b;
    int n = avio_read(io, &b, 1);
    if (n != AVERROR_EOF)
        fail("%s: %s: read returned %d, want EOF", name, where, n);
}

// An open, the index at the end, a resume point and a seek backwards; every
// byte checked.
static void walk(const char *name, const char *path, const char *opts, int known_size)
{
    int err;
    reset();
    AVIOContext *io = open_url(name, path, opts, &err);
    if (!io) {
        fail("%s: open returned %s", name, av_err2str(err));
        return;
    }
    if (known_size && avio_size(io) != (int64_t)SIZE)
        fail("%s: size %" PRId64, name, avio_size(io));
    if (!(io->seekable & AVIO_SEEKABLE_NORMAL))
        fail("%s: not seekable", name);
    if (!read_check(name, io, 0, 300000) && !seek_to(name, io, SIZE - 90000) &&
        !read_check(name, io, SIZE - 90000, 90000)) {
        expect_eof(name, io, "end of file");
        if (!seek_to(name, io, 10 * MiB + 3) && !read_check(name, io, 10 * MiB + 3, 2 * MiB) &&
            !seek_to(name, io, 100000))
            read_check(name, io, 100000, 50000);
    }
    avio_closep(&io);
    // Four places read, a bounded range continued once or twice each: a
    // range that never ends, or ends at once, shows up as many more.
    if (counts(NULL) > 16)
        fail("%s: %d requests", name, counts(NULL));
}

int main(void)
{
    static const char *const forms[] = {"nolast", "starlast", "hugelast", "pastend", "upper", "longrange"};
    static const struct { const char *name, *opts; } profiles[] = {
        {"legacy", LEGACY}, {"keepalive", KEEPALIVE}, {"bounded", BOUNDED}};
    char name[96], path[64];
    int err, conns;

    signal(SIGPIPE, SIG_IGN);
    av_log_set_level(AV_LOG_FATAL);
    avformat_network_init();
    start_server();

    for (int f = 0; f < (int)(sizeof(forms) / sizeof(forms[0])); f++) {
        for (int c = 0; c < 2; c++) {
            for (int p = 0; p < 3; p++) {
                snprintf(path, sizeof(path), "/%s%s", forms[f], c ? "-chunked" : "");
                snprintf(name, sizeof(name), "%s %s", path + 1, profiles[p].name);
                walk(name, path, profiles[p].opts, strcmp(forms[f], "hugelast"));
            }
        }
    }

    // A bounded first range is read on into the rest on the same connection,
    // once, whichever way the reply gave its end.
    for (int f = 0; f < (int)(sizeof(forms) / sizeof(forms[0])); f++) {
        for (int c = 0; c < 2; c++) {
            snprintf(path, sizeof(path), "/%s%s", forms[f], c ? "-chunked" : "");
            snprintf(name, sizeof(name), "%s continue", path + 1);
            reset();
            AVIOContext *io = open_url(name, path, BOUNDED, &err);
            if (!io) {
                fail("%s: open returned %s", name, av_err2str(err));
                continue;
            }
            read_check(name, io, 0, 3 * MiB);
            avio_closep(&io);
            int reqs = counts(&conns);
            if (conns != 1 || reqs != 2)
                fail("%s: %d connection(s), %d request(s); want 1, 2", name, conns, reqs);
        }
    }

    // A partial reply with nothing in it is refused, not asked for again and
    // again.
    for (int c = 0; c < 2; c++) {
        for (int p = 0; p < 3; p++) {
            snprintf(path, sizeof(path), "/empty%s", c ? "-chunked" : "");
            snprintf(name, sizeof(name), "%s %s", path + 1, profiles[p].name);
            reset();
            AVIOContext *io = open_url(name, path, profiles[p].opts, &err);
            if (io) {
                uint8_t buf[16];
                int n = avio_read(io, buf, sizeof(buf));
                if (n >= 0)
                    fail("%s: read returned %d, want an error", name, n);
                avio_closep(&io);
            }
            if (counts(NULL) > 8)
                fail("%s: %d requests", name, counts(NULL));
        }
    }

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("test_http_content_range: ok\n");
    return 0;
}
