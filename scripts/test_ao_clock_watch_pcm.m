// ao_avfoundation's PCM sink with its clock stopped from outside, as the
// system does it (AVSampleBufferRenderSynchronizer's rate set to 0): the
// clock goes on by itself from the same place, not while paused, and never in
// a loop. The harness is test_ao_avfoundation_resume.m's: a real renderer and
// synchronizer, given silence. Run scripts/test_ao_clock_watch.sh.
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

int main(void)
{
    @autoreleasepool {
        static int player_tag;
        struct mpv_global *player = (struct mpv_global *)&player_tag;
        struct ao *ao = open_ao(-1);
        CHECK(ao, "a PCM output opens");
        if (!ao)
            return 1;
        ao->global = player;
        audio_out_avfoundation.start(ao);
        sleep_ms(3000);

        // Nothing wrong: nothing done.
        struct seen a = look(ao);
        CHECK(a.rate == 1 && a.contiguous && !logged(NULL) && !reloads, "it plays undisturbed (%d lines)",
              logged(NULL));

        // Stopped from outside.
        stop_from_outside(ao);
        struct seen stop = look(ao);
        int64_t t = mp_time_ns();
        struct seen s = stop;
        while (s.time <= stop.time && mp_time_ns() - t < MS(4000)) {
            sleep_ms(5);
            s = look(ao);
        }
        printf("stopped from outside: %s after %.0f ms\n", s.time > stop.time ? "goes on" : "stands",
               (mp_time_ns() - t) / 1e6);
        CHECK(s.time > stop.time && s.rate == 1, "a clock stopped from outside goes on");
        CHECK(s.time - stop.time < MS(100), "from the same place (%.0f ms on)", (s.time - stop.time) / 1e6);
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
        for (int n = 0; n < 1000; n++) {
            stop_from_outside(ao);
            sleep_ms(1);
        }
        for (int n = 0; n < 400 && !reloads; n++) {
            stop_from_outside(ao);
            sleep_ms(5);
        }
        CHECK(reloads == 1, "the output is asked to be opened again (%d)", reloads);
        sleep_ms(2000);
        CHECK(reloads == 1, "once");
        CHECK(logged(NULL) - lines_before <= 4, "no loop (%d steps)", logged(NULL) - lines_before);
        audio_out_avfoundation.uninit(ao);

        // The outputs opened in a row for it have an end.
        for (int n = 0; n < 3; n++) {
            // (As ao_init() does: init() has the player's global.)
            ao = calloc(1, sizeof(*ao));
            struct priv *p = calloc(1, sizeof(*p));
            *p = *(const struct priv *)audio_out_avfoundation.priv_defaults;
            *ao = (struct ao){.priv = p, .global = player, .format = AF_FORMAT_FLOAT, .samplerate = RATE};
            ao->channels.num = 2;
            atomic_store(&ao->gain, 1.0f);
            CHECK(audio_out_avfoundation.init(ao) >= 0, "opens again");
            ao->sstride = 8;
            float volume = 0;
            audio_out_avfoundation.control(ao, AOCONTROL_SET_VOLUME, &volume);
            audio_out_avfoundation.start(ao);
            int before = reloads;
            int64_t begun = mp_time_ns();
            while (reloads == before && mp_time_ns() - begun < MS(3500)) {
                stop_from_outside(ao);
                sleep_ms(5);
            }
            CHECK(reloads == before + (n < 2), "output %d: %s", n + 2, reloads == before ?
                  "not asked for again" : "asked for again");
            audio_out_avfoundation.uninit(ao);
        }
    }
    printf(failures ? "PCM output: %d FAILED\n" : "PCM output: all passed\n", failures);
    return failures != 0;
}
