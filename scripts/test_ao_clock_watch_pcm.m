// ao_avfoundation's PCM sink with its clock stopped from outside, as the
// system does it (AVSampleBufferRenderSynchronizer's rate set to 0): the
// clock goes on by itself from the same place, not while paused, and never in
// a loop. The harness is test_ao_avfoundation_resume.m's: a real renderer and
// synchronizer, given silence. Run scripts/test_ao_clock_watch.sh.
//
// On a busy machine a sleep of a millisecond takes ten and a call to the
// synchronizer as long. So the test counts its turns, or reckons with how long
// it was away, where a time by the clock would judge the machine.
#define main resume_main
#include "test_ao_avfoundation_resume.m"
#undef main

static void stop_from_outside(struct ao *ao)
{
    [((struct priv *)ao->priv)->synchronizer setRate:0];
}

// Its queue has sound again: the renderer is asked, as it asks by itself.
static void pcm_ask(struct ao *ao)
{
    dispatch_sync(((struct priv *)ao->priv)->queue, ^{ pcm_request_data(ao); });
}

// What the driver has counted: steps taken since the clock ran well, outputs
// opened in a row for it, and how long it waits until the next step.
struct count {
    int steps, reopens;
    int64_t next_in, now;
};

static struct count count_of(struct ao *ao)
{
    __block struct count c = {0};
#ifdef AVF_CLOCK_SETTLE_NS
    struct priv *p = ao->priv;
    dispatch_sync(p->queue, ^{
        c.now = mp_time_ns();
        c.steps = p->pcm_clock_watch.steps;
        c.reopens = p->pcm_clock_watch.reopens;
        c.next_in = p->pcm_clock_watch.next_at - c.now;
    });
#endif
    return c;
}

// The time from each step to the next: half a second, then twice as long, up
// to 30 s.
// last: what was counted a turn before.
static void check_wait(struct ao *ao, struct count *last)
{
    struct count c = count_of(ao);
    if (c.steps > last->steps) {
        int64_t wait = c.steps < 7 ? MS(500) << (c.steps - 1) : MS(30000);
        CHECK(c.next_in <= wait && c.next_in >= wait - (c.now - last->now),
              "after step %d the next is %.0f ms off", c.steps, c.next_in / 1e6);
    }
    *last = c;
}

// The clock stopped each time it is started, until the output asks to be
// opened again: for so many turns of `ms`, however long a turn takes here.
// The time before it asked, or 0.
static int64_t stop_until_asked(struct ao *ao, int turns, int ms)
{
    int before = reloads;
    struct count last = count_of(ao);
    for (int n = 0; n < turns; n++) {
        int64_t t = mp_time_ns();
        stop_from_outside(ao);
        sleep_ms(ms);
        check_wait(ao, &last);
        if (reloads != before)
            return t;
    }
    return 0;
}

// As ao_init() does it: init() has the player's global.
static struct ao *open_for(void *player)
{
    struct ao *ao = calloc(1, sizeof(*ao));
    struct priv *p = calloc(1, sizeof(*p));
    *p = *(const struct priv *)audio_out_avfoundation.priv_defaults;
    *ao = (struct ao){.priv = p, .global = player, .format = AF_FORMAT_FLOAT, .samplerate = RATE};
    ao->channels.num = 2;
    atomic_store(&ao->gain, 1.0f);
    CHECK(audio_out_avfoundation.init(ao) >= 0, "opens again");
    ao->sstride = 8;
    float volume = 0;
    audio_out_avfoundation.control(ao, AOCONTROL_SET_VOLUME, &volume);
    return ao;
}

// Three outputs are opened in a row for a clock that is stopped each time, and
// the one after them doesn't ask again. asked: before the first one (closed by
// now) asked. False: this machine took so long from one to the next that the
// count was rightly forgotten (after 10 s, or 5 s of a clock that runs), which
// says nothing about the driver.
static bool outputs_in_a_row(void *player, int64_t asked)
{
    for (int n = 0; n < 3; n++) {
        struct ao *ao = open_for(player);
        int64_t opened = mp_time_ns();
        struct count last = count_of(ao);
        printf("output %d: open %.1f s after the one before it asked, %d counted\n", n + 2,
               (opened - asked) / 1e9, last.reopens);
        if (opened - asked > MS(9900)) {
            audio_out_avfoundation.uninit(ao);
            return false;
        }
        CHECK(last.reopens == n + 1, "output %d goes on from the count of the one before it (%d)",
              n + 2, last.reopens);
        audio_out_avfoundation.start(ao);
        stop_from_outside(ao);
        if (mp_time_ns() - opened > MS(4900)) {
            audio_out_avfoundation.uninit(ao);
            return false;
        }
        int before = reloads;
        if (n < 2) {
            asked = stop_until_asked(ao, 700, 5);
            CHECK(asked && reloads == before + 1, "output %d: asked for again", n + 2);
        } else {
            // It has gone past the step at which the others asked.
            for (int turn = 0; turn < 700 || (last.steps < 4 && turn < 1400); turn++) {
                stop_from_outside(ao);
                sleep_ms(5);
                check_wait(ao, &last);
            }
            CHECK(last.steps >= 3, "output %d has tried as often as the others (%d)", n + 2, last.steps);
            CHECK(reloads == before, "output %d: not asked for again", n + 2);
        }
        audio_out_avfoundation.uninit(ao);
        if (!asked)
            break;
    }
    return true;
}

int main(void)
{
    @autoreleasepool {
        static int players[3];
        struct ao *ao = open_ao(-1);
        CHECK(ao, "a PCM output opens");
        if (!ao)
            return 1;
        ao->global = (void *)&players[0];
        audio_out_avfoundation.start(ao);
        sleep_ms(3000);

        // Nothing wrong: nothing done.
        struct seen a = look(ao);
        CHECK(a.rate == 1 && a.contiguous && !logged(NULL) && !reloads, "it plays undisturbed (%d lines)",
              logged(NULL));

        // Stopped from outside.
        stop_from_outside(ao);
        struct seen stop = look(ao);
        int64_t t = mp_time_ns(), away = 0;
        struct seen s = stop;
        while (s.time <= stop.time && mp_time_ns() - t < MS(4000)) {
            int64_t standing = s.mp;
            sleep_ms(5);
            s = look(ao);
            away = s.mp - standing;
        }
        printf("stopped from outside: %s after %.0f ms\n", s.time > stop.time ? "goes on" : "stands",
               (mp_time_ns() - t) / 1e6);
        CHECK(s.time > stop.time && s.rate == 1, "a clock stopped from outside goes on");
        // (By then it may have run for as long as nobody looked.)
        CHECK(s.time - stop.time < MS(90) + away, "from the same place (%.0f ms on, %.0f not looked)",
              (s.time - stop.time) / 1e6, away / 1e6);
        CHECK(s.contiguous && s.first <= s.time && s.end > s.time, "with the sound it held");
        sleep_ms(500);
        s = look(ao);
        CHECK(NEAR(last_out_ns, s.mp + s.end - s.time), "and the core is told when that ends (%.1f ms off)",
              (last_out_ns - (s.mp + s.end - s.time)) / 1e6);
        CHECK(!reloads, "without opening the output again");

        // Paused by the person: it stays stopped.
        core_paused = true;
        audio_out_avfoundation.set_pause(ao, true);
        stop_from_outside(ao);
        struct seen paused = look(ao);
        int lines_before = logged(NULL);
        sleep_ms(2500);
        s = look(ao);
        CHECK(s.rate == 0 && s.time == paused.time && logged(NULL) == lines_before, "a pause is left alone");
        core_paused = false;
        audio_out_avfoundation.set_pause(ao, false);
        sleep_ms(500);
        CHECK(look(ao).rate == 1 && look(ao).time > paused.time, "and the resume plays on");

        // A server that sends nothing for longer than a clock may stand, then
        // a seek that takes as long: neither is a stopped clock.
        lines_before = logged("clock");
        core_empty = true;
        sleep_ms(5500);
        core_empty = false;
        pcm_ask(ao);
        sleep_ms(500);
        s = look(ao);
        CHECK(s.rate == 1 && s.count && !reloads && logged("clock") == lines_before,
              "a slow server is left alone (%d lines)", logged("clock") - lines_before);
        audio_out_avfoundation.reset(ao);
        sleep_ms(5500);
        CHECK(look(ao).rate == 0 && logged("clock") == lines_before, "a seek is left alone");
        audio_out_avfoundation.start(ao);
        sleep_ms(1000);
        CHECK(look(ao).rate == 1 && !reloads && logged("clock") == lines_before, "and it plays on after it");

        // Stopped again each time it is started: a few steps, then the output
        // is asked to be opened again, once.
        lines_before = logged(NULL);
        int64_t asked = stop_until_asked(ao, 3000, 1);
        CHECK(reloads == 1, "the output is asked to be opened again (%d)", reloads);
        // (Longer than it waits after that step.)
        for (t = mp_time_ns(); mp_time_ns() - t < MS(2500); sleep_ms(5))
            stop_from_outside(ao);
        CHECK(reloads == 1, "once");
        CHECK(logged(NULL) - lines_before <= 4, "no loop (%d steps)", logged(NULL) - lines_before);
        audio_out_avfoundation.uninit(ao);

        // The outputs opened in a row for it have an end.
        bool told = !asked || outputs_in_a_row(&players[0], asked);
        for (int n = 1; n < 3 && !told; n++) {
            printf("this machine was too slow to tell: once more, for another player\n");
            ao = open_for(&players[n]);
            audio_out_avfoundation.start(ao);
            asked = stop_until_asked(ao, 700, 5);
            CHECK(asked, "asked for again");
            audio_out_avfoundation.uninit(ao);
            told = !asked || outputs_in_a_row(&players[n], asked);
        }
        CHECK(told, "the outputs in a row were followed to their end");
    }
    printf(failures ? "PCM output: %d FAILED\n" : "PCM output: all passed\n", failures);
    return failures != 0;
}
