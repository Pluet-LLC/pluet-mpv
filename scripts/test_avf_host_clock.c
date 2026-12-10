// vo_avfoundation's host-mode clock (patch 0391), compiled verbatim from the
// final Apple series by test_avf_host_clock.sh and driven the way draw_frame()
// and the VO's controls drive it, against a model of a sample buffer layer:
// it shows, of the samples handed over, the one with the latest stamp its
// clock has reached.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "avf_host_present.inc"
#include "avf_host_clock.inc"

#define MS INT64_C(1000000)

static int failures;

static void check(bool ok, const char *what)
{
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

// The VO and its layer.
struct model {
    struct avf_host_clock c;
    int64_t host;           // mp_time_ns()
    int64_t stamp[64];      // samples handed over
    int id[64];
    int n;
};

static int64_t clock_now(const struct model *m)
{
    return m->c.stopped ? m->c.stopped_ns : m->host + m->c.shift_ns;
}

// The id of the frame on screen (-1: none).
static int on_screen(const struct model *m)
{
    int at = avf_host_ring_shown(m->stamp, m->n, clock_now(m));
    return at < 0 ? -1 : m->id[at];
}

static void hand_over(struct model *m, int id, int64_t stamp)
{
    m->stamp[m->n] = stamp;
    m->id[m->n++] = id;
}

// draw_frame(): a frame planned for host time target_ns.
static int64_t draw(struct model *m, int id, int64_t target_ns, bool timed, bool redraw,
                    bool still, bool replay, enum avf_host_frame *kind_out)
{
    struct avf_host_clock *c = &m->c;
    const int64_t window = (128 + 50) * MS;
    enum avf_host_frame kind = avf_host_frame_kind(c, timed, redraw, still, replay);
    int64_t stamp;
    if (c->stopped && kind != AVF_HOST_TIMED) {
        stamp = kind == AVF_HOST_AFTER ? ++c->last_stamp_ns : avf_host_clock_show(c, kind);
    } else {
        int64_t host = avf_host_present_ns(c->last_stamp_ns ? c->last_stamp_ns - c->shift_ns : 0,
                                           target_ns, window);
        c->last_stamp_ns = host + c->shift_ns;
        stamp = c->last_stamp_ns;
        if (timed && !redraw && !still)
            c->fresh = false;
    }
    if (kind_out)
        *kind_out = kind;
    hand_over(m, id, stamp);
    return stamp;
}

static void seek(struct model *m)
{
    // The flush: the layer keeps what CoreMedia already took, here all of it.
    avf_host_clock_reset(&m->c, m->host + m->c.shift_ns);
}

int main(void)
{
    const int64_t frame = 41708333, lead = 128 * MS;

    // A pause and a resume. Frames are handed over a queue lead ahead.
    {
        struct model m = {.c = {.fresh = true}, .host = 5000 * MS};
        int64_t start = m.host;
        for (int i = 0; i < 8; i++)
            draw(&m, i, start + i * frame, true, false, false, false, NULL);
        // 100 ms in: frame 2 is on screen (83.4 to 125.1 ms), 3 to 7 are queued.
        m.host = start + 100 * MS;
        check(on_screen(&m) == 2, "playing: the frame on screen is the one whose time has come");
        avf_host_clock_stop(&m.c, m.host + m.c.shift_ns, false);
        m.host += 3000 * MS;
        check(on_screen(&m) == 2, "a pause stops the picture at once, on the frame that was up");
        // It ran on before: by now the last frame handed over would be up.
        struct model old = m;
        old.c.stopped = false;
        check(on_screen(&old) == 7, "(the clock left running shows the queued frames in the pause)");

        avf_host_clock_start(&m.c, m.host);
        check(m.c.shift_ns == -3000 * MS, "a resume: the shift is what the pause took");
        check(on_screen(&m) == 2, "a resume starts from the frame that was up");
        // Frame 3 was due 25.1 ms after the pause: it is, after the resume.
        m.host += 25 * MS;
        check(on_screen(&m) == 2, "a resume: the next frame not before its time");
        m.host += 1 * MS;
        check(on_screen(&m) == 3, "a resume: the queued frames follow at their own times");
        // The core plans frame 8 one frame after 7, on its schedule (which
        // lost the pause too): stamped a frame after 7's, to the ns.
        int64_t s7 = m.stamp[7];
        int64_t s8 = draw(&m, 8, start + 8 * frame + 3000 * MS, true, false, false, false, NULL);
        check(s8 == s7 + frame, "a resume: new frames continue the queue with their spacing");
    }

    // A seek while playing, done within the queue lead: the frames after it
    // were stamped 1 ns apart until their times passed the last stamp.
    {
        struct model m = {.c = {.fresh = true}, .host = 9000 * MS};
        int64_t start = m.host;
        for (int i = 0; i < 6; i++)
            draw(&m, i, start + lead + i * frame, true, false, false, false, NULL);
        int64_t old_last = m.c.last_stamp_ns;
        m.host = start + 2 * frame;     // the last is 128 + 125 ms ahead still
        seek(&m);
        check(m.c.fresh && m.host + m.c.shift_ns == old_last + 1,
              "a seek: the clock goes past everything stamped before it");
        int64_t first = m.host + 5 * MS, prev = 0;
        bool spaced = true, after = true, on_time = true;
        for (int i = 0; i < 6; i++) {
            int64_t target = first + i * frame;
            int64_t s = draw(&m, 100 + i, target, true, false, false, false, NULL);
            spaced &= i == 0 || s - prev == frame;
            after &= s > old_last;
            // Shown when the host clock reaches its planned time.
            on_time &= s - m.c.shift_ns == target;
            prev = s;
        }
        check(spaced, "a seek: the frames after it keep their spacing (no stamps 1 ns apart)");
        check(after, "a seek: no frame of before it can show after one of after it");
        check(on_time, "a seek: every frame is shown at its planned time");
        m.host = first;
        check(on_screen(&m) == 100, "a seek: the first frame after it is up at its time");

        // No stamp ahead: nothing moves.
        int64_t shift = m.c.shift_ns;
        m.host += 2000 * MS;
        seek(&m);
        check(m.c.shift_ns == shift, "a seek with nothing queued ahead leaves the clock alone");
    }

    // Paused: a seek, a redraw, a late subtitle, a frame step, a frame that
    // was on its way.
    {
        struct model m = {.c = {.fresh = true}, .host = 20000 * MS};
        int64_t start = m.host;
        for (int i = 0; i < 6; i++)
            draw(&m, i, start + i * frame, true, false, false, false, NULL);
        m.host = start + 50 * MS;       // frame 1 is up, 2 to 5 queued
        avf_host_clock_stop(&m.c, m.host + m.c.shift_ns, false);
        enum avf_host_frame kind;

        // A frame the core queued as the pause came: behind the others.
        draw(&m, 6, start + 6 * frame, true, false, false, false, &kind);
        check(kind == AVF_HOST_TIMED && on_screen(&m) == 1,
              "paused: a frame on its way is queued, not shown");

        // Something changed (a redraw): the frame on screen again, in place.
        int64_t s = draw(&m, 50, 0, false, true, true, false, &kind);
        check(kind == AVF_HOST_SCREEN && on_screen(&m) == 50 && s == m.c.stopped_ns,
              "paused: a redraw is shown at once");
        check(m.stamp[2] > m.c.stopped_ns && m.c.last_stamp_ns == m.stamp[6],
              "paused: a redraw leaves the queued frames queued");
        // A late subtitle for the newest frame, which is still queued.
        s = draw(&m, 51, 0, false, true, true, true, &kind);
        check(kind == AVF_HOST_AFTER && s == m.stamp[6] + 1 && on_screen(&m) == 50,
              "paused: a late subtitle goes with its frame, after it");
        // The resume plays them out in order.
        avf_host_clock_start(&m.c, m.host + 500 * MS);
        m.host += 500 * MS + 2 * frame - 50 * MS + 1 * MS;
        check(on_screen(&m) == 2, "paused: after a redraw the resume still shows every queued frame");
        m.host += 10 * frame;
        check(on_screen(&m) == 51, "paused: the late subtitle's sample is the last");

        // A seek while paused: the frame is shown at once, past the old ones.
        avf_host_clock_stop(&m.c, m.host + m.c.shift_ns, false);
        draw(&m, 60, m.host + lead, true, false, false, false, NULL);  // (queued ahead)
        seek(&m);
        s = draw(&m, 70, m.host, true, false, false, false, &kind);
        check(kind == AVF_HOST_NEWEST && on_screen(&m) == 70,
              "paused: the frame after a seek is shown at once");
        s = draw(&m, 71, m.host, true, false, false, false, &kind);
        check(kind == AVF_HOST_NEWEST && on_screen(&m) == 71,
              "paused: so is the next seek's");
        // The late subtitle of a frame that is on screen: at once too.
        draw(&m, 72, 0, false, true, true, true, &kind);
        check(kind == AVF_HOST_SCREEN && on_screen(&m) == 72,
              "paused: a late subtitle for the frame on screen is shown at once");

        // A frame step: resume, one still frame, pause. The frame is ahead of
        // the clock when the pause comes; the pause stops on it.
        avf_host_clock_start(&m.c, m.host);
        m.c.fresh = false;
        s = draw(&m, 80, m.host + 30 * MS, true, false, true, false, &kind);
        check(kind == AVF_HOST_AFTER, "a frame step's frame is stamped like any still frame");
        m.host += 2 * MS;
        avf_host_clock_stop(&m.c, m.host + m.c.shift_ns, true);
        check(on_screen(&m) == 80 && m.c.stopped_ns == s, "a frame step's frame is shown by its pause");
        // Without a step the pause stops where it is.
        struct model n = m;
        avf_host_clock_start(&n.c, n.host);
        draw(&n, 81, n.host + 100 * MS, true, false, false, false, NULL);
        avf_host_clock_stop(&n.c, n.host + n.c.shift_ns, false);
        check(on_screen(&n) == 80, "a pause without a step leaves the queued frame queued");
    }

    // Start paused: the first frame is shown.
    {
        struct model m = {.c = {.fresh = true}, .host = 100 * MS};
        avf_host_clock_stop(&m.c, m.host, false);
        enum avf_host_frame kind;
        draw(&m, 1, m.host + 40 * MS, true, false, false, false, &kind);
        check(kind == AVF_HOST_NEWEST && on_screen(&m) == 1, "paused at the start: the first frame shows");
    }

    // Which picture a draw uses (patch 0392): a frame a skip left out is not
    // drawn again, the last frame sent is.
    {
        check(avf_host_frame_picture(AVF_HOST_TIMED, false, false, true, true) ==
                  AVF_HOST_PICTURE_OWN &&
              avf_host_frame_picture(AVF_HOST_NEWEST, false, false, true, true) ==
                  AVF_HOST_PICTURE_OWN, "a frame is drawn as itself");
        check(avf_host_frame_picture(AVF_HOST_AFTER, false, true, true, true) ==
                  AVF_HOST_PICTURE_SENT &&
              avf_host_frame_picture(AVF_HOST_AFTER, true, true, false, true) ==
                  AVF_HOST_PICTURE_SENT,
              "a redraw of a frame that was left out draws the last frame sent");
        check(avf_host_frame_picture(AVF_HOST_SCREEN, false, false, true, true) ==
                  AVF_HOST_PICTURE_SHOWN &&
              avf_host_frame_picture(AVF_HOST_SCREEN, false, true, true, true) ==
                  AVF_HOST_PICTURE_SHOWN,
              "a redraw while the clock stands draws the frame on screen");
        check(avf_host_frame_picture(AVF_HOST_SCREEN, true, false, true, true) ==
                  AVF_HOST_PICTURE_OWN,
              "a late subtitle is drawn on its own frame");
        check(avf_host_frame_picture(AVF_HOST_AFTER, false, true, false, false) ==
                  AVF_HOST_PICTURE_OWN &&
              avf_host_frame_picture(AVF_HOST_SCREEN, false, false, false, false) ==
                  AVF_HOST_PICTURE_OWN,
              "with nothing sent yet a frame is drawn as itself");
    }

    // The frame on screen among those handed over.
    {
        int64_t stamps[] = {100, 200, 300, 150, 150};
        check(avf_host_ring_shown(stamps, 5, 99) == -1 && avf_host_ring_shown(stamps, 5, 100) == 0 &&
              avf_host_ring_shown(stamps, 5, 199) == 4 && avf_host_ring_shown(stamps, 5, 250) == 1 &&
              avf_host_ring_shown(stamps, 5, 1000) == 2 && avf_host_ring_shown(stamps, 0, 1000) == -1,
              "the frame on screen: the latest stamp reached, the later of two alike");
    }

    // A frame shown at once waits for a layer that a flush left not ready.
    {
        int64_t start = 7000 * MS;
        check(avf_ready_give_up_ns(start, start, true) == start + 100 * MS,
              "a frame shown at once waits for the layer");
        check(avf_ready_give_up_ns(start, start, false) < start,
              "(with its draw time for a deadline it was given up at once)");
        check(avf_ready_give_up_ns(start, start + 128 * MS, false) == start + 124 * MS &&
              avf_ready_give_up_ns(start, 0, false) == start + 2 * MS,
              "timed frames wait as before");
    }

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("avf host clock: ok\n");
    return 0;
}
