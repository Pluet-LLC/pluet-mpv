// See test_ao_avfoundation_resume_heard.sh.
#import <AVFoundation/AVFoundation.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "avp_sound_wait.inc"

#define MS INT64_C(1000000)

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int64_t host_ns(void)
{
    return CMTimeConvertScale(CMClockGetTime(CMClockGetHostTimeClock()), 1000000000,
                              kCMTimeRoundingMethod_Default).value;
}

// The playhead as the driver reads it (avp_current_time_ns()), and whether
// its timebase runs (avp_check_sound()).
static int64_t playhead_ns(AVPlayerItem *item)
{
    CMTimebaseRef timebase = item.timebase;
    if (!timebase)
        return 0;
    return CMTimeConvertScale(CMTimebaseGetTime(timebase), 1000000000,
                              kCMTimeRoundingMethod_Default).value;
}

static bool runs(AVPlayerItem *item)
{
    CMTimebaseRef timebase = item.timebase;
    return timebase && CMTimebaseGetRate(timebase) > 0;
}

// The playhead and the time it was read at; false when the two reads around
// it were more than a millisecond apart (the thread was put aside).
static bool look(AVPlayerItem *item, int64_t *at, int64_t *pos)
{
    int64_t before = host_ns();
    *pos = playhead_ns(item);
    int64_t after = host_ns();
    *at = before + (after - before) / 2;
    return after - before < MS;
}

// A minute of silence, 48 kHz stereo 16 bit.
static bool write_silence(const char *path)
{
    const uint32_t rate = 48000, bytes = rate * 4 * 60;
    uint8_t h[44] = "RIFF____WAVEfmt ";
    uint32_t v;
    v = 36 + bytes; memcpy(h + 4, &v, 4);
    v = 16; memcpy(h + 16, &v, 4);
    h[20] = 1; h[22] = 2;
    memcpy(h + 24, &rate, 4);
    v = rate * 4; memcpy(h + 28, &v, 4);
    h[32] = 4; h[34] = 16;
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &bytes, 4);
    FILE *f = fopen(path, "wb");
    if (!f)
        return false;
    void *zero = calloc(1, bytes);
    bool ok = fwrite(h, 1, sizeof(h), f) == sizeof(h) && fwrite(zero, 1, bytes, f) == bytes;
    free(zero);
    return fclose(f) == 0 && ok;
}

static void *run(void *arg)
{
    @autoreleasepool {
        const char *path = arg;
        if (!write_silence(path)) {
            printf("FAIL: could not write %s\n", path);
            exit(1);
        }
        AVPlayerItem *item = [AVPlayerItem playerItemWithURL:
            [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]]];
        AVPlayer *player = [AVPlayer playerWithPlayerItem:item];
        [player setRate:1];
        int64_t t0 = host_ns();
        while (playhead_ns(item) < 500 * MS && host_ns() - t0 < 10000 * MS)
            usleep(5000);
        if (playhead_ns(item) < 500 * MS) {
            printf("SKIP: no player plays here (item status %d, %s)\n", (int)item.status,
                   item.error ? item.error.localizedDescription.UTF8String : "no error");
            exit(0);
        }

        const int64_t grace = 4000 * MS, ahead = 250 * MS;
        for (int n = 0; n < 6; n++) {
            [player setRate:0];
            usleep(300000 + n * 170000);
            int64_t resumed, pos0;
            look(item, &resumed, &pos0);
            struct avp_sound_wait w = {0};
            avp_sound_wait_begin(&w, resumed, pos0, grace);
            [player setRate:1];
            // The driver's looks, every 5 ms.
            enum avp_sound r;
            int64_t at, pos;
            int looks = 0;
            do {
                usleep(5000);
                look(item, &at, &pos);
                r = avp_sound_wait_check(&w, at, pos, runs(item));
                looks++;
            } while (r == AVP_SOUND_WAITS);
            CHECK(r == AVP_SOUND_ON && !w.waiting,
                  "resume %d: the wait ended at its limit, not by the playhead", n);
            if (r != AVP_SOUND_ON)
                continue;
            CHECK(pos > pos0 && at > resumed, "resume %d: the playhead went on", n);
            // The time the core works out at that look for a frame due
            // `ahead` further on in the stream (mpv's clock is the playhead).
            int64_t plan = at + ahead;
            // Where the playhead is from then on, against the time: it goes
            // on at the rate of time from the look that ended the wait.
            double worst = 0;
            int64_t reached = 0;
            int good = 0;
            // At least that long, and for more than 50 looks: a busy machine
            // wakes this thread every 7 ms or so, not every one, and the same
            // number then takes longer.
            while (host_ns() < plan + 100 * MS ||
                   (good <= 50 && host_ns() < plan + 3000 * MS)) {
                usleep(1000);
                int64_t t, p;
                if (!look(item, &t, &p))
                    continue;
                good++;
                double off = ((p - pos) - (t - at)) / 1e6;
                if (fabs(off) > fabs(worst))
                    worst = off;
                if (!reached && p >= pos + ahead)
                    reached = t - (p - (pos + ahead));
            }
            CHECK(good > 50, "resume %d: too few looks to say (%d)", n, good);
            CHECK(fabs(worst) < 2.0,
                  "resume %d: the playhead left the time by %+.3f ms after the wait", n, worst);
            CHECK(reached && llabs(reached - plan) < 2 * MS,
                  "resume %d: the frame's time was off by %+.3f ms", n, (reached - plan) / 1e6);
            printf("resume %d: heard to go on %.1f ms after the resume (%d looks), the "
                   "playhead %.1f ms on; then with the time within %+.3f ms, the frame's "
                   "time off by %+.3f ms\n", n, (at - resumed) / 1e6, looks,
                   (pos - pos0) / 1e6, worst, (reached - plan) / 1e6);
        }
        // A pause while it is waited for takes the wait back, as the driver's.
        [player setRate:0];
        usleep(300000);
        struct avp_sound_wait w = {0};
        avp_sound_wait_begin(&w, host_ns(), playhead_ns(item), 4000 * MS);
        avp_sound_wait_end(&w);
        CHECK(avp_sound_wait_check(&w, host_ns(), playhead_ns(item), runs(item)) == AVP_SOUND_IDLE,
              "a wait that was taken back went on");
    }
    printf(failures ? "%d FAILED\n" : "ao_avfoundation resume heard: ok\n", failures);
    exit(failures ? 1 : 0);
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    // AVPlayer attaches its item on the main queue.
    pthread_t thread;
    pthread_create(&thread, NULL, run, argv[1]);
    dispatch_main();
}
