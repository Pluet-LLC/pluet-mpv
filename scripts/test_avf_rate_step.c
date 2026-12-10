// vo_avfoundation's speed-change rule (patch 0397), compiled verbatim from
// the final Apple series by test_avf_rate_step.sh and driven as draw_frame()
// and update_media_timebase_for_frame() drive it, against a model of a
// media-mode layer: a frame is shown when the timebase reaches its media
// time.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "avf_rate_step.inc"

#define MS 1000000.0

static int failures;

static void check(bool ok, const char *what)
{
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

// A timebase: what it was set to, in the order it took effect.
struct seg {
    double from_host, media, rate;
};

struct timebase {
    struct seg s[64];
    int n;
};

// CMTimebaseSetRateAndAnchorTime(rate, media at host), called at `when`.
static void anchor(struct timebase *tb, double when, double rate, double media, double host)
{
    tb->s[tb->n++] = (struct seg){when, media + (when - host) * rate, rate};
}

// The host time a frame handed over at `handed` is shown: when the timebase
// first is at its media time from then on.
static double shown_at(const struct timebase *tb, double media, double handed)
{
    for (int i = 0; i < tb->n; i++) {
        double end = i + 1 < tb->n ? tb->s[i + 1].from_host : INFINITY;
        if (end <= handed)
            continue;
        double from = fmax(tb->s[i].from_host, handed);
        double at_from = tb->s[i].media + (from - tb->s[i].from_host) * tb->s[i].rate;
        if (at_from >= media)
            return from;
        double at = from + (media - at_from) / tb->s[i].rate;
        if (at < end)
            return at;
    }
    return INFINITY;
}

struct result {
    double worst_ms;        // a frame's time on screen against its plan
    int switches;
    double rate;
};

// 120 frames of `fps`, the speed going from s1 to s2 at frame 40, each drawn
// lead_ms before its time. three: the VO as it was (the new speed taken at the
// third frame of it, anchored at that frame when it is drawn).
static struct result run(double fps, double s1, double s2, double lead_ms, bool three,
                         bool rounded)
{
    enum { N = 120, AT = 40 };
    double frame = 1e9 / fps;
    int64_t pts[N + 1], host[N + 1], dur[N + 1];
    double t = 5e9;
    for (int i = 0; i <= N; i++) {
        pts[i] = rounded ? (int64_t)floor(i * frame / 1e6 + 0.5) * 1000000
                         : (int64_t)llround(i * frame);
        host[i] = (int64_t)llround(t);
        if (i > 0) {
            dur[i - 1] = (int64_t)llround((pts[i] - pts[i - 1]) / (i - 1 < AT ? s1 : s2));
            host[i] = host[i - 1] + dur[i - 1];
        }
        t = (double)host[i];
    }
    struct timebase tb = {0};
    anchor(&tb, (double)host[0] - lead_ms * MS, s1, (double)pts[0], (double)host[0]);
    struct avf_rate_step st = {0};
    struct result r = {.rate = s1};
    // A switch its timer is still to make.
    bool pending = false;
    double p_rate = 0, p_media = 0, p_host = 0;
    for (int i = 0; i < N; i++) {
        double now = (double)host[i] - lead_ms * MS;
        if (pending && p_host <= now) {
            anchor(&tb, p_host, p_rate, p_media, p_host);
            pending = false;
        }
        double nr;
        int64_t at_pts, at_host;
        if (three) {
            if (i == AT + 2) {
                r.rate = s2;
                r.switches++;
                anchor(&tb, now, s2, (double)pts[i], (double)host[i]);
            }
            continue;
        }
        if (!avf_rate_step_frame(&st, pts[i], dur[i], host[i], r.rate, &nr, &at_pts, &at_host))
            continue;
        r.rate = nr;
        r.switches++;
        pending = avf_rate_step_pending(at_host, (int64_t)now);
        if (pending) {
            p_rate = nr;
            p_media = (double)at_pts;
            p_host = (double)at_host;
        } else {
            anchor(&tb, now, nr, (double)at_pts, (double)at_host);
        }
    }
    if (pending)
        anchor(&tb, p_host, p_rate, p_media, p_host);
    for (int i = 0; i < N; i++) {
        double off = fabs(shown_at(&tb, (double)pts[i], (double)host[i] - lead_ms * MS) -
                          (double)host[i]) / MS;
        r.worst_ms = off > r.worst_ms ? off : r.worst_ms;
    }
    return r;
}

int main(void)
{
    const double speeds[][2] = {{1, 2}, {2, 1}, {1, 1.5}, {1, 0.5}, {1, 4}, {1.25, 1}, {1, 1.1}};
    const double leads[] = {4, 30, 60, 128};
    const double rates[] = {23.976, 59.94};
    char what[160];
    for (size_t f = 0; f < 2; f++) {
        for (size_t s = 0; s < sizeof(speeds) / sizeof(speeds[0]); s++) {
            double worst = 0, before = 0;
            bool right = true;
            for (size_t l = 0; l < 4; l++) {
                struct result r = run(rates[f], speeds[s][0], speeds[s][1], leads[l], false, false);
                struct result o = run(rates[f], speeds[s][0], speeds[s][1], leads[l], true, false);
                worst = fmax(worst, r.worst_ms);
                before = fmax(before, o.worst_ms);
                right = right && fabs(r.rate - speeds[s][1]) < 1e-4 &&
                        r.switches >= 1 && r.switches <= AVF_RATE_STEP_SAMPLES;
            }
            printf("%.3f fps, %.2fx -> %.2fx: frames off their planned times by at most %.3f ms "
                   "(%.1f ms with the speed taken at the third frame)\n", rates[f], speeds[s][0],
                   speeds[s][1], worst, before);
            snprintf(what, sizeof(what), "%.3f fps %.2fx -> %.2fx: every frame at its planned time",
                     rates[f], speeds[s][0], speeds[s][1]);
            check(worst < 0.01 && right, what);
            // (The model shows what it is for: a frame or more off before.)
            if (f == 0 && fabs(speeds[s][0] - speeds[s][1]) >= 0.5)
                check(before > 10, "(the model shows the hitch of the speed taken late)");
        }
    }

    // Timestamps rounded to the millisecond (Matroska): the durations are of
    // the same rounding, so the plan is followed as closely.
    {
        struct result r = run(23.976, 1, 2, 60, false, true);
        printf("rounded timestamps, 1x -> 2x: at most %.3f ms off, speed %.4f\n", r.worst_ms, r.rate);
        check(r.worst_ms < 0.5 && fabs(r.rate - 2) < 0.03, "rounded timestamps: the plan is followed");
    }

    // No change of speed: nothing, whatever the stream does.
    {
        struct avf_rate_step st = {0};
        double nr;
        int64_t ap, ah;
        bool any = false;
        int64_t pts = 0, host = 1000000000;
        // 24 fps, then 60 fps (the frame rate changes, the speed does not),
        // then back; then a gap in the timestamps.
        for (int i = 0; i < 300; i++) {
            int64_t d = i < 100 || i >= 200 ? 41708333 : 16683333;
            any |= avf_rate_step_frame(&st, pts, d, host, 1.0, &nr, &ap, &ah);
            pts += d + (i == 250 ? 5000000000LL : 0);
            host += d;
        }
        check(!any, "a change of the stream's frame rate is not a change of speed");
        // Durations that alternate (41 and 42 ms): no speed change either.
        st = (struct avf_rate_step){0};
        pts = 0;
        for (int i = 0; i < 200; i++) {
            int64_t d = i % 3 ? 42000000 : 41000000;
            any |= avf_rate_step_frame(&st, pts, d, host, 1.0, &nr, &ap, &ah);
            pts += d;
            host += d;
        }
        check(!any, "rounded durations are not a change of speed");
    }

    // The frame it starts with, and what ends a step.
    {
        struct avf_rate_step st = {0};
        double nr = 0;
        int64_t ap = 0, ah = 0;
        const int64_t d = 40000000;
        int64_t pts = 0, host = 2000000000;
        for (int i = 0; i < 10; i++) {
            check(!avf_rate_step_frame(&st, pts, d, host, 1.0, &nr, &ap, &ah), "steady: nothing");
            pts += d;
            host += d;
        }
        // The first frame at 2x: its duration is half. Nothing is known yet.
        int64_t p0 = pts, h0 = host;
        check(!avf_rate_step_frame(&st, pts, d / 2, host, 1.0, &nr, &ap, &ah),
              "the frame a step starts with says nothing by itself");
        pts += d;
        host += d / 2;
        check(avf_rate_step_frame(&st, pts, d / 2, host, 1.0, &nr, &ap, &ah) && nr == 2.0 &&
              ap == p0 && ah == h0, "the next frame gives the speed, from the frame it started with");
        int more = 0;
        for (int i = 0; i < 10; i++) {
            pts += d;
            host += d / 2;
            bool got = avf_rate_step_frame(&st, pts, d / 2, host, 2.0, &nr, &ap, &ah);
            more += got;
            check(!got || (nr == 2.0 && ap == p0 && ah == h0), "the frames after refine it, same anchor");
        }
        check(more == AVF_RATE_STEP_SAMPLES - 1, "a step is followed for a few frames, then closed");
        // A frame without a time (a redraw, a frame step) ends what was open.
        pts += d;
        check(!avf_rate_step_frame(&st, pts, d, host, 2.0, &nr, &ap, &ah), "back to 1x: its first frame");
        check(!avf_rate_step_frame(&st, pts, 0, 0, 2.0, &nr, &ap, &ah) && !st.open && !st.have,
              "a frame without a time ends an open step");
        check(avf_rate_step_pending(100, 99) && !avf_rate_step_pending(100, 100) &&
              !avf_rate_step_pending(0, 5), "pending until the frame's time");
    }

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("avf rate step: ok\n");
    return 0;
}
