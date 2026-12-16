// Regression and measurement for mpv patch 0318 (stream/http_parallel.c:
// one http(s) file through several connections), linked by
// test_http_parallel.sh against a minimal host build of the patched FFmpeg
// (http and tcp, with patches 0080/0081). The servers run on loopback in this
// process and model a slow network: every connection is limited to a rate
// and every reply waits a round trip before its first byte, as a single TCP
// connection over a long path is.
//
// What must hold:
//   - every byte read is the byte the resource has at that offset, through
//     the walk mpv's stream layer makes (headers, the index at the end, the
//     middle, back, the very end), at 2, 4 and 8 connections;
//   - sequential reading over rate-limited connections is faster than one
//     connection: printed, and at least 2x with 4 connections;
//   - a connection cut in the middle of a reply is retried, and the bytes are
//     still right;
//   - a server that refuses connections beyond two is read through the two;
//   - a seek away stops fetches outside the new window: what was received
//     and never read stays small;
//   - a reader that cannot be made leaves the caller's open connection open
//     and unread, to read the file through alone;
//   - every connection's thread is named (thread_start) before it calls into
//     FFmpeg, so the lines FFmpeg logs for it (a 404) reach the player whose
//     stream it is (common/av_log.c routes by the calling thread);
//   - with a read timeout, a request that is sent nothing is asked for again
//     on a new connection, and a server that stays silent fails the read
//     after two such waits instead of keeping the reader waiting;
//   - (0416) a reader made to use one connection uses one, open-ended, with
//     no request of its own; asked for more it reads faster; asked to go back
//     to one it closes the others;
//   - connections ahead of the reader ask for lanes of chunks, not a request
//     per chunk;
//   - a server that answers new requests late (while it sends on the replies
//     it has answered) never fails the read, even with a read timeout
//     shorter than the lateness;
//   - (0417) a resume read on to the end at full speed opens 6 connections
//     every time, as test 9's does: no reply the reader runs up to is given
//     up for a request of its own;
//   - (0418) a server that throttles (429, or 503 with a Retry-After, in
//     seconds or as a date) is asked nothing new until it said, on any
//     connection, and no connection is opened for it meanwhile; the replies
//     it sends are read on, and the read never fails.
//
// With "races" as its argument it runs only a walk of seeks over connections
// that open, are cut, are refused and are closed, for a build with
// ThreadSanitizer (test_http_parallel.sh makes one): a worker's connection
// and where it stands are read by the other workers and by a seek, so they
// change under the lock.
#define _GNU_SOURCE // memmem, strcasestr
#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <libavformat/avformat.h>
#include <libavformat/avio.h>
#include <libavutil/dict.h>

#include "stream/http_parallel.h"

#define MiB (1024 * 1024)
#define SIZE (96ll * MiB + 12345)

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %d: ", __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } else { printf("ok: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t byte_at(int64_t off) { return (uint8_t)((off * 2654435761u) >> 13); }

struct server {
    int fd, port;
    int64_t size;          // the resource's, 0: SIZE
    int64_t rate;          // bytes per second per connection, 0: unlimited
    int latency_ms;        // before each reply's first byte
    int max_connections;   // refuse beyond this many at once, 0: any
    atomic_int cut_once;   // cut the next reply after 300 KiB
    atomic_int failing;    // answer 502 and cut every reply
    atomic_int missing;    // answer 404 and cut every reply
    atomic_int errors;     // answered so
    atomic_int silent;     // answer nothing: a request waits for ever
    atomic_int silent_requests; // so many requests are not answered
    atomic_int stall_once; // the next reply stops after 300 KiB, connection kept
    int late_ms;           // requests are answered this late ...
    atomic_int late_skip;  // ... but for this many first ones
    atomic_int open_now, connections, requests;
    // (0418) Until busy_until (now()), every request is answered busy_status
    // with a Retry-After to then, in seconds or (busy_date) as a date, and
    // the connection kept; busy_answers counts them, the first at
    // first_busy, and asked_early the requests made from half a second
    // after the first until then (a client that honours it makes none).
    _Atomic double busy_until, first_busy;
    int busy_status;
    bool busy_date;
    atomic_int busy_answers, asked_early, busy_connections;
};

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void sleep_s(double s)
{
    if (s <= 0) return;
    struct timespec ts = {(time_t)s, (long)((s - (time_t)s) * 1e9)};
    nanosleep(&ts, NULL);
}

struct conn { struct server *s; int fd; };

static void *serve_conn(void *arg)
{
    struct conn *c = arg;
    struct server *s = c->s;
    char req[4096];
    int have = 0;
    while (1) {
        char *end;
        while (!(end = memmem(req, have, "\r\n\r\n", 4))) {
            if (have == sizeof(req)) goto done;
            int r = recv(c->fd, req + have, sizeof(req) - have, 0);
            if (r <= 0) goto done;
            have += r;
        }
        int hlen = end + 4 - req;
        atomic_fetch_add(&s->requests, 1);
        int64_t size = s->size ? s->size : SIZE;
        int64_t from = 0, to = size - 1;
        char *range = strcasestr(req, "\r\nRange: bytes=");
        if (range && range < end) {
            from = strtoll(range + 15, &range, 10);
            if (*range == '-' && range[1] >= '0' && range[1] <= '9')
                to = strtoll(range + 1, NULL, 10);
        }
        if (to > size - 1) to = size - 1;
        bool close_after = strcasestr(req, "Connection: close") && strcasestr(req, "Connection: close") < end;
        memmove(req, req + hlen, have - hlen);
        have -= hlen;
        sleep_s(s->latency_ms / 1000.0);
        if (s->late_ms && atomic_fetch_sub(&s->late_skip, 1) <= 0)
            sleep_s(s->late_ms / 1000.0);
        double busy_until = atomic_load(&s->busy_until), t = now();
        if (t < busy_until) {
            double first = 0;
            atomic_compare_exchange_strong(&s->first_busy, &first, t);
            if (t > atomic_load(&s->first_busy) + 0.5)
                atomic_fetch_add(&s->asked_early, 1);
            atomic_fetch_add(&s->busy_answers, 1);
            int secs = (int)ceil(busy_until - t);
            char when[64];
            if (s->busy_date) {
                time_t at = time(NULL) + secs + 1;
                struct tm tm;
                strftime(when, sizeof(when), "%a, %d %b %Y %H:%M:%S GMT", gmtime_r(&at, &tm));
            } else {
                snprintf(when, sizeof(when), "%d", secs);
            }
            char busy[256];
            int n = snprintf(busy, sizeof(busy), "HTTP/1.1 %d %s\r\nRetry-After: %s\r\n"
                             "Content-Length: 0\r\n\r\n", s->busy_status,
                             s->busy_status == 429 ? "Too Many Requests" : "Service Unavailable", when);
            if (send(c->fd, busy, n, 0) != n) goto done;
            if (close_after) goto done;
            continue;
        }
        bool unanswered = atomic_load(&s->silent);
        for (int left = atomic_load(&s->silent_requests); !unanswered && left > 0;)
            unanswered = atomic_compare_exchange_weak(&s->silent_requests, &left, left - 1);
        if (unanswered) {
            // Held until the client gives the connection up.
            while (recv(c->fd, req, sizeof(req), 0) > 0) {}
            goto done;
        }
        char head[512];
        if (atomic_load(&s->missing)) {
            const char *error = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            send(c->fd, error, strlen(error), 0);
            goto done;
        }
        if (atomic_load(&s->failing)) {
            atomic_fetch_add(&s->errors, 1);
            const char *error = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n";
            send(c->fd, error, strlen(error), 0);
            continue;
        }
        int n = snprintf(head, sizeof(head),
            "HTTP/1.1 206 Partial Content\r\nContent-Length: %" PRId64 "\r\nAccept-Ranges: bytes\r\n"
            "Content-Range: bytes %" PRId64 "-%" PRId64 "/%lld\r\n%s\r\n",
            to - from + 1, from, to, (long long)size, close_after ? "Connection: close\r\n" : "");
        if (send(c->fd, head, n, 0) != n) goto done;
        bool cut = atomic_exchange(&s->cut_once, 0);
        bool stall = atomic_exchange(&s->stall_once, 0);
        double t0 = now();
        int64_t sent = 0;
        uint8_t buf[16384];
        while (from + sent <= to) {
            if ((cut && sent >= 300 * 1024) || atomic_load(&s->failing) || atomic_load(&s->missing)) goto done;
            if ((stall && sent >= 300 * 1024) || atomic_load(&s->silent)) {
                while (recv(c->fd, req, sizeof(req), 0) > 0) {}
                goto done;
            }
            int64_t k = to - from - sent + 1;
            if (k > (int64_t)sizeof(buf)) k = sizeof(buf);
            for (int i = 0; i < k; i++) buf[i] = byte_at(from + sent + i);
            ssize_t w = send(c->fd, buf, k, 0);
            if (w <= 0) goto done;
            sent += w;
            if (s->rate)
                sleep_s(t0 + (double)sent / s->rate - now());
        }
        if (close_after) goto done;
    }
done:
    close(c->fd);
    atomic_fetch_sub(&s->open_now, 1);
    free(c);
    return NULL;
}

static void *accept_loop(void *arg)
{
    struct server *s = arg;
    while (1) {
        int fd = accept(s->fd, NULL, NULL);
        if (fd < 0) continue;
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        // A small send buffer, so the rate limit is what the client sees.
        int sndbuf = 65536;
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));
        if (s->max_connections && atomic_load(&s->open_now) >= s->max_connections) {
            const char *busy = "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            send(fd, busy, strlen(busy), 0);
            close(fd);
            continue;
        }
        atomic_fetch_add(&s->open_now, 1);
        atomic_fetch_add(&s->connections, 1);
        double busy_until = atomic_load(&s->busy_until), first = atomic_load(&s->first_busy);
        if (first && now() < busy_until)
            atomic_fetch_add(&s->busy_connections, 1);
        struct conn *c = malloc(sizeof(*c));
        c->s = s;
        c->fd = fd;
        pthread_t t;
        pthread_create(&t, NULL, serve_conn, c);
        pthread_detach(t);
    }
    return NULL;
}

static struct server *start_server(int64_t rate, int latency_ms, int max_connections)
{
    struct server *s = calloc(1, sizeof(*s));
    s->rate = rate;
    s->latency_ms = latency_ms;
    s->max_connections = max_connections;
    s->fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(s->fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    bind(s->fd, (struct sockaddr *)&a, sizeof(a));
    socklen_t len = sizeof(a);
    getsockname(s->fd, (struct sockaddr *)&a, &len);
    s->port = ntohs(a.sin_port);
    listen(s->fd, 64);
    pthread_t t;
    pthread_create(&t, NULL, accept_loop, s);
    pthread_detach(t);
    return s;
}

// As stream_lavf.c opens a file.
static AVDictionary *options(void)
{
    AVDictionary *d = NULL;
    av_dict_set(&d, "reconnect", "1", 0);
    av_dict_set(&d, "reconnect_delay_max", "7", 0);
    av_dict_set(&d, "multiple_requests", "1", 0);
    av_dict_set(&d, "short_seek_size", "262144", 0);
    return d;
}

static void url_of(struct server *s, char *buf, size_t size)
{
    snprintf(buf, size, "http://127.0.0.1:%d/file.mkv", s->port);
}

static volatile int cancelled;
static int cancelled_cb(void *ctx) { return cancelled; }
static double cpu_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static volatile int adopt_abort;
static int primary_interrupt(void *ctx) { return adopt_abort; }

// Given to the readers open_parallel() makes, or NULL.
static void (*thread_start)(void *ctx);
static int64_t read_timeout_ms;
static int start_connections;

static double t_start;
static void debug_log(void *ctx, int level, const char *msg)
{
    printf("  [%.2f] %s", now() - t_start, msg);
}

static struct mp_http_parallel *open_parallel(struct server *s, int connections, int64_t chunk)
{
    char url[128];
    url_of(s, url, sizeof(url));
    AVDictionary *d = options(), *copy = NULL;
    av_dict_copy(&copy, d, 0);
    AVIOContext *avio = NULL;
    adopt_abort = 0;
    AVIOInterruptCB cb = {.callback = primary_interrupt};
    if (avio_open2(&avio, url, AVIO_FLAG_READ, &cb, &d) < 0) {
        printf("cannot open %s\n", url);
        exit(2);
    }
    av_dict_free(&d);
    struct mp_http_parallel_params params = {
        .url = url, .options = copy, .size = avio_size(avio), .connections = connections,
        .chunk_size = chunk, .sequential_threshold = 512 * 1024, .adopt = avio,
        .adopt_abort = &adopt_abort, .thread_start = thread_start,
        .read_timeout_ms = read_timeout_ms, .start_connections = start_connections,
        .log = getenv("HP_LOG") ? debug_log : NULL,
    };
    struct mp_http_parallel *p = mp_http_parallel_create(&params);
    av_dict_free(&copy);
    return p;
}

// As open_parallel(), with the reader's threshold stream_lavf.c gives it.
static struct mp_http_parallel *open_parallel_as_mpv(struct server *s, int connections)
{
    char url[128];
    url_of(s, url, sizeof(url));
    AVDictionary *d = options(), *copy = NULL;
    av_dict_copy(&copy, d, 0);
    AVIOContext *avio = NULL;
    adopt_abort = 0;
    AVIOInterruptCB cb = {.callback = primary_interrupt};
    if (avio_open2(&avio, url, AVIO_FLAG_READ, &cb, &d) < 0) {
        printf("cannot open %s\n", url);
        exit(2);
    }
    av_dict_free(&d);
    struct mp_http_parallel_params params = {
        .url = url, .options = copy, .size = avio_size(avio), .connections = connections,
        .chunk_size = 2 * MiB, .sequential_threshold = 4 * MiB, .adopt = avio,
        .adopt_abort = &adopt_abort,
    };
    struct mp_http_parallel *p = mp_http_parallel_create(&params);
    av_dict_free(&copy);
    return p;
}

static bool retry_failed;

// Reads [pos, pos + len) and checks every byte.
static bool read_check(struct mp_http_parallel *p, int64_t pos, int64_t len)
{
    mp_http_parallel_seek(p, pos);
    static uint8_t buf[1 << 20];
    int retries = 0;
    while (len > 0) {
        int want = len > (int64_t)sizeof(buf) ? (int)sizeof(buf) : (int)len;
        int r = mp_http_parallel_read(p, buf, want);
        if (r < 0 && retry_failed && retries++ < 20) {
            mp_http_parallel_retry(p);
            continue;
        }
        if (r <= 0) {
            printf("read at %" PRId64 " returned %d\n", pos, r);
            return false;
        }
        for (int i = 0; i < r; i++) {
            if (buf[i] != byte_at(pos + i)) {
                printf("wrong byte at %" PRId64 "\n", pos + i);
                return false;
            }
        }
        pos += r;
        len -= r;
    }
    return true;
}

static double read_plain(struct server *s, int64_t len)
{
    char url[128];
    url_of(s, url, sizeof(url));
    AVDictionary *d = options();
    AVIOContext *avio = NULL;
    double t0 = now();
    if (avio_open2(&avio, url, AVIO_FLAG_READ, NULL, &d) < 0) exit(2);
    av_dict_free(&d);
    static uint8_t buf[1 << 17];
    int64_t got = 0;
    while (got < len) {
        int r = avio_read_partial(avio, buf, sizeof(buf));
        if (r <= 0) break;
        got += r;
    }
    avio_closep(&avio);
    return now() - t0;
}

struct fail_for { struct server *s; double seconds; };

// FFmpeg's log lines by the thread that logged them: one the reader named
// (thread_start), or another one that is not the test's own.
static pthread_t main_thread;
static _Thread_local int thread_named;
static atomic_int threads_named, lines_named, lines_unnamed;
static void name_thread(void *ctx)
{
    thread_named = 1;
    atomic_fetch_add(&threads_named, 1);
}
static void count_line(void *ptr, int level, const char *fmt, va_list vl)
{
    if (pthread_equal(pthread_self(), main_thread))
        return;
    atomic_fetch_add(thread_named ? &lines_named : &lines_unnamed, 1);
}

static void *fail_server(void *arg)
{
    struct fail_for *f = arg;
    sleep_s(0.4);
    atomic_store(&f->s->failing, 1);
    sleep_s(f->seconds);
    atomic_store(&f->s->failing, 0);
    return NULL;
}

// Seeks all over the resource while connections open, are cut and close,
// over a fast server and one that takes two connections at a time.
static int races(void)
{
    struct server *fast = start_server(0, 0, 0);
    struct server *capped = start_server(20000000, 2, 2);
    struct server *servers[] = {fast, capped};
    uint64_t seed = 12345;
    bool ok = true;
    for (int s = 0; s < 2; s++) {
        struct mp_http_parallel *p = open_parallel(servers[s], 4, 1 * MiB);
        for (int n = 0; n < 40 && ok; n++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            int64_t pos = (int64_t)((seed >> 16) % (uint64_t)(SIZE - 4 * MiB));
            if (n % 7 == 3)
                atomic_store(&servers[s]->cut_once, 1);
            ok = read_check(p, pos, n % 3 ? 300 * 1024 : 3 * MiB);
        }
        mp_http_parallel_destroy(p);
    }
    CHECK(ok, "a walk of seeks over connections that open, are cut and are refused reads every byte right");
    // (0416) The same over a server that answers new requests late, with a
    // read timeout shorter than that: requests asked again alongside late
    // ones, replies that take a late request's chunk over, and the number of
    // connections changed under the walk. On one connection there is no
    // other to ask alongside, and a read fails: it is asked again, as the
    // stream layer does (0415).
    retry_failed = true;
    struct server *late = start_server(20000000, 2, 0);
    late->late_ms = 500;
    read_timeout_ms = 200;
    struct mp_http_parallel *p = open_parallel(late, 4, 1 * MiB);
    read_timeout_ms = 0;
    for (int n = 0; n < 30 && ok; n++) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        int64_t pos = (int64_t)((seed >> 16) % (uint64_t)(SIZE - 8 * MiB));
        if (n % 5 == 2)
            mp_http_parallel_set_connections(p, n % 2 ? 1 : 4, "walk");
        ok = read_check(p, pos, n % 3 ? 300 * 1024 : 6 * MiB);
    }
    mp_http_parallel_destroy(p);
    retry_failed = false;
    CHECK(ok, "a walk over a server that answers late, with connections added and dropped, reads every byte right");
    printf(failures ? "%d FAILED\n" : "http parallel races: walk done\n", failures);
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    av_log_set_level(AV_LOG_QUIET);
    avformat_network_init();
    if (argc > 1 && !strcmp(argv[1], "races"))
        return races();
    if (argc > 1 && !strcmp(argv[1], "late"))
        goto late;
    if (argc > 1 && !strcmp(argv[1], "throttle"))
        goto throttle;
    if (argc > 1 && !strcmp(argv[1], "resume"))
        goto resume;

    // 1. Every byte right through the stream layer's walk.
    struct server *fast = start_server(0, 0, 0);
    for (int connections = 2; connections <= 8; connections *= 2) {
        struct mp_http_parallel *p = open_parallel(fast, connections, 2 * MiB);
        bool ok = read_check(p, 0, 300 * 1024) &&              // headers
                  read_check(p, SIZE - 200 * 1024, 200 * 1024) && // index at the end
                  read_check(p, 0, 9 * MiB + 77) &&             // the start again, on
                  read_check(p, 40 * MiB + 3, 21 * MiB) &&      // a seek into the middle
                  read_check(p, 7 * MiB - 5, 3 * MiB) &&        // back
                  read_check(p, SIZE - 1, 1);                   // the very end
        uint8_t b;
        mp_http_parallel_seek(p, SIZE);
        ok = ok && mp_http_parallel_read(p, &b, 1) == 0;
        CHECK(ok, "%d connections: every byte of the walk is right, and the end reads as the end", connections);
        mp_http_parallel_destroy(p);
    }

    // 2. A slow network: 2 MB/s per connection, 40 ms before each reply.
    struct server *slow = start_server(2000000, 40, 0);
    int64_t len = 24 * MiB;
    double plain = read_plain(slow, len);
    for (int connections = 2; connections <= 8; connections *= 2) {
        int before = atomic_load(&slow->connections);
        double t0 = now();
        struct mp_http_parallel *p = open_parallel(slow, connections, 2 * MiB);
        bool ok = read_check(p, 0, len);
        double t = now() - t0;
        struct mp_http_parallel_stats st;
        mp_http_parallel_get_stats(p, &st);
        mp_http_parallel_destroy(p);
        printf("info: %d MiB sequential at 2 MB/s per connection, 40 ms per reply: one connection %.2f s "
               "(%.1f MB/s), %d connections %.2f s (%.1f MB/s), %.1fx; %d connections opened, %" PRId64
               " requests, %" PRId64 " KiB unread\n", (int)(len / MiB), plain, len / plain / 1e6, connections,
               t, len / t / 1e6, plain / t, atomic_load(&slow->connections) - before, st.requests,
               st.wasted / 1024);
        CHECK(ok, "%d connections over the slow network read every byte right", connections);
        if (connections == 4)
            CHECK(plain / t >= 2.0, "4 connections are at least twice as fast (%.1fx)", plain / t);
    }

    // 3. Start of playback: the first 4 MiB after a resume, as the demuxer
    // asks for them (time to first bytes and to a filled start).
    {
        struct mp_http_parallel *p = open_parallel(slow, 4, 2 * MiB);
        int requests = atomic_load(&slow->requests);
        double t0 = now();
        bool ok = read_check(p, 30 * MiB, 1);
        double first = now() - t0;
        requests = atomic_load(&slow->requests) - requests;
        ok = ok && read_check(p, 30 * MiB + 1, 8 * MiB + 64 * 1024 - 1);
        double filled = now() - t0;
        mp_http_parallel_destroy(p);
        char url[128];
        url_of(slow, url, sizeof(url));
        AVDictionary *d = options();
        AVIOContext *avio = NULL;
        avio_open2(&avio, url, AVIO_FLAG_READ, NULL, &d);
        av_dict_free(&d);
        static uint8_t buf[1 << 17];
        t0 = now();
        avio_seek(avio, 30 * MiB, SEEK_SET);
        int64_t got = 0;
        double pfirst = 0;
        while (got < 8 * MiB + 64 * 1024) {
            int r = avio_read_partial(avio, buf, sizeof(buf));
            if (r <= 0) break;
            if (!got) pfirst = now() - t0;
            got += r;
        }
        double pfilled = now() - t0;
        avio_closep(&avio);
        printf("info: resume mid-file, slow network: first bytes %.0f ms after %d request(s) (one connection "
               "%.0f ms), 8 MiB in %.2f s (one connection %.2f s)\n", first * 1000, requests, pfirst * 1000,
               filled, pfilled);
        CHECK(ok && first < pfirst + 0.1, "a resume's first bytes come no later than with one connection");
    }

    // 4. A connection cut mid-reply is retried.
    {
        struct mp_http_parallel *p = open_parallel(fast, 4, 2 * MiB);
        atomic_store(&fast->cut_once, 1);
        bool ok = read_check(p, 10 * MiB, 20 * MiB);
        struct mp_http_parallel_stats st;
        mp_http_parallel_get_stats(p, &st);
        mp_http_parallel_destroy(p);
        CHECK(ok, "a reply cut short is fetched again and every byte is right (%" PRId64 " retries)", st.retries);
    }

    // 5. A server that takes two connections at once.
    {
        struct server *capped = start_server(4000000, 10, 2);
        struct mp_http_parallel *p = open_parallel(capped, 4, 1 * MiB);
        bool ok = read_check(p, 0, 16 * MiB);
        mp_http_parallel_destroy(p);
        CHECK(ok, "a server limited to two connections is read through them");
    }

    // 6. Seeking away stops what the reader left.
    {
        struct mp_http_parallel *p = open_parallel(slow, 4, 2 * MiB);
        bool ok = read_check(p, 0, 3 * MiB);  // the window opens
        ok = ok && read_check(p, 60 * MiB, 100 * 1024);
        sleep_s(0.5);
        struct mp_http_parallel_stats st;
        mp_http_parallel_get_stats(p, &st);
        mp_http_parallel_destroy(p);
        CHECK(ok && st.wasted < 6 * MiB, "a seek away leaves %" PRId64 " KiB unread", st.wasted / 1024);
    }

    // 7. The server answers with errors for a while (a restart behind a
    // proxy): no flood of requests, the read goes on after it, and every
    // connection is used again (patch 0333).
    {
        struct server *proxy = start_server(4000000, 30, 0);
        struct mp_http_parallel *p = open_parallel(proxy, 4, 1 * MiB);
        bool ok = read_check(p, 0, 12 * MiB);
        struct fail_for f = {proxy, 3.5};
        pthread_t t;
        pthread_create(&t, NULL, fail_server, &f);
        ok = ok && read_check(p, 12 * MiB, 20 * MiB);
        pthread_join(t, NULL);
        int errors = atomic_load(&proxy->errors);
        double t0 = now();
        ok = ok && read_check(p, 32 * MiB, 24 * MiB);
        double rate = 24 * MiB / (now() - t0) / 1e6;
        mp_http_parallel_destroy(p);
        CHECK(ok && errors < 60 && rate > 11, "an outage of 3.5 s: %d requests answered with an error, "
              "%.1f MB/s after it (one connection gives 4)", errors, rate);
    }

    // 8. A server that is never back: the read fails, in bounded time.
    {
        struct server *gone = start_server(4000000, 5, 0);
        struct mp_http_parallel *p = open_parallel(gone, 4, 1 * MiB);
        bool ok = read_check(p, 0, 6 * MiB);
        atomic_store(&gone->missing, 1);
        double t0 = now();
        bool more = read_check(p, 6 * MiB, 40 * MiB);
        double took = now() - t0;
        mp_http_parallel_destroy(p);
        CHECK(ok && !more && took < 60, "a resource that is gone (404) fails the read (after %.1f s)", took);
    }

    // 9. A resume as mpv makes it on a fast network: the headers, the index
    // at the end (Cues, read in part), then the place to resume from, read
    // on. It opens the same connections every time: the stream layer's, one
    // for the index, the one the reader's open-ended reply is replaced by
    // once it reads on, and one for each other connection; the index's
    // carries on with the next request. A fetch the reader left that has
    // little left is read out instead of dropping its connection, and the
    // chunk an open-ended reply is about to run on into is not asked for
    // again on another one.
    {
        struct server *lan = start_server(30000000, 2, 0);
        int runs = 12, same = 0, low = 99, high = 0;
        for (int run = 0; run < runs; run++) {
            int before = atomic_load(&lan->connections);
            struct mp_http_parallel *p = open_parallel_as_mpv(lan, 4);
            bool ok = read_check(p, 0, 1642835) && read_check(p, SIZE - 153575, 100000) &&
                      read_check(p, 50 * MiB + 777777, 24 * MiB);
            mp_http_parallel_destroy(p);
            int n = atomic_load(&lan->connections) - before;
            low = n < low ? n : low;
            high = n > high ? n : high;
            same += ok && n == 6;
        }
        CHECK(same == runs, "a resume over 4 connections opens 6 every time (%d of %d runs; %d to %d)",
              same, runs, low, high);
    }

    // 10. A cancelled stream (mpv's stop, or a cancelled read) that stays
    // open: its connections wait. Each took the next request at once when
    // its fetch was cancelled, which was cancelled like it, round and round.
    {
        struct server *lan = start_server(2000000, 2, 0);
        char url[128];
        url_of(lan, url, sizeof(url));
        AVDictionary *d = options();
        struct mp_http_parallel_params params = {
            .url = url, .options = d, .size = SIZE, .connections = 4, .chunk_size = 2 * MiB,
            .sequential_threshold = 512 * 1024, .interrupt = cancelled_cb,
        };
        cancelled = 0;
        struct mp_http_parallel *p = mp_http_parallel_create(&params);
        av_dict_free(&d);
        bool ok = p && read_check(p, 0, 3 * MiB);
        cancelled = 1;
        uint8_t b;
        mp_http_parallel_seek(p, 30 * MiB);
        int r = mp_http_parallel_read(p, &b, 1);
        sleep_s(0.2); // the fetches under way end
        int before = atomic_load(&lan->connections);
        double cpu = cpu_s();
        sleep_s(1.0);
        cpu = cpu_s() - cpu;
        int opened = atomic_load(&lan->connections) - before;
        CHECK(ok && r == AVERROR_EXIT, "a cancelled read ends at once");
        CHECK(cpu < 0.1 && opened == 0,
              "while cancelled the connections wait (%.3f s of CPU in 1 s, %d opened)", cpu, opened);
        cancelled = 0;
        CHECK(read_check(p, 30 * MiB, 5 * MiB), "and go on once it is over");
        mp_http_parallel_destroy(p);
    }

    // 11. FFmpeg's lines for a connection come from a named thread: the 404
    // of a resource that is gone, logged on every connection's thread, which
    // mpv's av_log callback gives to the oldest player alive unless the
    // thread names its own.
    {
        struct server *gone = start_server(4000000, 5, 0);
        main_thread = pthread_self();
        thread_start = name_thread;
        struct mp_http_parallel *p = open_parallel(gone, 4, 1 * MiB);
        thread_start = NULL;
        bool ok = read_check(p, 0, 3 * MiB);
        av_log_set_callback(count_line);
        atomic_store(&gone->missing, 1);
        bool more = read_check(p, 3 * MiB, 40 * MiB);
        mp_http_parallel_destroy(p);
        av_log_set_callback(av_log_default_callback);
        CHECK(ok && !more && atomic_load(&threads_named) == 4 && atomic_load(&lines_named) > 0 &&
              atomic_load(&lines_unnamed) == 0,
              "every connection's thread is named before FFmpeg logs on it (%d of 4 named; %d lines "
              "from named threads, %d from others)", atomic_load(&threads_named),
              atomic_load(&lines_named), atomic_load(&lines_unnamed));
    }

    // 12. A reader that cannot be made (here its chunk buffers cannot be had;
    // a thread that cannot be started is the other way) gives the caller's
    // connection back open and unread, and the file is read through it.
    // Before, the reader closed it and the stream did not open at all.
    {
        struct server *one = start_server(0, 0, 0);
        char url[128];
        url_of(one, url, sizeof(url));
        AVDictionary *d = options();
        AVIOContext *avio = NULL;
        if (avio_open2(&avio, url, AVIO_FLAG_READ, NULL, &d) < 0) {
            printf("cannot open %s\n", url);
            exit(2);
        }
        struct mp_http_parallel_params params = {
            .url = url, .options = d, .size = avio_size(avio), .connections = 4,
            .chunk_size = 1ll << 50, .sequential_threshold = 512 * 1024, .adopt = avio,
            .adopt_abort = &adopt_abort,
        };
        struct mp_http_parallel *p = mp_http_parallel_create(&params);
        av_dict_free(&d);
        // A connection the reader closed is closed at the server soon after.
        for (int n = 0; n < 50 && atomic_load(&one->open_now); n++)
            sleep_s(0.02);
        bool open = !p && atomic_load(&one->open_now) == 1;
        bool ok = false;
        if (open) {
            static uint8_t buf[1 << 16];
            int64_t pos = 0;
            ok = true;
            while (ok && pos < 3 * MiB) {
                int r = avio_read(avio, buf, sizeof(buf));
                ok = r > 0;
                for (int i = 0; ok && i < r; i++)
                    ok = buf[i] == byte_at(pos + i);
                pos += r;
            }
            avio_closep(&avio);
        }
        CHECK(open && ok && atomic_load(&one->connections) == 1,
              "a reader that cannot be made leaves the connection %s, and the file reads right through it "
              "alone", open ? "open" : "closed");
        if (p)
            mp_http_parallel_destroy(p);
    }

    // 13. A server that takes one connection at a time: the reader falls back
    // to the one it has, and reads on through it about as fast as a plain
    // connection does.
    {
        struct server *single = start_server(2000000, 40, 1);
        int64_t len = 16 * MiB;
        double plain = read_plain(single, len);
        sleep_s(0.1);
        int before = atomic_load(&single->connections);
        double t0 = now();
        struct mp_http_parallel *p = open_parallel(single, 4, 2 * MiB);
        bool ok = read_check(p, 0, len);
        double t = now() - t0;
        struct mp_http_parallel_stats st;
        mp_http_parallel_get_stats(p, &st);
        mp_http_parallel_destroy(p);
        printf("info: one connection allowed, %d MiB: plain %.2f s, through the reader %.2f s; %d connections "
               "opened, %" PRId64 " requests\n", (int)(len / MiB), plain, t,
               atomic_load(&single->connections) - before, st.requests);
        CHECK(ok && t < plain * 1.15, "a server that takes one connection is read through it as fast as plain "
              "(%.2f s, plain %.2f s)", t, plain);
    }

    // 14. A server that sends nothing, with a read timeout (mpv's
    //     --stream-http-read-timeout; the connections have no timeout of
    //     their own here, so nothing else would end the wait): a request that is not answered, or a reply that stops, is
    //     asked for again on a new connection; a server that stays silent
    //     fails the read after two such waits, and is read again once a seek
    //     asks; a slow server that does send is left alone.
    {
        read_timeout_ms = 400;
        struct server *quiet = start_server(4000000, 5, 0);
        struct mp_http_parallel *p = open_parallel(quiet, 4, 1 * MiB);
        bool ok = read_check(p, 0, 3 * MiB);
        struct mp_http_parallel_stats st0, st;
        mp_http_parallel_get_stats(p, &st0);
        atomic_store(&quiet->silent_requests, 1);
        double t0 = now();
        bool unanswered = read_check(p, 40 * MiB, 3 * MiB);
        double t_unanswered = now() - t0;
        mp_http_parallel_get_stats(p, &st);
        CHECK(ok && unanswered && t_unanswered < 3 && st.opens > st0.opens,
              "a request that is not answered is asked again on a new connection (%.2f s)", t_unanswered);
        atomic_store(&quiet->stall_once, 1);
        t0 = now();
        bool stopped = read_check(p, 60 * MiB, 3 * MiB);
        double t_stopped = now() - t0;
        CHECK(stopped && t_stopped < 4, "a reply that stops is fetched on from a new connection (%.2f s)", t_stopped);
        atomic_store(&quiet->silent, 1);
        t0 = now();
        bool silent = read_check(p, 20 * MiB, 3 * MiB);
        double t_silent = now() - t0;
        CHECK(!silent && t_silent >= 0.7 && t_silent < 4,
              "a server that stays silent fails the read after two waits (%.2f s)", t_silent);
        // 0415: the place that failed is read again where it is, with no
        // seek, once the server sends: mp_http_parallel_retry() (the stream
        // layer's read asked again) fetches the chunks that failed anew.
        // Before it, the reader still finds the failure.
        atomic_store(&quiet->silent, 0);
        static uint8_t one[4096];
        CHECK(mp_http_parallel_read(p, one, sizeof(one)) < 0, "a failed chunk stays failed until asked again");
        mp_http_parallel_retry(p);
        t0 = now();
        int64_t at = 20 * MiB;
        bool right = true;
        int got = 0;
        while (got < 2 * MiB && right) {
            int r = mp_http_parallel_read(p, one, sizeof(one));
            right = r > 0;
            for (int i = 0; right && i < r; i++)
                right = one[i] == byte_at(at + got + i);
            got += right ? r : 0;
        }
        CHECK(right && now() - t0 < 3, "a failed chunk asked again is read where it failed (%.2f s)", now() - t0);
        bool elsewhere = read_check(p, 70 * MiB, 2 * MiB);
        bool again = read_check(p, 20 * MiB, 3 * MiB);
        CHECK(elsewhere && again, "the place that failed is read once the server sends and a seek asks again");
        mp_http_parallel_destroy(p);

        struct server *slow = start_server(1000000, 250, 0);
        p = open_parallel(slow, 4, 1 * MiB);
        ok = read_check(p, 0, 6 * MiB);
        mp_http_parallel_get_stats(p, &st);
        mp_http_parallel_destroy(p);
        CHECK(ok && st.retries == 0, "a slow server that sends is not given up (%" PRId64 " retries)", st.retries);
        read_timeout_ms = 0;
    }

    // 15. (0416) One connection at first, as many as asked for when it falls
    //     behind, and back to one.
    {
        struct server *slow2 = start_server(2000000, 40, 0);
        start_connections = 1;
        int before = atomic_load(&slow2->connections);
        double t0 = now();
        struct mp_http_parallel *p = open_parallel(slow2, 4, 2 * MiB);
        start_connections = 0;
        bool ok = read_check(p, 0, 12 * MiB);
        double one = 12 * MiB / (now() - t0) / 1e6;
        struct mp_http_parallel_stats st;
        mp_http_parallel_get_stats(p, &st);
        int opened = atomic_load(&slow2->connections) - before;
        CHECK(ok && opened == 1 && st.requests == 0 && mp_http_parallel_connections(p) == 1,
              "one connection: %d opened, %" PRId64 " requests of its own, %.1f MB/s", opened, st.requests, one);
        mp_http_parallel_set_connections(p, 4, "test");
        t0 = now();
        ok = read_check(p, 12 * MiB, 24 * MiB);
        double four = 24 * MiB / (now() - t0) / 1e6;
        CHECK(ok && four >= 2 * one && mp_http_parallel_connections(p) == 4,
              "asked for 4 it reads faster (%.1f MB/s, one gave %.1f)", four, one);
        // (The lane the one left asked for is read out first, then it goes on
        // with one open-ended request.)
        mp_http_parallel_set_connections(p, 1, "test");
        ok = read_check(p, 36 * MiB, 16 * MiB);
        for (int n = 0; n < 50 && atomic_load(&slow2->open_now) > 1; n++)
            sleep_s(0.02);
        int open = atomic_load(&slow2->open_now);
        mp_http_parallel_get_stats(p, &st);
        int64_t requests = st.requests;
        ok = ok && read_check(p, 52 * MiB, 8 * MiB);
        mp_http_parallel_get_stats(p, &st);
        CHECK(ok && open == 1 && st.requests == requests && mp_http_parallel_connections(p) == 1,
              "back to one: %d connection(s) open, %" PRId64 " requests for the next 8 MiB", open,
              st.requests - requests);
        mp_http_parallel_destroy(p);
    }

    // 16. Connections ahead of the reader ask for lanes of chunks.
    {
        struct mp_http_parallel *p = open_parallel(slow, 4, 2 * MiB);
        bool ok = read_check(p, 0, 48 * MiB);
        struct mp_http_parallel_stats st;
        mp_http_parallel_get_stats(p, &st);
        mp_http_parallel_destroy(p);
        CHECK(ok && st.requests <= 18, "48 MiB over 4 connections: %" PRId64 " requests (a chunk each: 24)",
              st.requests);
    }

late:
    // 17. A server that answers every new request 2 s late, while what it has
    //     answered flows, with a read timeout of 1 s: the reader, paced at
    //     more than one connection gives, reads everything, never fails.
    {
        read_timeout_ms = 1000;
        struct server *late = start_server(2000000, 20, 0);
        late->late_ms = 2000;
        atomic_store(&late->late_skip, 1);
        t_start = now();
        struct mp_http_parallel *p = open_parallel(late, 4, 2 * MiB);
        static uint8_t buf[256 * 1024];
        double t0 = now(), longest = 0;
        int64_t pos = 0, len = 36 * MiB;
        bool ok = true;
        mp_http_parallel_seek(p, 0);
        while (ok && pos < len) {
            sleep_s(t0 + pos / 3e6 - now());
            double w0 = now();
            int r = mp_http_parallel_read(p, buf, sizeof(buf));
            double w = now() - w0;
            longest = w > longest ? w : longest;
            ok = r > 0;
            for (int i = 0; ok && i < r; i++)
                ok = buf[i] == byte_at(pos + i);
            pos += ok ? r : 0;
        }
        struct mp_http_parallel_stats st;
        mp_http_parallel_get_stats(p, &st);
        mp_http_parallel_destroy(p);
        printf("info: late server: %.1f s for %d MiB at 3 MB/s wanted, longest wait %.2f s, %" PRId64
               " requests, %" PRId64 " taken over, %" PRId64 " retries\n", now() - t0, (int)(len / MiB),
               longest, st.requests, st.taken_over, st.retries);
        CHECK(ok, "a server that answers new requests late never fails the read (at %" PRId64 " MiB)", pos / MiB);
        CHECK(longest < 1.5, "and the reader never waits for a late answer (longest wait %.2f s; answers "
              "come 2 s late)", longest);
        read_timeout_ms = 0;
    }

resume:
    // 18. (0417) Test 9's resume, read on to the end of a 400 MiB file at
    //     full speed, as a player filling a large cache does. The reader
    //     catches up with what the connections ahead have, and its own chunk
    //     was asked for open-ended even where another connection's lane was
    //     right after it, or a lane read on into it was made open-ended: that
    //     reply ran into the lane, and was given up there for a request
    //     elsewhere, its connection with it (an open-ended reply is never
    //     read out). A request being made held no lane while its connection
    //     opened, so another connection could ask for a chunk inside it.
    //     Either cost a connection, with nothing logged: 7 or 8 instead of 6
    //     in about half the runs here, and the resume check of the Windows
    //     app's engine tests failed so once.
    {
        struct server *lan = start_server(60000000, 1, 0);
        lan->size = 400ll * MiB + 12345;
        int runs = 8, same = 0, low = 99, high = 0;
        for (int run = 0; run < runs; run++) {
            int before = atomic_load(&lan->connections);
            struct mp_http_parallel *p = open_parallel_as_mpv(lan, 4);
            bool ok = read_check(p, 0, 1642835) && read_check(p, lan->size - 153575, 100000) &&
                      read_check(p, 10 * MiB + 777777, lan->size - 20 * MiB);
            mp_http_parallel_destroy(p);
            int n = atomic_load(&lan->connections) - before;
            low = n < low ? n : low;
            high = n > high ? n : high;
            same += ok && n == 6;
        }
        CHECK(same == runs, "a resume read on to the end of 400 MiB at full speed opens 6 every time "
              "(%d of %d runs; %d to %d)", same, runs, low, high);
    }

throttle:
    // 19. (0418) A server that throttles (a CDN's rate limit): for 3 s it
    //     answers every new request 429 Too Many Requests with a Retry-After
    //     in seconds; another time, 503 with a Retry-After as a date. Each
    //     connection took the refusal for a failed connection, and the chunk
    //     went from each to the next, every time on a new connection, about
    //     every 250 ms, for as long as the server said no: hundreds of
    //     connections against a server that asked for fewer requests.
    for (int phase = 0; phase < 2; phase++) {
        struct server *cdn = start_server(4000000, 20, 0);
        cdn->busy_status = phase ? 503 : 429;
        cdn->busy_date = phase;
        t_start = now();
        struct mp_http_parallel *p = open_parallel(cdn, 4, 1 * MiB);
        bool ok = read_check(p, 0, 8 * MiB);
        double t0 = now(), until = t0 + 3;
        atomic_store(&cdn->busy_until, until);
        int64_t pos = 8 * MiB, during = 0;
        while (ok && pos < 40 * MiB) {
            ok = read_check(p, pos, 1 * MiB);
            pos += 1 * MiB;
            during += now() < until ? 1 * MiB : 0;
        }
        double took = now() - t0;
        struct mp_http_parallel_stats st;
        mp_http_parallel_get_stats(p, &st);
        mp_http_parallel_destroy(p);
        const char *how = phase ? "503 with a Retry-After date" : "429 with a Retry-After in seconds";
        printf("info: %s for 3 s: %d answered so, %d asked before it said, %d connections opened "
               "meanwhile, %d MiB read meanwhile, 32 MiB in %.1f s\n", how,
               atomic_load(&cdn->busy_answers), atomic_load(&cdn->asked_early),
               atomic_load(&cdn->busy_connections), (int)(during / MiB), took);
        CHECK(ok, "a server that throttles (%s) never fails the read", how);
        CHECK(atomic_load(&cdn->busy_answers) >= 1 && atomic_load(&cdn->asked_early) == 0 &&
              atomic_load(&cdn->busy_connections) == 0 && atomic_load(&cdn->busy_answers) <= 4,
              "and is asked nothing before it said (%d asked; %d answered busy, at most one per "
              "connection; %d connections opened)", atomic_load(&cdn->asked_early),
              atomic_load(&cdn->busy_answers), atomic_load(&cdn->busy_connections));
        CHECK(during > 0, "and what it sends meanwhile is read on (%d MiB)", (int)(during / MiB));
        CHECK(st.throttled >= 1, "and it is counted as throttling (%" PRId64 ")", st.throttled);
    }

    // 20. (0419) A server that says its file is nearly INT64_MAX bytes long (its
    //     Content-Range): the count of chunks overflowed and came out
    //     negative, no chunk was ever wanted and the read waited until it
    //     was cancelled. A size the reader cannot count in is read through
    //     the one connection, as without the option (the reader is not
    //     made, the connection stays the caller's); a large real one,
    //     1 TiB, is still read through several.
    {
        struct server *big = start_server(0, 0, 0);
        const int64_t sizes[] = { INT64_MAX - 1000, INT64_MAX - 2 * MiB, INT64_MAX / 4 + 1, 1LL << 40 };
        for (int k = 0; k < 4; k++) {
            big->size = sizes[k];
            char url[128];
            url_of(big, url, sizeof(url));
            AVDictionary *d = options(), *copy = NULL;
            av_dict_copy(&copy, d, 0);
            AVIOContext *avio = NULL;
            adopt_abort = 0;
            AVIOInterruptCB cb = {.callback = primary_interrupt};
            if (avio_open2(&avio, url, AVIO_FLAG_READ, &cb, &d) < 0) {
                printf("cannot open %s\n", url);
                exit(2);
            }
            av_dict_free(&d);
            int64_t told = avio_size(avio);
            struct mp_http_parallel_params params = {
                .url = url, .options = copy, .size = told, .connections = 4,
                .chunk_size = 2 * MiB, .sequential_threshold = 512 * 1024, .adopt = avio,
                .adopt_abort = &adopt_abort, .thread_start = thread_start,
            };
            struct mp_http_parallel *p = mp_http_parallel_create(&params);
            av_dict_free(&copy);
            if (k < 3) {
                CHECK(told == sizes[k] && !p, "a server's size of INT64_MAX - %" PRId64 " is read through "
                      "the one connection", INT64_MAX - sizes[k]);
                if (p)
                    mp_http_parallel_destroy(p);
                else
                    avio_closep(&avio);
            } else {
                bool ok = p && read_check(p, 0, 3 * MiB) && read_check(p, sizes[k] - 3 * MiB, 3 * MiB);
                CHECK(ok, "a 1 TiB file is read through several connections, its start and its end");
                if (p)
                    mp_http_parallel_destroy(p);
            }
        }
    }

    printf(failures ? "%d FAILED\n" : "http parallel: all passed\n", failures);
    return failures ? 1 : 0;
}
