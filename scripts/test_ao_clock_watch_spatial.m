// The spatial output with its clock stopped from outside, as the system does
// it: it goes on by itself from the same place, not while paused, and never in
// a loop. The harness is test_ao_spatial.m's: a real synchronizer and a fake
// sink. Run scripts/test_ao_clock_watch.sh.
#define main spatial_main
#include "test_ao_spatial.m"
#undef main

static struct fake_sink *sink;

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
// takes many times the sleeps' length.
static void play_stopped(struct ao *ao, int ms)
{
    int before = reloads;
    int64_t end = ns_from_time(CMClockGetTime(CMClockGetHostTimeClock())) + ms * MS;
    while (reloads == before && ns_from_time(CMClockGetTime(CMClockGetHostTimeClock())) < end)
        play(ao, 125, true);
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

int main(void)
{
    @autoreleasepool {
        struct ao *ao = open_playing();
        struct priv *p = ao->priv;
        int64_t t0 = now_of(ao);
        CHECK(p->synchronizer.rate == 1 && t0 > 0, "it plays");
        play(ao, 2000, false);
        CHECK(!reloads, "undisturbed");

        [p->synchronizer setRate:0];
        int64_t at = now_of(ao);
        int64_t host = ns_from_time(CMClockGetTime(CMClockGetHostTimeClock()));
        play(ao, 700, false);
        int64_t on = now_of(ao) - at;
        int64_t stood = ns_from_time(CMClockGetTime(CMClockGetHostTimeClock())) - host - on;
        printf("stopped from outside: stood %.0f ms\n", stood / 1e6);
        CHECK(p->synchronizer.rate == 1 && on > 0 && stood > 50 * MS && stood < 600 * MS,
              "it goes on from the same place");
        CHECK(!reloads && sink->begins == 1, "on the same timeline, without opening the output again");

        set_pause(ao, true);
        at = now_of(ao);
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

        play_stopped(ao, 8000);
        play(ao, 500, true);
        CHECK(reloads == 1 && !fallbacks, "stopped each time: opened again, once (%d)", reloads);
        uninit(ao);
        for (int n = 0; n < 3; n++) {
            int before = reloads;
            ao = open_playing();
            play_stopped(ao, n < 2 ? 8000 : 3500);
            CHECK(reloads == before + (n < 2), "output %d: %d", n + 2, reloads - before);
            uninit(ao);
        }
    }
    printf(failures ? "spatial output: %d FAILED\n" : "spatial output: all passed\n", failures);
    return failures != 0;
}
