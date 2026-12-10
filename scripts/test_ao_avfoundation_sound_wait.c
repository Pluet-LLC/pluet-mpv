// See test_ao_avfoundation_sound_wait.sh.
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define MS INT64_C(1000000)
#define MP_TIME_MS_TO_NS(v) ((int64_t)((v) * MS))
#define MPMIN(a, b) ((a) < (b) ? (a) : (b))

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int64_t now_ns;
static int64_t mp_time_ns(void) { return now_ns; }

// --- The driver's wait.
#include "avp_sound_wait.inc"

// --- The audio output's flag, with buffer.c's names.
struct buffer_state { atomic_bool sound_waits; };
struct ao {
    struct buffer_state *buffer_state;
    void (*wakeup_cb)(void *ctx);
    void *wakeup_ctx;
};
static int core_wakeups;
static void wake_core(void *ctx) { (void)ctx; core_wakeups++; }

#include "ao_sound_waits.inc"

// --- The video output's plan, with vo.c's names.
typedef pthread_mutex_t mp_mutex;
static void mp_mutex_lock(mp_mutex *m) { assert(!pthread_mutex_lock(m)); }
static void mp_mutex_unlock(mp_mutex *m) { assert(!pthread_mutex_unlock(m)); }
struct vo_frame { int num_vsyncs; };
struct vo_internal {
    mp_mutex lock;
    struct vo_frame *current_frame, *frame_queued;
    int64_t wakeup_pts, plan_pts;
    bool plan_wanted, send_plan, plan_held, send_held;
    bool paused, dropped_frame, request_redraw;
    int64_t timing_offset, flip_queue_offset, queue_slack;
};
struct vo {
    struct vo_internal *in;
    bool config_ok, waits_for_sound;
};
static int vo_wakeups;
static void wakeup_locked(struct vo *vo) { (void)vo; vo_wakeups++; }
static void wakeup_core(struct vo *vo) { (void)vo; }
static void reset_vsync_timings(struct vo *vo) { (void)vo; }

#include "vo_plan_held.inc"

// --- The player's side, with player/core.h's names.
struct MPContext {
    struct ao *ao;
    struct vo *video_out;
    bool display_sync_active;
    int step_frames;
};

#include "update_vo_sound_wait.inc"

// The VO thread's turn (vo_thread()): what it tells the driver.
struct told { bool held_sent, held, plan_sent; int64_t plan; };
static struct told vo_thread_turn(struct vo *vo)
{
    struct vo_internal *in = vo->in;
    struct told t = {0};
    mp_mutex_lock(&in->lock);
    t.plan_sent = in->send_plan && in->plan_wanted;
    t.plan = in->plan_pts;
    in->send_plan = false;
    t.held_sent = in->send_held && vo->waits_for_sound;
    t.held = in->plan_held;
    in->send_held = false;
    mp_mutex_unlock(&in->lock);
    return t;
}

// A paused stream is resumed at t0, and its player goes on `latency` later
// (the television's and the receiver's time, not known ahead). The sound
// stopped at stream time 7 s; the frame after the ones the VO has is due
// `ahead` after that in the sound's time, and the VO takes a frame `lead`
// before it is due. The driver looks every 5 ms, the timebase says that it
// runs or does not say (running). Returns the plan the driver was told, and
// in *told_at when.
static int64_t resume_and_wait(int64_t latency, bool running, int64_t ahead, int64_t lead,
                               int64_t grace, bool waits_for_sound, int64_t *told_at,
                               bool *frame_before_sound)
{
    const int64_t t0 = now_ns, pos0 = 7000 * MS;
    struct buffer_state bs = {0};
    struct ao ao = {.buffer_state = &bs, .wakeup_cb = wake_core};
    struct vo_internal in = {.paused = true, .timing_offset = lead};
    pthread_mutex_init(&in.lock, NULL);
    struct vo vo = {.in = &in, .config_ok = true, .waits_for_sound = waits_for_sound};
    struct avp_sound_wait w = {0};
    int wakeups = core_wakeups;
    int64_t plan = 0;
    *told_at = 0;
    *frame_before_sound = false;

    // set_pause_state(): the output, then what it says, then the VO.
    avp_sound_wait_begin(&w, now_ns, pos0, grace);
    ao_set_sound_waits(&ao, true);
    vo_set_frame_plan_held(&vo, ao_sound_waits(&ao));
    vo_set_paused(&vo, false);
    // VOCTRL_RESUME: the driver asks for the plan.
    bool asked_held = vo_frame_plan_held(&vo);
    int64_t have = vo_ask_frame_plan(&vo, true);
    CHECK(have == 0, "no plan is there at the resume");
    CHECK(asked_held, "the driver finds the plan held at its resume");
    vo_thread_turn(&vo);

    bool core_awake = true;
    for (int64_t t = t0; t <= t0 + grace + 2000 * MS && !plan; t += MS) {
        now_ns = t;
        // The playhead, and mpv's clock anchored to it: the time left until
        // the sound reaches the frame, as the core works it out.
        int64_t pos = pos0 + (t - t0 > latency ? t - t0 - latency : 0);
        if ((t - t0) % (5 * MS) == 0) {
            switch (avp_sound_wait_check(&w, t, pos, running && t - t0 > latency)) {
            case AVP_SOUND_ON:
            case AVP_SOUND_LATE:
                ao_set_sound_waits(&ao, false);
                break;
            default:
                break;
            }
        }
        if (core_wakeups != wakeups) {
            wakeups = core_wakeups;
            core_awake = true;
        }
        // The player's turn (write_video()), whenever something woke it and
        // at least every 10 ms.
        if (core_awake || (t - t0) % (10 * MS) == 0) {
            core_awake = false;
            vo_set_frame_plan_held(&vo, ao_sound_waits(&ao));
            int64_t pts = t + (pos0 + ahead - pos);
            bool ready = vo_is_ready_for_frame(&vo, pts);
            if (ready && t - t0 <= latency)
                *frame_before_sound = true;
        }
        struct told told = vo_thread_turn(&vo);
        if (told.plan_sent) {
            plan = told.plan;
            *told_at = t;
        }
    }
    pthread_mutex_destroy(&in.lock);
    return plan;
}

int main(void)
{
    const int64_t t0 = 1000000 * MS;

    // --- The wait itself.
    struct avp_sound_wait w = {0};
    CHECK(avp_sound_wait_check(&w, t0, 0, true) == AVP_SOUND_IDLE, "nothing is waited for");
    // A playhead that stands: waited for until the limit, and not after.
    avp_sound_wait_begin(&w, t0, 7000 * MS, 4000 * MS);
    bool waits = w.waiting;
    for (int64_t t = t0; t < t0 + 4000 * MS; t += 5 * MS)
        waits &= avp_sound_wait_check(&w, t, 7000 * MS, false) == AVP_SOUND_WAITS;
    CHECK(waits, "a playhead that stands is waited for");
    CHECK(avp_sound_wait_check(&w, t0 + 4000 * MS, 7000 * MS, false) == AVP_SOUND_LATE &&
          !w.waiting, "until the limit");
    CHECK(avp_sound_wait_check(&w, t0 + 4005 * MS, 7100 * MS, true) == AVP_SOUND_IDLE,
          "and not after it");
    // With its timebase running, one look that finds it further on.
    avp_sound_wait_begin(&w, t0, 7000 * MS, 4000 * MS);
    CHECK(avp_sound_wait_check(&w, t0 + 5 * MS, 7000 * MS, true) == AVP_SOUND_WAITS,
          "a timebase that runs with the playhead where it was is not the sound");
    CHECK(avp_sound_wait_check(&w, t0 + 10 * MS, 7003 * MS, true) == AVP_SOUND_ON && !w.waiting,
          "the playhead further on with its timebase running ends the wait");
    // Without that, two looks in a row.
    avp_sound_wait_begin(&w, t0, 7000 * MS, 4000 * MS);
    CHECK(avp_sound_wait_check(&w, t0 + 5 * MS, 7002 * MS, false) == AVP_SOUND_WAITS,
          "one look further on is not yet a playhead that goes on");
    CHECK(avp_sound_wait_check(&w, t0 + 10 * MS, 7007 * MS, false) == AVP_SOUND_ON,
          "two in a row are");
    // A playhead the player only set somewhere (ahead, or back) and that
    // stands there.
    avp_sound_wait_begin(&w, t0, 7000 * MS, 4000 * MS);
    CHECK(avp_sound_wait_check(&w, t0 + 5 * MS, 7020 * MS, false) == AVP_SOUND_WAITS &&
          avp_sound_wait_check(&w, t0 + 10 * MS, 7020 * MS, false) == AVP_SOUND_WAITS &&
          avp_sound_wait_check(&w, t0 + 15 * MS, 7020 * MS, false) == AVP_SOUND_WAITS,
          "a playhead set ahead that stands there is waited for");
    CHECK(avp_sound_wait_check(&w, t0 + 20 * MS, 6990 * MS, false) == AVP_SOUND_WAITS &&
          avp_sound_wait_check(&w, t0 + 25 * MS, 6990 * MS, false) == AVP_SOUND_WAITS,
          "and one set back");
    CHECK(avp_sound_wait_check(&w, t0 + 30 * MS, 6995 * MS, false) == AVP_SOUND_WAITS &&
          avp_sound_wait_check(&w, t0 + 35 * MS, 7000 * MS, false) == AVP_SOUND_ON,
          "which goes on from there");
    // A pause (a stop, another item) ends it without a look.
    avp_sound_wait_begin(&w, t0, 7000 * MS, 4000 * MS);
    avp_sound_wait_end(&w);
    CHECK(avp_sound_wait_check(&w, t0 + 5 * MS, 7100 * MS, true) == AVP_SOUND_IDLE,
          "a pause ends the wait");
    // Going on at the very look of the limit is the sound, not the limit.
    avp_sound_wait_begin(&w, t0, 7000 * MS, 4000 * MS);
    CHECK(avp_sound_wait_check(&w, t0 + 4000 * MS, 7001 * MS, true) == AVP_SOUND_ON,
          "a playhead that goes on at the limit is taken for the sound");

    // --- The output's flag: the player is woken when the wait is over, once.
    {
        struct buffer_state bs = {0};
        struct ao ao = {.buffer_state = &bs, .wakeup_cb = wake_core};
        int before = core_wakeups;
        CHECK(!ao_sound_waits(&ao), "an output's sound does not wait until it says so");
        ao_set_sound_waits(&ao, false);
        ao_set_sound_waits(&ao, true);
        CHECK(ao_sound_waits(&ao) && core_wakeups == before, "the beginning wakes nobody");
        ao_set_sound_waits(&ao, false);
        ao_set_sound_waits(&ao, false);
        CHECK(!ao_sound_waits(&ao) && core_wakeups == before + 1,
              "the end wakes the player, once");
    }

    // --- All of it, for players that take 40 ms to 1.5 s to go on: no frame
    // is given before the sound goes on, no time worked out meanwhile is
    // told, and the plan told after it is the time the sound reaches that
    // frame, to the ns, whatever the player took; the driver hears of it
    // within 6 ms of the sound with a timebase that says it runs, 11 ms
    // without.
    static const int64_t latencies[] = {40, 97, 180, 283, 310, 450, 720, 1500};
    for (int running = 0; running < 2; running++) {
        for (unsigned i = 0; i < sizeof(latencies) / sizeof(latencies[0]); i++) {
            int64_t latency = latencies[i] * MS, told_at;
            bool early;
            // The next frame is due 233 ms on, or (nothing queued) 20 ms on:
            // the second would be taken at once but for the wait.
            for (int near = 0; near < 2; near++) {
                int64_t ahead = near ? 20 * MS : 233 * MS;
                now_ns = t0;
                int64_t plan = resume_and_wait(latency, running, ahead, 128 * MS, 4000 * MS,
                                               true, &told_at, &early);
                CHECK(plan == t0 + latency + ahead,
                      "%lld ms: the plan is where the sound is (%+lld ns)",
                      (long long)latencies[i], (long long)(plan - (t0 + latency + ahead)));
                CHECK(!early, "%lld ms: no frame is taken before the sound goes on",
                      (long long)latencies[i]);
                CHECK(told_at > t0 + latency &&
                      told_at - (t0 + latency) <= (running ? 6 : 11) * MS,
                      "%lld ms: the driver is told %lld ms after the sound went on",
                      (long long)latencies[i], (long long)((told_at - t0 - latency) / MS));
            }
        }
    }
    // A player that does not go on: the picture is given its plan at the
    // limit (the time worked out by a clock that stands, as it always was).
    {
        int64_t told_at;
        bool early;
        now_ns = t0;
        int64_t plan = resume_and_wait(INT64_C(1) << 50, false, 233 * MS, 128 * MS, 4000 * MS,
                                       true, &told_at, &early);
        CHECK(told_at == t0 + 4000 * MS && plan == told_at + 233 * MS,
              "a sound that does not go on is waited for until the limit, no longer (%lld ms)",
              (long long)((told_at - t0) / MS));
    }
    // A driver that does not wait for the sound: its frames and its plan as
    // ever, from the resume on.
    {
        int64_t told_at;
        bool early;
        now_ns = t0;
        int64_t plan = resume_and_wait(283 * MS, true, 20 * MS, 128 * MS, 4000 * MS,
                                       false, &told_at, &early);
        CHECK(told_at == t0 && plan == t0 + 20 * MS && early,
              "a driver that does not wait for the sound is given its frames as before");
    }

    // --- The VO's side on its own.
    {
        struct vo_internal in = {.timing_offset = 128 * MS};
        pthread_mutex_init(&in.lock, NULL);
        struct vo vo = {.in = &in, .config_ok = true, .waits_for_sound = true};
        now_ns = t0;
        vo_ask_frame_plan(&vo, true);
        CHECK(vo_is_ready_for_frame(&vo, t0 + 50 * MS) && in.plan_pts == t0 + 50 * MS &&
              in.send_plan, "a frame due is taken, and its time is the plan");
        vo_thread_turn(&vo);
        vo_set_frame_plan_held(&vo, true);
        struct told told = vo_thread_turn(&vo);
        CHECK(told.held_sent && told.held && !told.plan_sent && !in.plan_pts &&
              vo_frame_plan_held(&vo) && vo_ask_frame_plan(&vo, true) == 0,
              "held: the driver is told, and the plan there was is none");
        vo_set_frame_plan_held(&vo, true);
        CHECK(!vo_thread_turn(&vo).held_sent, "(told once)");
        int64_t timer = in.wakeup_pts;
        CHECK(!vo_is_ready_for_frame(&vo, t0 + 40 * MS) && !in.plan_pts && !in.send_plan &&
              in.wakeup_pts == timer, "held: no timed frame is taken, no plan made, no timer set");
        CHECK(vo_is_ready_for_frame(&vo, -1), "held: a frame without a time is taken");
        vo_set_frame_plan_held(&vo, false);
        told = vo_thread_turn(&vo);
        CHECK(told.held_sent && !told.held && !told.plan_sent, "the end is told");
        CHECK(vo_is_ready_for_frame(&vo, t0 + 60 * MS), "and frames are taken again");
        told = vo_thread_turn(&vo);
        CHECK(told.plan_sent && told.plan == t0 + 60 * MS, "with the first plan after it told");
        pthread_mutex_destroy(&in.lock);
    }

    // The driver says whether it waits for the sound under the lock.
    {
        struct vo_internal in = {.timing_offset = 128 * MS};
        pthread_mutex_init(&in.lock, NULL);
        struct vo vo = {.in = &in, .config_ok = true};
        now_ns = t0;
        vo_set_frame_plan_held(&vo, true);
        CHECK(vo_is_ready_for_frame(&vo, t0 + 50 * MS),
              "a driver that has not said it waits for the sound takes its frames");
        vo_set_waits_for_sound(&vo, true);
        CHECK(vo.waits_for_sound && !vo_is_ready_for_frame(&vo, t0 + 50 * MS),
              "once it says so it takes no timed frame while the plans are held");
        CHECK(!pthread_mutex_trylock(&in.lock), "(the lock is given back)");
        pthread_mutex_unlock(&in.lock);
        pthread_mutex_destroy(&in.lock);
    }

    // The player: the plans are held while the sound waits, not for frames
    // timed by the display, and not for a frame step.
    {
        struct buffer_state bs = {0};
        struct ao ao = {.buffer_state = &bs, .wakeup_cb = wake_core};
        struct vo_internal in = {.timing_offset = 128 * MS};
        pthread_mutex_init(&in.lock, NULL);
        struct vo vo = {.in = &in, .config_ok = true, .waits_for_sound = true};
        struct MPContext mpctx = {.ao = &ao, .video_out = &vo};
        ao_set_sound_waits(&ao, true);
        update_vo_sound_wait(&mpctx);
        CHECK(vo_frame_plan_held(&vo), "the sound waits: the plans are held");
        mpctx.step_frames = 1;
        update_vo_sound_wait(&mpctx);
        CHECK(!vo_frame_plan_held(&vo) && vo_is_ready_for_frame(&vo, t0 + 50 * MS),
              "a frame step does not wait for the sound: its frame is taken");
        mpctx.step_frames = 0;
        update_vo_sound_wait(&mpctx);
        CHECK(vo_frame_plan_held(&vo), "(after the step the wait holds again)");
        mpctx.display_sync_active = true;
        update_vo_sound_wait(&mpctx);
        CHECK(!vo_frame_plan_held(&vo), "frames timed by the display are not held");
        mpctx.display_sync_active = false;
        ao_set_sound_waits(&ao, false);
        update_vo_sound_wait(&mpctx);
        CHECK(!vo_frame_plan_held(&vo), "the end of the wait ends the hold");
        mpctx.video_out = NULL;
        update_vo_sound_wait(&mpctx);
        pthread_mutex_destroy(&in.lock);
    }

    // The picture's own limit is past the longest the output waits.
    CHECK(VO_SOUND_WAIT_MS > AO_LONGEST_WAIT_MS,
          "the picture waits %d ms at most, the output up to %d ms",
          VO_SOUND_WAIT_MS, AO_LONGEST_WAIT_MS);

    printf(failures ? "%d FAILED\n" : "avp sound wait: all checks passed\n", failures);
    return failures ? 1 : 0;
}
