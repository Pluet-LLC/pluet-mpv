// When an output's clock is set going again (audio/out/ao_avf_watch.h, "avf
// clock watch" and "avf interruption"), on a clock of its own: a system that
// stops it once, for a while, for good; an output that is slow; interruptions
// with and without an end. Run scripts/test_ao_clock_watch.sh.
#include <stdio.h>
#include <string.h>

#include "watch.inc"

#define MS(n) ((n) * INT64_C(1000000))
#define S(n) ((n) * INT64_C(1000000000))

static int failures;
#define CHECK(cond, ...) do { \
    if (!(cond)) { failures++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

// An output played by a system: what its steps do, and when they came.
struct sim {
    struct avf_clock_watch w;
    int64_t now, pos;
    bool stopped, stands, failed, held;
    int starts, hand_overs, reopens;
    int64_t last_step, shortest;        // between two steps
    int64_t first_step;
    // The step that sets the clock going (AVF_CLOCK_NONE: none does).
    enum avf_clock_step cure;
};

static void run(struct sim *s, int64_t length)
{
    int64_t end = s->now + length, look_at = s->now;
    for (; s->now < end; s->now += MS(5)) {
        if (!s->stopped && !s->stands)
            s->pos += MS(5);
        if (s->now < look_at)
            continue;
        int64_t again;
        enum avf_clock_step step = avf_clock_watch_look(&s->w, s->now, s->pos, s->stopped,
                                                        s->failed, s->held, &again);
        CHECK(again > 0 && again <= AVF_CLOCK_LOOK_NS, "the next look is in (0, 1 s]: %lld", (long long)again);
        look_at = s->now + again;
        if (step == AVF_CLOCK_NONE)
            continue;
        s->starts += step == AVF_CLOCK_START;
        s->hand_overs += step == AVF_CLOCK_HAND_OVER;
        s->reopens += step == AVF_CLOCK_REOPEN;
        if (!s->first_step)
            s->first_step = s->now;
        if (s->last_step && (!s->shortest || s->now - s->last_step < s->shortest))
            s->shortest = s->now - s->last_step;
        s->last_step = s->now;
        if (step == s->cure)
            s->stopped = s->stands = s->failed = false;
    }
}

static int steps(const struct sim *s) { return s->starts + s->hand_overs + s->reopens; }

int main(void)
{
    // Nothing wrong: nothing done, for an hour.
    struct sim s = {.now = S(1000), .cure = AVF_CLOCK_START};
    run(&s, S(3600));
    CHECK(!steps(&s), "a clock that runs is left alone");

    // Stopped by the system: started again a tenth of a second later.
    int64_t at = s.now;
    s.stopped = true;
    avf_clock_watch_changed(&s.w);
    run(&s, S(10));
    CHECK(s.starts == 1 && steps(&s) == 1, "started again, once (%d)", steps(&s));
    CHECK(s.first_step - at <= AVF_CLOCK_LOOK_NS + AVF_CLOCK_SETTLE_NS, "soon (%lld ms)",
          (long long)(s.first_step - at) / 1000000);

    // Stopped for less than that by itself.
    s = (struct sim){.now = S(1000)};
    run(&s, S(10));
    s.stopped = true;
    run(&s, MS(90));
    s.stopped = false;
    run(&s, S(10));
    CHECK(!steps(&s), "a clock that goes on by itself is left alone");

    // An output that takes its time to begin (its rate is 1, it stands).
    s = (struct sim){.now = S(1000), .stands = true};
    run(&s, MS(3900));
    s.stands = false;
    run(&s, S(10));
    CHECK(!steps(&s), "a slow start is waited for");
    s = (struct sim){.now = S(1000), .stands = true, .cure = AVF_CLOCK_HAND_OVER};
    run(&s, S(20));
    CHECK(s.starts == 1 && s.hand_overs == 1 && !s.reopens, "one that never begins is not");

    // Each step only after the one before it did nothing.
    s = (struct sim){.now = S(1000), .stopped = true, .cure = AVF_CLOCK_REOPEN};
    run(&s, S(4));
    CHECK(s.starts == 1 && s.hand_overs == 1 && s.reopens == 1, "start, hand over, open again");
    s = (struct sim){.now = S(1000), .failed = true, .cure = AVF_CLOCK_REOPEN};
    run(&s, S(4));
    CHECK(steps(&s) == 1 && s.reopens == 1, "a renderer that failed is opened again at once");

    // A system that keeps it stopped is not fought over: for an hour, over
    // the outputs opened for it.
    s = (struct sim){.now = S(1000), .stopped = true};
    static struct avf_clock_carry carry;
    int owner = 0, other = 0, opened = 0;
    int64_t end = s.now + S(3600);
    while (s.now < end) {
        int before = s.reopens;
        run(&s, MS(5));
        if (s.reopens != before) {
            opened++;
            avf_clock_carry_put(&carry, &owner, &s.w, s.now);
            s.w = (struct avf_clock_watch){0};
            s.now += S(1);
            avf_clock_carry_take(&carry, &owner, &s.w, s.now);
        }
    }
    CHECK(opened == AVF_CLOCK_REOPENS, "opened %d times", opened);
    CHECK(steps(&s) < 150 && s.shortest >= AVF_CLOCK_STEP_NS, "%d steps, the shortest wait %lld ms",
          steps(&s), (long long)s.shortest / 1000000);
    // The system gives it back at last: at the next step, or at its notice.
    s.cure = AVF_CLOCK_START;
    avf_clock_watch_changed(&s.w);
    int64_t given = s.now;
    s.first_step = 0;
    run(&s, S(20));
    CHECK(!s.stopped && s.first_step - given <= MS(200), "its notice is acted on at once");
    CHECK(!s.w.reopens && !s.w.steps, "and a clock that ran well starts the count again");

    // The count is one player's, and is forgotten.
    struct avf_clock_watch w = {.reopens = 2}, n = {0};
    avf_clock_carry_put(&carry, &owner, &w, S(1));
    avf_clock_carry_take(&carry, &other, &n, S(2));
    CHECK(!n.reopens, "another player's output does not take it");
    avf_clock_carry_take(&carry, &owner, &n, S(2));
    CHECK(n.reopens == 2, "this one's does");
    n.reopens = 0;
    avf_clock_carry_take(&carry, &owner, &n, S(2));
    CHECK(!n.reopens, "once");
    avf_clock_carry_put(&carry, &owner, &w, S(1));
    avf_clock_carry_take(&carry, &owner, &n, S(12));
    CHECK(!n.reopens, "and not long after");

    // An interruption: nothing tried until it is over, then at once.
    s = (struct sim){.now = S(1000), .stopped = true, .held = true, .cure = AVF_CLOCK_START};
    run(&s, S(300));
    CHECK(!steps(&s), "nothing is tried against an interruption");
    s.held = false;
    at = s.now;
    avf_clock_watch_changed(&s.w);
    run(&s, S(2));
    CHECK(s.starts == 1 && s.first_step - at <= MS(200), "its end starts the clock (%lld ms)",
          (long long)(s.first_step - at) / 1000000);

    // One whose end nobody tells: the session is asked for, not too often.
    struct avf_interruption i = {0};
    CHECK(!avf_interruption_ask(&i, S(1)), "no interruption, nothing asked");
    avf_interruption_begin(&i, S(100));
    CHECK(!avf_interruption_ask(&i, S(101)), "not at its beginning");
    int asked = 0;
    for (int64_t t = S(100); t < S(160); t += MS(100))
        asked += avf_interruption_ask(&i, t);
    CHECK(asked >= 11 && asked <= 12, "every 5 s while it is refused (%d in a minute)", asked);
    avf_interruption_route_changed(&i, S(161));
    CHECK(avf_interruption_ask(&i, S(161)), "at once when the route changed");
    avf_interruption_end(&i);
    CHECK(!avf_interruption_ask(&i, S(500)), "no more after its end");

    puts(failures ? "FAILED" : "all passed");
    return failures != 0;
}
