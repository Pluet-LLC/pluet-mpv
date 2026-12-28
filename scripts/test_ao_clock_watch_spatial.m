// The spatial output with its clock stopped from outside, as the system does
// it: it goes on by itself from the same place, not while paused, and never in
// a loop. The harness is test_ao_spatial.m's: a real synchronizer and a fake
// sink. Run scripts/test_ao_clock_watch.sh.
//
// On a busy machine the 125 ms from one look to the next can be a second. So
// what the output does is held against the looks it was given.
#define main spatial_main
#include "test_ao_spatial.m"
#undef main

static struct fake_sink *sink;

static int64_t host_ns(void)
{
    return ns_from_time(CMClockGetTime(CMClockGetHostTimeClock()));
}

// Steps taken since the clock ran well, and outputs opened in a row for it.
struct count { int steps, reopens; };

static struct count count_of(struct ao *ao)
{
#ifdef AVF_CLOCK_SETTLE_NS
    struct priv *p = ao->priv;
    return (struct count){p->watch.steps, p->watch.reopens};
#else
    return (struct count){0};
#endif
}

// What mpv's ao thread does while it plays: looks at the output every 125 ms.
static void play(struct ao *ao, int ms, bool stop_it)
{
    for (int n = 0; n < ms / 25; n++) {
        if (stop_it)
            [((struct priv *)ao->priv)->synchronizer setRate:0];
        if (!(n % 5)) {
            sink->covered = now_of(ao) + 900 * MS;
            state_of(ao);
        }
        usleep(25 * 1000);
    }
}

// The clock stopped each time it runs, for `ms` or until the output asks to be
// opened again, which the player does at once. By the clock: a slow machine
// takes many times the sleeps' length. The time before it asked, or 0.
static int64_t play_stopped(struct ao *ao, int ms)
{
    int before = reloads;
    int64_t begun = host_ns();
    for (int64_t t = begun; t - begun < ms * MS; t = host_ns()) {
        play(ao, 125, true);
        if (reloads != before)
            return t;
    }
    return 0;
}

// The clock stopped once, from outside: a look 0.1 s or more after the first
// that saw it starts it again, none that comes sooner does.
static void stopped_once(struct ao *ao)
{
    struct priv *p = ao->priv;
    [p->synchronizer setRate:0];
    // (It is applied asynchronously.)
    for (int n = 0; n < 1000 && CMTimebaseGetRate(p->synchronizer.timebase) != 0; n++)
        usleep(1000);
    int64_t at = now_of(ao), first[2] = {0}, look[2] = {0};
    bool acted = false;
    for (int n = 0; n < 5 && !acted; n++) {
        if (n)
            usleep(125 * 1000);
        CHECK(now_of(ao) == at, "it stands until it is started again");
        sink->covered = at + 900 * MS;
        look[0] = host_ns();
        state_of(ao);
        look[1] = host_ns();
        acted = count_of(ao).steps == 1;
        if (!n) {
            CHECK(!acted, "started again at the first look");
            memcpy(first, look, sizeof(first));
        } else if (look[0] - first[1] >= 100 * MS) {
            CHECK(acted, "seen stopped for %.0f ms, and not started again", (look[0] - first[1]) / 1e6);
        } else if (look[1] - first[0] < 100 * MS) {
            CHECK(!acted, "seen stopped for %.0f ms only, and started again", (look[1] - first[0]) / 1e6);
        }
    }
    play(ao, 500, false);
    int64_t before = host_ns(), on = now_of(ao) - at, after = host_ns();
    printf("stopped from outside: started again after %.0f ms, begins within %.0f ms\n",
           (look[1] - first[0]) / 1e6, (after - look[0] - on) / 1e6);
    CHECK(acted && p->synchronizer.rate == 1 && on > 0, "it goes on");
    // It has run since that look at the most, less what the system takes to
    // begin (which is not the driver's).
    CHECK(on <= after - look[0] + 5 * MS, "from the same place: %.0f ms on in %.0f", on / 1e6,
          (after - look[0]) / 1e6);
    CHECK(before - look[1] - on < 475 * MS, "soon: %.0f ms on in %.0f", on / 1e6, (before - look[1]) / 1e6);
}

static struct ao *open_playing(void)
{
    sink = new_sink();
    struct ao *ao = new_ao(sink, AF_FORMAT_S_TRUEHD);
    CHECK(init(ao) == 0, "opens");
    ao->sstride = SSTRIDE;
    start(ao);
    for (int n = 0; n < 10; n++)
        write_burst(ao, 1);
    sink->ready = true;
    play(ao, 500, false);
    return ao;
}

// Three outputs are opened in a row for a clock that is stopped each time, and
// the one after them doesn't ask again. asked: before the first one (closed by
// now) asked. False: this machine took so long from one to the next, or let one
// play so long, that the count was rightly forgotten (after 10 s, or 5 s of a
// clock that runs), which says nothing about the driver.
static bool outputs_in_a_row(int64_t asked)
{
    for (int n = 0; n < 3; n++) {
        int before = reloads;
        int64_t begun = host_ns();
        struct ao *ao = open_playing();
        int64_t playing = host_ns();
        printf("output %d: plays %.1f s after the one before it asked, %d counted\n", n + 2,
               (playing - asked) / 1e9, count_of(ao).reopens);
        if (playing - asked > 9900 * MS || playing - begun > 4900 * MS) {
            uninit(ao);
            return false;
        }
        CHECK(count_of(ao).reopens == n + 1, "output %d goes on from the count of the one before it (%d)",
              n + 2, count_of(ao).reopens);
        if (n < 2) {
            asked = play_stopped(ao, 8000);
            CHECK(asked && reloads == before + 1, "output %d: %d", n + 2, reloads - before);
        } else {
            // It has gone past the step at which the others asked.
            for (int turn = 0; turn < 28 || (count_of(ao).steps < 4 && turn < 56); turn++)
                play(ao, 125, true);
            CHECK(count_of(ao).steps >= 3, "output %d has tried as often as the others (%d)", n + 2,
                  count_of(ao).steps);
            CHECK(reloads == before, "output %d: %d", n + 2, reloads - before);
        }
        uninit(ao);
        if (!asked)
            break;
    }
    return true;
}

int main(void)
{
    @autoreleasepool {
        struct ao *ao = open_playing();
        struct priv *p = ao->priv;
        int64_t t0 = now_of(ao);
        CHECK(p->synchronizer.rate == 1 && t0 > 0, "it plays");
        play(ao, 2000, false);
        CHECK(!reloads, "undisturbed");

        stopped_once(ao);
        CHECK(!reloads && sink->begins == 1, "on the same timeline, without opening the output again");

        set_pause(ao, true);
        int64_t at = now_of(ao);
        play(ao, 1500, false);
        CHECK(p->synchronizer.rate == 0 && now_of(ao) == at, "a pause is left alone");
        set_pause(ao, false);
        play(ao, 500, false);
        CHECK(now_of(ao) > at, "and the resume plays on");

        // A server that sends nothing for longer than a clock may stand: the
        // output holds the clock itself, and goes on when there is sound.
        for (int n = 0; n < 44; n++) {
            state_of(ao);
            usleep(125 * 1000);
        }
        CHECK(!reloads && p->synchronizer.rate == 0, "a slow server is left alone");
        at = now_of(ao);
        play(ao, 1000, false);
        CHECK(!reloads && now_of(ao) > at, "and it plays on after it");

        int64_t asked = play_stopped(ao, 8000);
        play(ao, 500, true);
        CHECK(reloads == 1 && !fallbacks, "stopped each time: opened again, once (%d)", reloads);
        uninit(ao);
        bool told = !asked || outputs_in_a_row(asked);
        for (int n = 1; n < 3 && !told; n++) {
            printf("this machine was too slow to tell: once more, with a new count\n");
            usleep(10 * 1000 * 1000);
            ao = open_playing();
            CHECK(!count_of(ao).reopens, "a count is forgotten after 10 s");
            asked = play_stopped(ao, 8000);
            CHECK(asked, "asked for again");
            uninit(ao);
            told = !asked || outputs_in_a_row(asked);
        }
        CHECK(told, "the outputs in a row were followed to their end");
    }
    printf(failures ? "spatial output: %d FAILED\n" : "spatial output: all passed\n", failures);
    return failures != 0;
}
