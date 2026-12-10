// See test_ao_end_when_heard.sh.
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define mp_assert assert

typedef pthread_mutex_t mp_mutex;
typedef pthread_cond_t mp_cond;
static void mp_mutex_lock(mp_mutex *m) { assert(!pthread_mutex_lock(m)); }
static void mp_mutex_unlock(mp_mutex *m) { assert(!pthread_mutex_unlock(m)); }
static int broadcasts;
static void mp_cond_broadcast(mp_cond *c) { (void)c; broadcasts++; }
static int64_t now_ns = 1000000000LL;
static int64_t mp_time_ns(void) { return now_ns; }

// The members the functions touch, with buffer.c's names.
struct mp_pcm_state { int unused; };
struct mp_aframe;
struct mp_async_queue;
struct buffer_state {
    mp_mutex lock;
    mp_cond wakeup;
    bool playing, paused, streaming, hw_paused, recover_pause;
    bool tail, tail_paused, refilling;
    int64_t end_time_ns, queued_time_ns;
    struct mp_pcm_state prepause_state;
    struct mp_aframe *pending;
    struct mp_async_queue *queue;
};
struct ao;
struct ao_driver {
    bool (*write)(struct ao *ao, void **data, int samples); // NULL: a pull AO
    bool (*set_pause)(struct ao *ao, bool paused);
    void (*reset)(struct ao *ao);
    void (*start)(struct ao *ao);
};
struct ao {
    const struct ao_driver *driver;
    struct buffer_state *buffer_state;
    bool stream_silence, untimed, drains_itself, ends_when_heard;
    void (*wakeup_cb)(void *ctx);
    void *wakeup_ctx;
};

// What the core's queue holds, and what one read gets of it.
static int queued, give;
static bool give_eof;
static int mp_async_queue_get_samples(struct mp_async_queue *q) { (void)q; return queued; }
static int read_buffer(struct ao *ao, void **data, int samples, bool *eof, bool pad_silence)
{
    struct buffer_state *p = ao->buffer_state;
    *eof = false;
    if (!p->playing || p->paused)
        return 0;
    int n = give < samples ? give : samples;
    give -= n;
    queued -= n;
    if (n < samples && give_eof) {
        *eof = true;
        give_eof = false;
    }
    return n;
}
static bool ao_is_playing(struct ao *ao) { return ao->buffer_state->playing; }
static int drains, wakeups;
static void ao_drain(struct ao *ao) { (void)ao; drains++; }
static void get_dev_state(struct ao *ao, struct mp_pcm_state *state)
{
    (void)ao; (void)state;
    assert(!"a pull AO has no device state to save");
}
static void ao_wakeup(struct ao *ao) { (void)ao; }
static void wakeup(void *ctx) { (void)ctx; wakeups++; }

#include "end_when_heard.inc"

static int pauses, resumes, starts, resets;
static bool set_pause(struct ao *ao, bool paused)
{
    (void)ao;
    if (paused)
        pauses++;
    else
        resumes++;
    return true;
}
static void reset(struct ao *ao) { (void)ao; resets++; }
static void start(struct ao *ao) { (void)ao; starts++; }
static const struct ao_driver driver = { .set_pause = set_pause, .reset = reset, .start = start };

static struct buffer_state state;
static struct ao ao;

static void open_(bool ends_when_heard)
{
    state = (struct buffer_state){0};
    pthread_mutex_init(&state.lock, NULL);
    ao = (struct ao){ .driver = &driver, .buffer_state = &state, .wakeup_cb = wakeup,
                      .ends_when_heard = ends_when_heard };
    pauses = resumes = starts = resets = wakeups = broadcasts = drains = 0;
    queued = give = 0;
    give_eof = false;
}

// The driver reads `samples`, with `have` of them there, and the end after
// them if `eof`; then does what a driver does at EOF.
static int driver_read(int samples, int have, bool eof_after)
{
    bool eof;
    queued = give = have;
    give_eof = eof_after;
    mp_mutex_lock(&state.lock);
    int got = ao_read_data_locked(&ao, NULL, samples, now_ns + 2000000000LL, &eof, false);
    mp_mutex_unlock(&state.lock);
    if (eof)
        ao_stop_streaming_tail(&ao);
    return got;
}

int main(void)
{
    // An output as it was: the read of EOF is the end of playback.
    open_(false);
    ao_start(&ao);
    CHECK(starts == 1 && state.playing && state.streaming);
    CHECK(driver_read(4800, 4800, false) == 4800 && state.playing);
    CHECK(driver_read(4800, 1000, true) == 1000);
    CHECK(!state.playing && wakeups == 1 && state.tail && !state.streaming);

    // One that says when the end was heard: still playing after the read.
    open_(true);
    ao_start(&ao);
    CHECK(driver_read(4800, 4800, false) == 4800);
    CHECK(driver_read(4800, 1000, true) == 1000);
    CHECK(state.playing && wakeups == 0 && state.tail && !state.streaming);
    CHECK(state.end_time_ns == now_ns + 2000000000LL);
    // The driver says so: the core is woken, and whoever drains.
    now_ns += 2000000000LL;
    ao_finish_streaming(&ao);
    CHECK(!state.playing && !state.streaming && wakeups == 1 && broadcasts == 1);

    // A read that comes up short without the end is an underrun, as ever.
    open_(true);
    ao_start(&ao);
    CHECK(driver_read(4800, 1000, false) == 1000 && !state.playing && wakeups == 1);

    // A pause while the rest plays stops it through the driver, and the
    // resume goes on with it: no start, which would have the driver read
    // from a queue with nothing in it and take that for the end.
    open_(true);
    ao_start(&ao);
    driver_read(4800, 1000, true);
    now_ns += 500000000LL;
    ao_set_paused(&ao, true, false);
    CHECK(pauses == 1 && state.tail_paused && state.paused && state.playing && drains == 0);
    CHECK(state.queued_time_ns == 1500000000LL);
    now_ns += 10000000000LL;
    ao_set_paused(&ao, false, false);
    CHECK(resumes == 1 && starts == 1 && !state.tail_paused && !state.paused && state.playing);
    CHECK(state.end_time_ns == now_ns + 1500000000LL && !state.streaming && state.tail);
    now_ns += 1500000000LL;
    ao_finish_streaming(&ao);
    CHECK(!state.playing && wakeups == 1);

    // With new sound in the queue by the resume (the next song), the driver
    // is started instead, and goes on after what it holds.
    open_(true);
    ao_start(&ao);
    driver_read(4800, 1000, true);
    ao_set_paused(&ao, true, false);
    queued = 48000;
    ao_set_paused(&ao, false, false);
    CHECK(resumes == 0 && starts == 2 && state.streaming && !state.tail && !state.tail_paused);

    // New sound while the rest plays, not paused: the same start.
    open_(true);
    ao_start(&ao);
    driver_read(4800, 1000, true);
    queued = 48000;
    ao_start(&ao);
    CHECK(starts == 2 && state.streaming && !state.tail && state.playing);

    // A pause at the end of the file plays the rest out first (ao_drain()),
    // which waits for the driver's word.
    open_(true);
    ao_start(&ao);
    driver_read(4800, 1000, true);
    ao_set_paused(&ao, true, true);
    CHECK(drains == 1 && pauses == 0);

    // An output without the flag, paused and resumed in its rest after EOF
    // (0334): the driver's set_pause() both ways, as before.
    open_(false);
    ao_start(&ao);
    driver_read(4800, 1000, true);
    ao_set_paused(&ao, true, false);
    CHECK(pauses == 1 && state.tail_paused);
    ao_set_paused(&ao, false, false);
    CHECK(resumes == 1 && starts == 1);

    printf("ao: the end of a stream when it was heard: ok\n");
    return 0;
}
