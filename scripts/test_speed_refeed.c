// See test_speed_refeed.sh.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

#define UPDATE_AD (UINT64_C(1) << 19)
enum { STATUS_SYNCING, STATUS_READY, STATUS_PLAYING, STATUS_DRAINING, STATUS_EOF };
struct ao { double delay; bool untimed; bool pcm; };
struct ao_chain { bool spdif_passthrough; };
struct MPOpts { double playback_speed, playback_pitch; bool pitch_correction; double volume; };
struct MPContext { struct MPOpts *opts; struct ao_chain *ao_chain; struct ao *ao; int audio_status; };
static double ao_get_delay(struct ao *ao) { return ao->delay; }
static bool ao_untimed(struct ao *ao) { return ao->untimed; }
static bool ao_plays_pcm(struct ao *ao) { return ao->pcm; }

static uint64_t speed_flags(struct MPContext *mpctx, void *opt_ptr, uint64_t flags)
{
    struct MPOpts *opts = mpctx->opts;
#include "speed_refeed.inc"
    return flags;
}

int main(void)
{
    struct MPOpts opts = { 1, 1, true, 100 };
    struct ao ao = { .delay = 2.4, .pcm = true };
    struct ao_chain chain = { 0 };
    struct MPContext m = { &opts, &chain, &ao, STATUS_PLAYING };

    // A deep output playing PCM: the sound is made again at the new speed.
    CHECK(speed_flags(&m, &opts.playback_speed, 0) == UPDATE_AD);
    CHECK(speed_flags(&m, &opts.playback_pitch, 0) == UPDATE_AD);
    CHECK(speed_flags(&m, &opts.pitch_correction, 0) == UPDATE_AD);
    // Other flags of the option stay.
    CHECK(speed_flags(&m, &opts.playback_speed, 1) == (UPDATE_AD | 1));
    // Another option: nothing.
    CHECK(speed_flags(&m, &opts.volume, 0) == 0);
    // A shallow output (audiounit, WASAPI): left as it was.
    ao.delay = 0.2;
    CHECK(speed_flags(&m, &opts.playback_speed, 0) == 0);
    ao.delay = 0.26;
    CHECK(speed_flags(&m, &opts.playback_speed, 0) == UPDATE_AD);
    ao.delay = 2.4;
    // Passthrough: no speed filter made it (the app leaves passthrough first).
    ao.pcm = false;
    CHECK(speed_flags(&m, &opts.playback_speed, 0) == 0);
    ao.pcm = true;
    // A chain that may try passthrough but plays PCM (spdif_passthrough is
    // set for every chain until the decoder says otherwise; a FLAC file on
    // a Mac): made again.
    chain.spdif_passthrough = true;
    CHECK(speed_flags(&m, &opts.playback_speed, 0) == UPDATE_AD);
    chain.spdif_passthrough = false;
    // Not playing yet (starting, after a seek), or no output, or none timed.
    m.audio_status = STATUS_SYNCING;
    CHECK(speed_flags(&m, &opts.playback_speed, 0) == 0);
    m.audio_status = STATUS_PLAYING;
    ao.untimed = true;
    CHECK(speed_flags(&m, &opts.playback_speed, 0) == 0);
    ao.untimed = false;
    m.ao = NULL;
    CHECK(speed_flags(&m, &opts.playback_speed, 0) == 0);
    m.ao = &ao;
    m.ao_chain = NULL;
    CHECK(speed_flags(&m, &opts.playback_speed, 0) == 0);

    if (failures) {
        printf("%d failures\n", failures);
        return 1;
    }
    printf("test_speed_refeed: ok\n");
    return 0;
}
