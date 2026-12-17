// mpv patch 0416 (stream/http_parallel.c), check_stalls(): a request for the
// reader's chunk that is not answered, and the second request asked for it
// alongside, are given up as silent once both waited read_timeout_ms with
// nothing heard meanwhile. "Meanwhile" is after the first request was made.
// Times are in ms: a reply that ended in the same ms as the request was made,
// on this connection or another, was counted as heard, and the requests were
// then never given up while the server stayed silent: the reader waited for
// good (test_http_parallel.sh hung in its silent server's read). Built by
// test_http_parallel.sh with the patched source compiled in, so the static
// state can be set up as it stood in that hang.
#include "stream/http_parallel.c"

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: "); printf(__VA_ARGS__); \
    printf("\n"); } else { printf("ok: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

// Four connections; the reader at chunk 20 (1 MiB chunks). Connection 1 asked
// for it at `asked` and connection 4 again alongside it 400 ms later; both are
// unanswered. Every connection last received bytes at `last`.
static void setup(struct mp_http_parallel *p, struct chunk *c, int64_t asked, int64_t last)
{
    memset(p, 0, sizeof(*p));
    memset(c, 0, sizeof(*c));
    pthread_mutex_init(&p->lock, NULL);
    pthread_cond_init(&p->wakeup, NULL);
    p->params.read_timeout_ms = 400;
    p->params.size = 100LL << 20;
    p->chunk_size = 1 << 20;
    p->num_workers = p->active_limit = p->wanted = 4;
    p->chunks = c;
    p->num_chunks = 1;
    p->pos = 20LL << 20;
    c->index = 20;
    c->length = p->chunk_size;
    c->fetcher = 0;
    c->hedger = 3;
    c->hedge_wanted = true;
    for (int n = 0; n < p->num_workers; n++) {
        struct worker *w = &p->workers[n];
        w->p = p;
        w->id = n;
        w->pos = -1;
        w->chunk = -1;
        w->received = last;
    }
    p->workers[0].chunk = p->workers[3].chunk = 20;
    p->workers[0].asked = p->workers[0].waiting_since = asked;
    p->workers[3].asked = p->workers[3].waiting_since = asked + 400;
    p->workers[0].from = p->workers[3].from = p->pos;
}

int main(void)
{
    struct mp_http_parallel *p = malloc(sizeof(*p));
    struct chunk c;
    int64_t now = now_ms();

    // As in the hang: the last bytes on every connection came in the ms the
    // request was made. Both requests waited past the timeout.
    setup(p, &c, now - 1000, now - 1000);
    pthread_mutex_lock(&p->lock);
    check_stalls(p);
    pthread_mutex_unlock(&p->lock);
    CHECK(p->workers[0].stalled && p->workers[3].stalled,
          "bytes of the ms a request was made are not heard after it: both requests are given up "
          "(%d, %d)", p->workers[0].stalled, p->workers[3].stalled);

    // Bytes on another connection after the request: the server is there,
    // the request is late, not lost.
    setup(p, &c, now - 1000, now - 1000);
    p->workers[1].received = now - 999;
    pthread_mutex_lock(&p->lock);
    check_stalls(p);
    pthread_mutex_unlock(&p->lock);
    CHECK(!p->workers[0].stalled && !p->workers[3].stalled,
          "bytes a ms after the request are heard: neither request is given up (%d, %d)",
          p->workers[0].stalled, p->workers[3].stalled);

    // The second request has not waited long enough yet.
    setup(p, &c, now - 1000, now - 1000);
    p->workers[3].waiting_since = now - 100;
    pthread_mutex_lock(&p->lock);
    check_stalls(p);
    pthread_mutex_unlock(&p->lock);
    CHECK(!p->workers[0].stalled && !p->workers[3].stalled,
          "a second request not waited for long enough keeps both (%d, %d)",
          p->workers[0].stalled, p->workers[3].stalled);

    free(p);
    if (failures)
        return 1;
    printf("http parallel heard: ok\n");
    return 0;
}
