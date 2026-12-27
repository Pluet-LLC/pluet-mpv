// An audio session interruption whose end the system does not tell, in
// ao_avfoundation (patch 0444): with the AVPlayer sink, whose checks of the
// playhead it holds off, on a fake clock. The harness is
// test_ao_avfoundation_fallback.m's. Run
// scripts/test_ao_session_interruption.sh.
#define main fallback_main
#include "test_ao_avfoundation_fallback.m"
#undef main

int main(void)
{
    @autoreleasepool {
        int64_t t = MP_TIME_S_TO_NS(1000);
        set_clock(t);
        struct ao *ao = open_ao(AF_FORMAT_S_EAC3);
        CHECK(ao, "an E-AC-3 output opens");
        if (!ao)
            return 1;
        struct priv *p = ao->priv;
        const int64_t timeout = p->avp_stall.timeout_ns;
        audio_out_avfoundation.start(ao);
        prime(ao);
        // (The playhead moved and then stopped, as in the harness.)
        dispatch_sync(p->queue, ^{ p->avp_start_deadline = -1; });
        tick(ao);

        // Interrupted: nothing is said of the stream while it may last.
        dispatch_sync(p->queue, ^{
            p->avp_interrupted = true;
            [p->player setRate:0];
        });
        tick(ao);
        set_clock(t += MP_TIME_MS_TO_NS(4900));
        struct priv s = tick(ao);
        CHECK(s.avp_interrupted && !logged(MSGL_WARN, "playback stalled"), "an interruption is waited for");

        // Its end is never told. The session is given: over, and the player
        // the system paused goes on.
        for (int n = 0; n < 10; n++) {
            set_clock(t += MP_TIME_MS_TO_NS(50));
            s = tick(ao);
        }
        __block float rate = 0;
        dispatch_sync(p->queue, ^{ rate = p->player.rate; });
        CHECK(!s.avp_interrupted, "an interruption without an end is over when the session is given");
        CHECK(rate == 1, "the player goes on (rate %.1f)", rate);
        CHECK(!logged(MSGL_WARN, "playback stalled"), "with a fresh window for it");

        // And the checks are on again: a playhead that stands is acted on.
        for (int64_t end = t + timeout + MP_TIME_S_TO_NS(1); t < end;) {
            set_clock(t += MP_TIME_MS_TO_NS(50));
            tick(ao);
        }
        CHECK(logged(MSGL_WARN, "playback stalled") >= 1, "the watchdog looks at the playhead again");

        // Paused by the person meanwhile: nothing is asked or started.
        dispatch_sync(p->queue, ^{ p->avp_interrupted = true; });
        tick(ao);
        audio_out_avfoundation.set_pause(ao, true);
        set_clock(t += MP_TIME_S_TO_NS(100));
        s = tick(ao);
        dispatch_sync(p->queue, ^{ rate = p->player.rate; });
        CHECK(rate == 0, "a pause is left alone");
        CHECK(!fallbacks && !reloads, "the stream was not given up");
        audio_out_avfoundation.uninit(ao);
        free_ao(ao);
    }
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures != 0;
}
