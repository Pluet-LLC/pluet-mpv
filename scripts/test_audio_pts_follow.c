// Behavioral regression for mpv patch 0332, extracted by
// test_audio_pts_follow.sh from filters/f_decoder_wrapper.c:
// correct_audio_pts(), with the real MP_PTS_ROUNDING_TOLERANCE and MPCLAMP.
// The decoder wrapper's state and the audio frame are stand-ins.
//
// The audio pts continues by the decoded samples and moves towards the
// file's timestamp by their distance times the frame's length in seconds
// (the share of a second the frame covers). That share is a gain: above 1 it
// moves past the timestamp, and the next frame steps back the other way, the
// very steps the patch is there to remove. A frame of a second or more
// (large PCM packets, low sample rates) must move all the way and no
// further.
//
// What must hold:
//   - small offsets are followed smoothly: the error shrinks every frame and
//     never changes sign, for frames of 20 ms, 1 s and 1.5 s;
//   - an offset at or above the rounding tolerance is taken at once;
//   - the first frame takes its timestamp;
//   - a frame without a timestamp continues by the samples.
#include <math.h>
#include <stdbool.h>
#include <stdio.h>

static int failures;
static const char *scenario = "";
#define CHECK(cond, ...) \
    do { \
        if (!(cond)) { \
            printf("FAIL: %s: ", scenario); \
            printf(__VA_ARGS__); \
            printf("\n"); \
            failures++; \
        } \
    } while (0)

#define MP_NOPTS_VALUE (-0x1p+63)
#define MP_STATS(ctx, ...) ((void)(ctx))
#define MP_WARN(ctx, ...) ((void)(ctx))
typedef int mp_mutex;
static void mp_mutex_lock(mp_mutex *m) {}
static void mp_mutex_unlock(mp_mutex *m) {}

struct sh_stream { bool missing_timestamps; };
struct priv {
    struct sh_stream *header;
    double play_dir;
    double pts;
    mp_mutex cache_lock;
    bool pts_reset;
};
struct mp_aframe { double pts, duration; };
static double mp_aframe_get_pts(struct mp_aframe *f) { return f->pts; }
static double mp_aframe_duration(struct mp_aframe *f) { return f->duration; }
static void mp_aframe_set_pts(struct mp_aframe *f, double pts) { f->pts = pts; }

#include "audio_pts.inc"

static struct sh_stream header;
static struct priv new_priv(void)
{
    return (struct priv){.header = &header, .play_dir = 1, .pts = MP_NOPTS_VALUE};
}

// Frames of len seconds whose timestamps run offset seconds after the
// samples from the second frame on: the pts each frame gets must close in on
// the timestamps without ever passing them.
static void follow(double len, double offset)
{
    struct priv p = new_priv();
    struct mp_aframe f = {.pts = 0, .duration = len};
    correct_audio_pts(&p, &f);
    CHECK(f.pts == 0, "the first frame got %f", f.pts);
    double prev_err = offset;
    for (int n = 1; n < 40; n++) {
        double ts = n * len + offset;
        f = (struct mp_aframe){.pts = ts, .duration = len};
        correct_audio_pts(&p, &f);
        // The error this frame starts with is what the last one left.
        double err = ts - f.pts;
        CHECK(err * offset >= -1e-12,
              "len %g offset %g: frame %d passed its timestamp (error %.6f ms)",
              len, offset, n, err * 1000);
        CHECK(fabs(err) <= fabs(prev_err) + 1e-12,
              "len %g offset %g: frame %d error grew to %.6f ms",
              len, offset, n, err * 1000);
        prev_err = err;
    }
    // The pts the next frame starts from is close to its timestamp.
    double left = 40 * len + offset - p.pts;
    CHECK(fabs(left) < fabs(offset) * 0.5 + 1e-9,
          "len %g offset %g: still %.6f ms off after 40 frames", len, offset, left * 1000);
}

int main(void)
{
    scenario = "small offsets are followed without steps";
    follow(0.020, 0.002);
    follow(0.020, -0.002);
    follow(0.5, 0.003);
    follow(1.0, 0.002);
    follow(1.5, 0.002);
    follow(1.5, -0.003);
    follow(3.0, 0.002);

    {
        scenario = "a jump is taken at once";
        struct priv p = new_priv();
        struct mp_aframe f = {.pts = 0, .duration = 0.02};
        correct_audio_pts(&p, &f);
        f = (struct mp_aframe){.pts = 0.02 + 2 * MP_PTS_ROUNDING_TOLERANCE, .duration = 0.02};
        correct_audio_pts(&p, &f);
        CHECK(f.pts == 0.02 + 2 * MP_PTS_ROUNDING_TOLERANCE, "got %f", f.pts);
    }

    {
        scenario = "a frame without a timestamp continues by the samples";
        struct priv p = new_priv();
        struct mp_aframe f = {.pts = 1.0, .duration = 1.5};
        correct_audio_pts(&p, &f);
        f = (struct mp_aframe){.pts = MP_NOPTS_VALUE, .duration = 1.5};
        correct_audio_pts(&p, &f);
        CHECK(f.pts == 2.5, "got %f", f.pts);
    }

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("audio pts follow: all checks passed\n");
    return 0;
}
