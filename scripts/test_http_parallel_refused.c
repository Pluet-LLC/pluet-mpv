// mpv patch 0333 (stream/http_parallel.c), fetch(): a connection the server
// turns down counts as the server's connection limit only when another
// connection was sent bytes meanwhile, after the request was made. Without
// that the server is away (restarting, or a proxy in front of it is), and the
// connections it allowed are kept for when it is back.
//
// Both were in ms (received >= asked), and a refusal often comes within the
// ms it was asked in: bytes another connection got just before the request
// counted as sent meanwhile, and a server that was away lowered the number of
// connections for half a minute and more. Before and after are now the order
// of the two under the lock.
//
// Built by test_http_parallel.sh with the patched source compiled in, and the
// monotonic clock (now_ms()) held still, so that the request, its refusal and
// the other connection's bytes all fall in the same ms, every run. A loopback
// server answers the request with 503; the other connection is a stand-in
// that is open, and whose bytes are set as fetch() sets them on a read.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static volatile int frozen;
static struct timespec frozen_at;

static int test_clock_gettime(clockid_t id, struct timespec *ts)
{
    if (frozen && id == CLOCK_MONOTONIC) {
        *ts = frozen_at;
        return 0;
    }
    return clock_gettime(id, ts);
}

#define clock_gettime test_clock_gettime
#include "stream/http_parallel.c"
#undef clock_gettime

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: "); printf(__VA_ARGS__); \
    printf("\n"); } else { printf("ok: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

struct server {
    int fd;
    int port;
    struct mp_http_parallel *p;
    // Before it answers: the other connection is sent bytes (after the
    // request was made, in its ms).
    bool sent_meanwhile;
};

static void *serve(void *arg)
{
    struct server *s = arg;
    int c = accept(s->fd, NULL, NULL);
    if (c < 0)
        return NULL;
    char buf[4096];
    size_t have = 0;
    while (have < sizeof(buf) - 1) {
        ssize_t r = read(c, buf + have, sizeof(buf) - 1 - have);
        if (r <= 0)
            break;
        have += r;
        buf[have] = 0;
        if (strstr(buf, "\r\n\r\n"))
            break;
    }
    if (s->sent_meanwhile) {
        struct mp_http_parallel *p = s->p;
        struct worker *o = &p->workers[1];
        // As fetch() does on a read that brought bytes.
        pthread_mutex_lock(&p->lock);
        o->received = now_ms();
        o->received_event = ++p->events;
        pthread_mutex_unlock(&p->lock);
    }
    const char *reply = "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    ssize_t w = write(c, reply, strlen(reply));
    (void)w;
    close(c);
    return NULL;
}

static void start_server(struct server *s)
{
    s->fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof(a);
    if (s->fd < 0 || bind(s->fd, (struct sockaddr *)&a, sizeof(a)) || listen(s->fd, 4) ||
        getsockname(s->fd, (struct sockaddr *)&a, &len)) {
        perror("server");
        exit(1);
    }
    s->port = ntohs(a.sin_port);
}

// Two connections; the reader at chunk 20 (1 MiB chunks). Connection 2 is
// open and last got bytes before connection 1 asks for chunk 20, in the
// same ms. Connection 1's request is answered with 503. Returns the number
// of connections the reader uses after it.
static int refused(bool sent_meanwhile)
{
    struct mp_http_parallel *p = calloc(1, sizeof(*p));
    struct chunk c = {0};
    struct server s = {.p = p, .sent_meanwhile = sent_meanwhile};
    start_server(&s);
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/file", s.port);

    pthread_mutex_init(&p->lock, NULL);
    pthread_cond_init(&p->wakeup, NULL);
    p->url = url;
    p->params.url = url;
    p->params.size = 100LL << 20;
    p->chunk_size = 1 << 20;
    p->num_workers = p->active_limit = p->wanted = 2;
    p->chunks = &c;
    p->num_chunks = 1;
    p->pos = p->run_start = 20LL << 20;
    c.index = 20;
    c.length = p->chunk_size;
    c.data = malloc(p->chunk_size);
    c.fetcher = 0;
    c.hedger = -1;
    for (int n = 0; n < p->num_workers; n++) {
        struct worker *w = &p->workers[n];
        w->p = p;
        w->id = n;
        w->pos = -1;
        w->chunk = -1;
    }
    // Connection 2: open (never read here), reading on at chunk 30.
    static uint8_t stand_in;
    struct worker *o = &p->workers[1];
    o->avio = (AVIOContext *)&stand_in;
    o->pos = 30LL << 20;
    o->reply_end = p->params.size;
    o->open_ended = true;
    o->chunk = 30;

    clock_gettime(CLOCK_MONOTONIC, &frozen_at);
    frozen = 1;
    pthread_mutex_lock(&p->lock);
    // Its last bytes: before the request below, in its ms.
    o->received = now_ms();
    o->received_event = ++p->events;
    pthread_t t;
    pthread_create(&t, NULL, serve, &s);
    fetch(&p->workers[0], &c);
    int limit = p->active_limit;
    pthread_mutex_unlock(&p->lock);
    frozen = 0;
    pthread_join(t, NULL);
    close(s.fd);

    o->avio = NULL;
    free(c.data);
    pthread_cond_destroy(&p->wakeup);
    pthread_mutex_destroy(&p->lock);
    free(p);
    return limit;
}

int main(void)
{
    // The server is away: what the other connection got came before the
    // request. Both connections are kept.
    int limit = refused(false);
    CHECK(limit == 2, "a refusal with no bytes on another connection after the request, all in one ms, "
          "is no limit: %d connections (want 2)", limit);

    // The server sends on the other connection while it turns this one
    // down: it has a limit, also when that all comes in the ms of the
    // request.
    limit = refused(true);
    CHECK(limit == 1, "a refusal while another connection is sent bytes after the request, in its ms, "
          "is the server's limit: %d connections (want 1)", limit);

    if (failures)
        return 1;
    printf("http parallel refused: ok\n");
    return 0;
}
