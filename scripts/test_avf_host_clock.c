// vo_avfoundation's host-mode clock (patches 0391, 0406 and 0413), compiled verbatim from the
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
    // A resume that waits (0406): as the VO keeps it.
    int64_t queue_end;      // the last timed stamp plus its duration
    int64_t resume_ns;      // mp_time_ns() of the resume
    int64_t start_ns;       // the clock starts then (its timer); 0: none set
    int64_t period;         // the refresh, 0: not known
    // A resume whose sound is waited for (0413): as the VO keeps it.
    bool sound_waits;       // the core holds its plans
    bool sound_waited;      // it did since the resume
    bool core_held;         // what the core last said (vo_frame_plan_held()),
                            // which VOCTRL_FRAME_PLAN_HELD tells the VO after
};

#define FRAME INT64_C(41708333)
#define RESUME_WAIT (1000 * MS)     // AVF_HOST_RESUME_WAIT_NS
#define SOUND_WAIT (70000 * MS)     // AVF_HOST_SOUND_WAIT_NS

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

static int64_t plan_sound(struct model *m, int64_t target_ns);

// draw_frame(): a frame planned for host time target_ns.
static int64_t draw(struct model *m, int id, int64_t target_ns, bool timed, bool redraw,
                    bool still, bool replay, enum avf_host_frame *kind_out)
{
    struct avf_host_clock *c = &m->c;
    const int64_t window = (128 + 50) * MS;
    enum avf_host_frame kind = avf_host_frame_kind(c, timed, redraw, still, replay);
    int64_t stamp;
    if (timed && kind == AVF_HOST_TIMED)
        plan_sound(m, target_ns);
    if (c->stopped && kind != AVF_HOST_TIMED) {
        stamp = kind == AVF_HOST_AFTER ? ++c->last_stamp_ns : avf_host_clock_show(c, kind);
    } else {
        int64_t host = avf_host_present_ns(c->last_stamp_ns ? c->last_stamp_ns - c->shift_ns : 0,
                                           target_ns, window);
        c->last_stamp_ns = host + c->shift_ns;
        stamp = c->last_stamp_ns;
        if (timed && !redraw && !still) {
            c->fresh = false;
            m->queue_end = c->last_stamp_ns + FRAME;
        }
    }
    if (kind_out)
        *kind_out = kind;
    hand_over(m, id, stamp);
    return stamp;
}

// host_clock_resume(): true if the start waits.
static bool resume(struct model *m)
{
    struct avf_host_clock *c = &m->c;
    if (!avf_host_clock_resume_waits(c, m->queue_end)) {
        avf_host_clock_start(c, m->host);
        return false;
    }
    c->resume_wait = true;
    m->resume_ns = m->host;
    m->start_ns = m->host + RESUME_WAIT;
    return true;
}

// The time goes to host_ns; the start's timer runs when it is due.
static void advance(struct model *m, int64_t host_ns)
{
    if (m->start_ns && host_ns >= m->start_ns) {
        avf_host_clock_start(&m->c, m->start_ns);
        m->start_ns = 0;
    }
    m->host = host_ns;
}

// Eight frames from start on, paused 100 ms in: frame 2 is up, 3 to 7 queued.
static struct model paused_with_queue(int64_t start)
{
    struct model m = {.c = {.fresh = true}, .host = start};
    for (int i = 0; i < 8; i++)
        draw(&m, i, start + i * FRAME, true, false, false, false, NULL);
    m.host = start + 100 * MS;
    avf_host_clock_stop(&m.c, m.host + m.c.shift_ns, false);
    m.host += 3000 * MS;
    return m;
}

// VOCTRL_FRAME_PLAN: the core plans the next frame for target_ns.
static void plan(struct model *m, int64_t target_ns)
{
    struct avf_host_clock *c = &m->c;
    if (!c->stopped || !c->resume_wait)
        return;
    int64_t at = avf_host_clock_resume_start(c, m->queue_end, target_ns, m->resume_ns,
                                             m->host, m->period);
    if (at) {
        avf_host_clock_plan(c, at);
        m->start_ns = at;
    }
}

// The sound stopped with the picture, 100 ms after the frames' start, and
// goes on at sound_ns; the frame after frame i is due a frame after it in the
// sound's time. Frames `from` to n-1 are still to be handed over, each a queue
// lead before it is due. Each of frames 3 to n-1 comes up when its sound
// plays, to the ns, frame 2 stands until then, and the stamps of the new
// frames go on from the queue's, a frame apart.
static bool with_the_sound(struct model *m, int from, int n, int64_t sound_ns)
{
    const int64_t lead = 128 * MS;
    bool ok = true;
    for (int i = 3; i < n; i++) {
        int64_t due = sound_ns + i * FRAME - 100 * MS;
        for (; from < n && sound_ns + from * FRAME - 100 * MS - lead < due; from++) {
            int64_t at = sound_ns + from * FRAME - 100 * MS;
            if (at - lead > m->host)
                advance(m, at - lead);
            int64_t last = m->c.last_stamp_ns;
            ok &= draw(m, from, at, true, false, false, false, NULL) == last + FRAME;
        }
        advance(m, due - 1);
        ok &= on_screen(m) == i - 1;
        advance(m, due);
        ok &= on_screen(m) == i;
    }
    return ok;
}

// --- A resume whose sound is not heard to go on yet (0413): a compressed
// stream's player goes on when it gets there, and the core holds its plans
// until the playhead is seen to (vo_set_frame_plan_held()).

// host_clock_resume() with the plans held or not: true if the start waits.
static bool resume_held(struct model *m, bool held)
{
    struct avf_host_clock *c = &m->c;
    bool sound_waits = held && avf_host_clock_sound_waits(c);
    if (!avf_host_clock_resume_waits(c, m->queue_end) && !sound_waits) {
        avf_host_clock_start(c, m->host);
        return false;
    }
    c->resume_wait = true;
    m->sound_waits = m->sound_waited = sound_waits;
    m->core_held = held;
    m->resume_ns = m->host;
    m->start_ns = m->host + (sound_waits ? SOUND_WAIT : RESUME_WAIT);
    return true;
}

// The core says it (vo_set_frame_plan_held()); the VO hears of it later.
static void core_holds(struct model *m, bool held)
{
    m->core_held = held;
}

// VOCTRL_FRAME_PLAN_HELD (host_clock_sound()), after the core said it.
static void held(struct model *m, bool waits)
{
    struct avf_host_clock *c = &m->c;
    m->core_held = waits;
    if (c->stopped && c->resume_wait && m->sound_waits != waits) {
        m->sound_waits = waits;
        if (waits)
            m->sound_waited = true;
        m->start_ns = m->host + (waits ? SOUND_WAIT : RESUME_WAIT);
    }
}

// VOCTRL_FRAME_PLAN, or the time of a frame handed over
// (host_clock_resume_frame()): returns how far the clock was moved on for a
// start that is late, -1 if the time set no start. While the VO has been told
// that the core holds its plans a time sets nothing, unless the core has said
// since that it no longer does (the plan or frame came first).
static int64_t plan_sound(struct model *m, int64_t target_ns)
{
    struct avf_host_clock *c = &m->c;
    if (!c->stopped || !c->resume_wait)
        return -1;
    if (m->sound_waits) {
        if (m->core_held)
            return -1;
        m->sound_waits = false;
    }
    int64_t at = avf_host_clock_resume_start(c, m->queue_end, target_ns, m->resume_ns,
                                             m->host, m->period);
    if (!at)
        return -1;
    int64_t late = m->sound_waited
        ? avf_host_clock_resume_late(c, m->queue_end,
                                     avf_host_ring_next(m->stamp, m->n, c->stopped_ns),
                                     target_ns, at, m->period) : 0;
    m->sound_waited = false;
    avf_host_clock_plan(c, at);
    m->start_ns = at;
    return late;
}

// pause (host_clock_pause(): host_start_drop() first).
static void pause_(struct model *m)
{
    m->start_ns = 0;
    m->c.resume_wait = false;
    m->sound_waits = m->sound_waited = false;
    avf_host_clock_stop(&m->c, m->host + m->c.shift_ns, false);
}

// The frame on screen at host_ns, after the start set has run: advance()
// without handing anything over.
static int shown_at(struct model *m, int64_t host_ns)
{
    advance(m, host_ns);
    return on_screen(m);
}

static void seek(struct model *m)
{
    // The flush: the layer keeps what CoreMedia already took, here all of it.
    avf_host_clock_reset(&m->c, m->host + m->c.shift_ns);
}

int main(void)
{
    const int64_t frame = FRAME, lead = 128 * MS;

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

    // A resume where the sound goes on later than the resume (0406). The PCM
    // sink starts its clock 100 ms ahead and tells the core, which plans the
    // next frame by that at once; the frame itself is handed over a queue lead
    // before its time, which is after the sound has started.
    {
        const int64_t start = 5000 * MS, ahead = 100 * MS;
        struct model m = paused_with_queue(start);
        int64_t resumed = m.host, sound = resumed + ahead;
        int64_t s7 = m.stamp[7];

        // As it was: the clock runs from the resume, frame 3 is up 100 ms
        // before its sound, and frame 7 then stands 100 ms longer than a frame.
        struct model old = m;
        avf_host_clock_start(&old.c, old.host);
        old.host = resumed + 3 * FRAME - 100 * MS;
        check(on_screen(&old) == 3, "(run from the resume, the queued frames lead their sound)");
        int64_t old8 = draw(&old, 8, sound + 8 * FRAME - 100 * MS, true, false, false, false, NULL);
        check(old8 - s7 == FRAME + ahead, "(and the last of them stands that long for the next)");

        check(resume(&m), "a resume with frames queued waits for the sound");
        check(m.c.stopped && on_screen(&m) == 2, "a resume that waits: the picture stands");
        // The core's plan for frame 8: a frame after 7 in the sound's time.
        int64_t due8 = sound + 8 * FRAME - 100 * MS;
        advance(&m, resumed + 2 * MS);
        plan(&m, due8);
        check(m.c.stopped && m.start_ns == sound,
              "a resume: the clock is set to start when the sound does");
        // Something drawn again before the start: the frame on screen, in
        // place, and the start stays.
        enum avf_host_frame kind;
        struct model r = m;
        draw(&r, 50, 0, false, true, true, false, &kind);
        avf_host_clock_plan(&r.c, r.start_ns);
        check(kind == AVF_HOST_SCREEN && on_screen(&r) == 50 && r.c.stopped,
              "a resume: a redraw before the start is shown at once, and starts nothing");
        advance(&r, sound + 3 * FRAME - 100 * MS);
        check(!r.c.stopped && on_screen(&r) == 3,
              "a resume: after a redraw the start is the same, and the queue plays");
        advance(&m, sound - 1);
        check(m.c.stopped && on_screen(&m) == 2, "a resume: the picture stands until the sound starts");
        check(with_the_sound(&m, 8, 12, sound),
              "a resume: every queued frame comes up with its sound, and the new ones after them");
        check(!m.c.stopped && llabs(m.c.shift_ns + (3000 * MS + ahead)) <= 1,
              "a resume: the shift is the pause and the sound's wait");
    }

    // The same for a passthrough resume set for a time (300 ms), and for a
    // sink that takes no time (the plan asks for a start that is past).
    {
        const int64_t waits[] = {300 * MS, 0};
        for (int w = 0; w < 2; w++) {
            struct model m = paused_with_queue(7000 * MS);
            int64_t sound = m.host + waits[w];
            resume(&m);
            advance(&m, m.host + 2 * MS);
            if (sound < m.host)
                sound = m.host;
            plan(&m, sound + 8 * FRAME - 100 * MS);
            check(m.start_ns == sound, "a resume: the start follows the sound, whatever it waits");
            check(with_the_sound(&m, 8, 11, sound),
                  "a resume: the queued frames come up with their sound");
        }
    }

    // A frame that was on its way when the pause came, drawn after the
    // resume: queued behind the others, and it sets no start.
    {
        struct model m = paused_with_queue(5000 * MS);
        int64_t sound = m.host + 100 * MS, s7 = m.stamp[7];
        resume(&m);
        advance(&m, m.host + 1 * MS);
        // Planned before the pause, as if there had been none.
        int64_t s8 = draw(&m, 8, 5000 * MS + 8 * FRAME, true, false, false, false, NULL);
        check(m.c.resume_wait && m.c.stopped && s8 == s7 + FRAME,
              "a resume: a frame of before the pause is queued and sets no start");
        plan(&m, sound + 9 * FRAME - 100 * MS);
        check(m.start_ns == sound, "a resume: the plan for the frame after it sets the start");
        check(with_the_sound(&m, 9, 12, sound), "a resume: all of them come up with their sound");
    }

    // No plan before the frame itself (it sets the start, which is then
    // past: at once); no frame at all (the clock starts after the wait);
    // nothing queued (it does not wait); a pause before the start.
    {
        struct model m = paused_with_queue(5000 * MS);
        int64_t resumed = m.host;
        resume(&m);
        advance(&m, resumed + 150 * MS);
        draw(&m, 8, resumed + 100 * MS + 8 * FRAME - 100 * MS, true, false, false, false, NULL);
        check(m.start_ns == m.host, "a resume: a frame that comes late starts the clock at once");
        advance(&m, m.host + 1);
        check(!m.c.stopped, "(it runs)");

        m = paused_with_queue(5000 * MS);
        resumed = m.host;
        resume(&m);
        advance(&m, resumed + RESUME_WAIT - 1);
        check(m.c.stopped && on_screen(&m) == 2, "a resume without a frame waits");
        advance(&m, resumed + RESUME_WAIT + 3 * FRAME - 100 * MS);
        check(!m.c.stopped && on_screen(&m) == 3,
              "a resume without a frame starts after the wait, and plays the queue");

        // A seek while paused shows its frame; nothing is queued after it.
        m = paused_with_queue(5000 * MS);
        seek(&m);
        draw(&m, 70, m.host, true, false, false, false, NULL);
        check(!resume(&m) && !m.c.stopped, "a resume with nothing queued does not wait");

        // A pause before the start came: nothing has moved.
        m = paused_with_queue(5000 * MS);
        int64_t stood = m.c.stopped_ns;
        resume(&m);
        advance(&m, m.host + 2 * MS);
        plan(&m, m.host + 98 * MS + 8 * FRAME - 100 * MS);
        advance(&m, m.host + 20 * MS);
        m.start_ns = 0;             // host_start_drop()
        m.c.resume_wait = false;
        check(m.c.stopped && m.c.stopped_ns == stood && on_screen(&m) == 2,
              "a pause before the start leaves the clock where it stood");
        m.host += 2000 * MS;
        int64_t sound = m.host + 100 * MS;
        check(resume(&m), "(and the next resume waits again)");
        advance(&m, m.host + 2 * MS);
        plan(&m, sound + 8 * FRAME - 100 * MS);
        check(m.start_ns == sound && with_the_sound(&m, 8, 10, sound),
              "a resume after a pause in the wait: with the sound again");
    }

    // With the refresh known the clock starts a whole number of refreshes
    // from where it stopped (the queued frames keep their places in their
    // refreshes), the nearest to the sound's start and never before now.
    {
        const int64_t period = 16683333;
        struct model m = paused_with_queue(5000 * MS);
        m.period = period;
        int64_t stopped_host = m.c.stopped_ns - m.c.shift_ns;
        int64_t sound = m.host + 100 * MS;
        resume(&m);
        advance(&m, m.host + 2 * MS);
        plan(&m, sound + 8 * FRAME - 100 * MS);
        int64_t off = m.start_ns - sound;
        check((m.start_ns - stopped_host) % period == 0 && off <= period / 2 &&
              off >= -period / 2 && m.start_ns >= m.host,
              "a resume: the start is on the refreshes of before the pause, nearest the sound");

        m = paused_with_queue(5000 * MS);
        m.period = period;
        stopped_host = m.c.stopped_ns - m.c.shift_ns;
        int64_t resumed = m.host;
        resume(&m);
        advance(&m, resumed + 151 * MS);
        plan(&m, resumed + 8 * FRAME);
        check((m.start_ns - stopped_host) % period == 0 && m.start_ns >= m.host &&
              m.start_ns - m.host < period,
              "a resume: a late plan starts the clock on the next of those refreshes");
    }

    // A compressed stream's resume (0413). The player takes its own time to
    // go on, 283 ms here, and nothing says so ahead: mpv's clock is the
    // playhead, which stands until then, so a time worked out at the resume
    // says that the sound goes on now.
    {
        const int64_t latency = 283 * MS, heard = 9 * MS;
        struct model m = paused_with_queue(5000 * MS);
        int64_t resumed = m.host, sound = resumed + latency;

        // As it was (0406 alone): the first time worked out sets the start,
        // and the queued frames run 283 ms ahead of their sound.
        struct model old = m;
        resume(&old);
        plan(&old, resumed + 8 * FRAME - 100 * MS);
        check(old.start_ns == resumed && shown_at(&old, sound) == 7,
              "(started by the time worked out at the resume, the whole queue has "
              "played when its sound goes on)");

        // Now: the clock waits while the core holds its plans, also past the
        // second a resume without a plan waits.
        check(resume_held(&m, true), "a resume whose sound is waited for waits");
        check(m.c.stopped && on_screen(&m) == 2, "sound waited for: the picture stands");
        // A time worked out meanwhile (were one to come) sets nothing.
        advance(&m, resumed + 100 * MS);
        check(plan_sound(&m, m.host + 8 * FRAME - 100 * MS) == -1 && m.c.resume_wait &&
              m.start_ns == resumed + SOUND_WAIT,
              "sound waited for: a time worked out by the clock that stands sets no start");
        advance(&m, sound - 1);
        check(m.c.stopped && on_screen(&m) == 2,
              "sound waited for: the frame of the pause is held until the sound goes on");
        // The playhead is seen to go on 9 ms after it did; the plan is then
        // of the sound that plays: frame 8 is due when its sound is.
        advance(&m, sound + heard);
        held(&m, false);
        check(m.c.stopped && m.start_ns == m.host + RESUME_WAIT,
              "sound waited for: the end of the wait leaves a second for the plan");
        int64_t late = plan_sound(&m, sound + 8 * FRAME - 100 * MS);
        check(late == heard && m.start_ns == m.host,
              "sound waited for: the clock starts at once, as far on as the sound is");
        check(on_screen(&m) == 2, "sound waited for: nothing is left out but 9 ms of frame 2");
        check(with_the_sound(&m, 8, 12, sound),
              "sound waited for: every queued frame comes up with its sound, to the ns, "
              "and the new ones follow a frame apart");
        check(!m.c.stopped && m.c.shift_ns == m.c.stopped_ns - (sound + heard),
              "sound waited for: the shift is the pause, the player's time and what was left out");
    }

    // The same whatever the player takes, and however late it is heard of
    // (up to less than the frame on screen has left): to the ns.
    {
        static const int64_t latency[] = {40, 97, 180, 310, 450, 720, 1500, 3900};
        static const int64_t heard[] = {1, 6, 11, 20, 25};
        bool ok = true;
        for (int i = 0; i < 8; i++) {
            for (int j = 0; j < 5; j++) {
                struct model m = paused_with_queue(5000 * MS);
                int64_t sound = m.host + latency[i] * MS;
                resume_held(&m, true);
                advance(&m, sound + heard[j] * MS);
                ok &= m.c.stopped && on_screen(&m) == 2;
                held(&m, false);
                ok &= plan_sound(&m, sound + 8 * FRAME - 100 * MS) == heard[j] * MS;
                ok &= with_the_sound(&m, 8, 12, sound);
            }
        }
        check(ok, "sound waited for: exact for players that take 40 ms to 3.9 s");
    }

    // Heard of later than frame 2 had left (a VO thread that was held up for
    // 70 ms): no queued frame is left out. The clock goes on no further than
    // frame 3, which comes up at once, and the queue plays a frame apart from
    // there, behind its sound by the rest (44.9 ms); the frames planned after
    // the resume are stamped by the sound again, and never before the queue.
    {
        struct model m = paused_with_queue(5000 * MS);
        int64_t sound = m.host + 283 * MS, s3 = m.stamp[3], gap = s3 - m.c.stopped_ns;
        resume_held(&m, true);
        advance(&m, sound + 70 * MS);
        held(&m, false);
        int64_t start = m.host;
        check(plan_sound(&m, sound + 8 * FRAME - 100 * MS) == gap && m.start_ns == start &&
              m.c.stopped_ns == s3,
              "sound heard of late: the clock goes on no further than the next queued frame");
        bool ok = on_screen(&m) == 3;
        for (int i = 4; i < 8; i++)
            ok &= shown_at(&m, start + (i - 3) * FRAME - 1) == i - 1 &&
                  shown_at(&m, start + (i - 3) * FRAME) == i;
        check(ok, "sound heard of late: frame 3 is up at once, and each queued frame follows "
              "a frame after the one before");
        int64_t s7 = m.c.last_stamp_ns;
        check(draw(&m, 8, sound + 8 * FRAME - 100 * MS, true, false, false, false, NULL) > s7,
              "sound heard of late: a new frame never comes before the queue");
        draw(&m, 9, sound + 9 * FRAME - 100 * MS, true, false, false, false, NULL);
        check(shown_at(&m, sound + 9 * FRAME - 100 * MS - 1) == 8 &&
              shown_at(&m, sound + 9 * FRAME - 100 * MS) == 9,
              "sound heard of late: the new frames are at their sound's time again");
    }
    {
        // Later than the whole queue: no further than the next queued frame
        // either.
        struct model m = paused_with_queue(5000 * MS);
        int64_t sound = m.host + 283 * MS, s3 = m.stamp[3], stood = m.c.stopped_ns;
        resume_held(&m, true);
        advance(&m, sound + 600 * MS);
        held(&m, false);
        check(plan_sound(&m, sound + 8 * FRAME - 100 * MS) == s3 - stood &&
              m.c.stopped_ns == s3 && on_screen(&m) == 3,
              "sound heard of later than the queue is long: the clock goes to the next "
              "queued frame, no further");
    }

    // With the refresh known the clock goes on in whole refreshes, from a
    // start on the refreshes of before the pause: the queued frames keep
    // their places inside them, and are within half a refresh of their sound.
    // Never past the next queued frame (frame 3, 25.1 ms on): the most whole
    // refreshes before it then, and the queue up to a refresh more behind its
    // sound than the time past it.
    {
        const int64_t period = 16683333;
        bool ok = true, capped = false;
        for (int64_t heard = 1 * MS; heard <= 40 * MS; heard += 3 * MS) {
            struct model m = paused_with_queue(5000 * MS);
            m.period = period;
            int64_t stopped_host = m.c.stopped_ns - m.c.shift_ns, stood = m.c.stopped_ns;
            int64_t most = m.stamp[3] - stood;
            int64_t sound = m.host + 283 * MS;
            resume_held(&m, true);
            advance(&m, sound + heard);
            held(&m, false);
            int64_t late = plan_sound(&m, sound + 8 * FRAME - 100 * MS);
            // Where the clock is when the sound is at the pause's place plus x:
            // off by what the start is from the sound, less what was left out.
            int64_t off = (m.start_ns - sound) - late;
            ok &= late >= 0 && late % period == 0 && m.c.stopped_ns == stood + late &&
                  late <= most &&
                  (m.start_ns - stopped_host) % period == 0 && m.start_ns >= m.host &&
                  m.start_ns - m.host < period && off >= -period / 2;
            if (off > period / 2) {
                // Capped: the time past frame 3, and less than a refresh more.
                capped = true;
                ok &= late == most / period * period &&
                      off - ((m.start_ns - sound) - most) < period;
            }
        }
        check(ok, "sound waited for, refresh known: whole refreshes, within half of one, "
              "or the most before the next queued frame");
        check(capped, "(the frame step past the next queued frame was reached)");
    }

    // A sound that does not go on: the output gives the wait up at its limit
    // (4 s), and the picture starts by the time worked out then, as it did
    // before, with nothing left out.
    {
        struct model m = paused_with_queue(5000 * MS);
        int64_t resumed = m.host;
        resume_held(&m, true);
        advance(&m, resumed + 4000 * MS);
        check(m.c.stopped && on_screen(&m) == 2, "no sound: the picture stands for the limit");
        held(&m, false);
        check(plan_sound(&m, m.host + 8 * FRAME - 100 * MS) == 0 && m.start_ns == m.host,
              "no sound: the picture starts at the limit, nothing left out");
        check(shown_at(&m, m.host + 3 * FRAME - 100 * MS) == 3, "no sound: the queue plays");

        // No plan after the end of the wait either: a second later.
        m = paused_with_queue(5000 * MS);
        resumed = m.host;
        resume_held(&m, true);
        advance(&m, resumed + 4000 * MS);
        held(&m, false);
        advance(&m, resumed + 4000 * MS + RESUME_WAIT - 1);
        check(m.c.stopped, "no sound, no plan: the picture stands a second more");
        check(shown_at(&m, resumed + 4000 * MS + RESUME_WAIT + 3 * FRAME - 100 * MS) == 3,
              "no sound, no plan: then it starts");

        // A core that never says the wait is over: not for ever.
        m = paused_with_queue(5000 * MS);
        resumed = m.host;
        resume_held(&m, true);
        advance(&m, resumed + SOUND_WAIT - 1);
        check(m.c.stopped, "(a wait nobody ends:)");
        advance(&m, resumed + SOUND_WAIT);
        check(!m.c.stopped, "a wait nobody ends is over after seventy seconds");
    }

    // A pause while the sound is waited for takes it back: the clock has not
    // moved, and the next resume waits anew. So does a seek (a reset).
    {
        struct model m = paused_with_queue(5000 * MS);
        int64_t stood = m.c.stopped_ns;
        resume_held(&m, true);
        advance(&m, m.host + 150 * MS);
        pause_(&m);
        advance(&m, m.host + 20000 * MS);
        check(m.c.stopped && m.c.stopped_ns == stood && !m.start_ns && on_screen(&m) == 2,
              "a pause while the sound is waited for: nothing has moved, nothing starts");
        int64_t sound = m.host + 97 * MS;
        check(resume_held(&m, true), "(the next resume waits again)");
        advance(&m, sound + 6 * MS);
        held(&m, false);
        check(plan_sound(&m, sound + 8 * FRAME - 100 * MS) == 6 * MS &&
              with_the_sound(&m, 8, 10, sound),
              "a resume after a pause in the sound's wait: with the sound again");

        m = paused_with_queue(5000 * MS);
        resume_held(&m, true);
        advance(&m, m.host + 150 * MS);
        // host_clock_reset(): what waited starts, the queue is dropped.
        seek(&m);
        avf_host_clock_start(&m.c, m.host);
        m.start_ns = 0;
        held(&m, false);
        check(!m.c.stopped && !m.c.resume_wait && plan_sound(&m, m.host + 50 * MS) == -1,
              "a seek while the sound is waited for: the clock runs for the new frames");
    }

    // The sound waited for with nothing queued (a resume after a frame
    // step): the clock waits all the same, and starts for the next frame.
    {
        struct model m = paused_with_queue(5000 * MS);
        m.c.stopped_ns = m.queue_end;       // stands at the end of what it has
        check(!avf_host_clock_resume_waits(&m.c, m.queue_end),
              "(nothing queued: a resume does not wait)");
        check(resume_held(&m, true) && m.c.stopped,
              "nothing queued, the sound waited for: the clock waits");
        int64_t sound = m.host + 283 * MS;
        advance(&m, sound + 9 * MS);
        held(&m, false);
        check(plan_sound(&m, sound + 30 * MS) == 0 && m.start_ns == sound + 30 * MS,
              "nothing queued: the clock starts when the next frame is due, nothing left out");
        // A stream just reset (a seek while paused) shows its frame at once.
        struct model f = {.c = {.fresh = true, .stopped = true}, .host = 5000 * MS};
        check(!resume_held(&f, true) && !f.c.stopped,
              "a resume after a seek while paused does not wait for the sound");
    }

    // A frame that was on its way when the pause came arrives while the sound
    // is waited for: queued behind the others, and it starts nothing.
    {
        struct model m = paused_with_queue(5000 * MS);
        int64_t paused_at = m.host - 3000 * MS, s7 = m.c.last_stamp_ns;
        int64_t sound = m.host + 283 * MS;
        resume_held(&m, true);
        advance(&m, m.host + 20 * MS);
        int64_t s8 = draw(&m, 8, paused_at + 8 * FRAME - 100 * MS, true, false, false, false, NULL);
        check(m.c.resume_wait && m.c.stopped && s8 == s7 + FRAME && m.sound_waits,
              "sound waited for: a frame of before the pause is queued and sets no start");
        advance(&m, sound + 9 * MS);
        held(&m, false);
        check(plan_sound(&m, sound + 9 * FRAME - 100 * MS) == 9 * MS &&
              with_the_sound(&m, 9, 12, sound),
              "sound waited for: all of them come up with their sound");
    }

    // The core ends the wait and its first frame (or plan) after it reaches
    // the VO before VOCTRL_FRAME_PLAN_HELD does (host_clock_resume_frame()
    // asks the core, vo_frame_plan_held()): that frame sets the start, by the
    // sound, and the end of the wait told after it changes nothing.
    {
        struct model m = paused_with_queue(5000 * MS);
        int64_t s7 = m.c.last_stamp_ns, sound = m.host + 283 * MS;
        resume_held(&m, true);
        advance(&m, sound + 9 * MS);
        core_holds(&m, false);
        check(m.sound_waits && m.c.stopped && on_screen(&m) == 2,
              "(the core no longer holds its plans, the VO is not told yet)");
        int64_t paused = m.c.stopped_ns;
        int64_t s8 = draw(&m, 8, sound + 8 * FRAME - 100 * MS, true, false, false, false, NULL);
        check(!m.sound_waits && !m.c.resume_wait && m.start_ns == m.host &&
              m.c.stopped_ns == paused + 9 * MS,
              "a frame before the end of the wait is told: it starts the clock at once, "
              "as far on as the sound is");
        check(s8 == s7 + FRAME, "a frame before the end of the wait is told: queued a frame apart");
        int64_t start = m.start_ns, stood = m.c.stopped_ns;
        held(&m, false);
        check(m.start_ns == start && m.c.stopped_ns == stood && !m.sound_waits,
              "the end of the wait told after the frame changes nothing");
        check(with_the_sound(&m, 9, 12, sound),
              "a frame before the end of the wait is told: all of them come up with their sound");
    }

    // A PCM resume is as it was (0406): the plans are not held, the start is
    // the sound's, set ahead, and nothing is left out even when it is late.
    {
        struct model m = paused_with_queue(5000 * MS);
        int64_t resumed = m.host, stood = m.c.stopped_ns;
        check(resume_held(&m, false) && m.start_ns == resumed + RESUME_WAIT && !m.sound_waited,
              "plans not held: a resume waits a second for its plan, as before");
        advance(&m, resumed + 151 * MS);
        check(plan_sound(&m, resumed + 100 * MS + 8 * FRAME - 100 * MS) == 0 &&
              m.start_ns == m.host && m.c.stopped_ns == stood,
              "plans not held: a late plan starts the clock at once and leaves nothing out");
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
        // The picture on screen is not handed over again (patch 0442).
        check(avf_host_picture_stays(true, AVF_HOST_PICTURE_SHOWN, false, false),
              "a redraw while the clock stands leaves the picture where it is");
        check(!avf_host_picture_stays(false, AVF_HOST_PICTURE_SHOWN, false, false) &&
              !avf_host_picture_stays(true, AVF_HOST_PICTURE_OWN, false, false) &&
              !avf_host_picture_stays(true, AVF_HOST_PICTURE_SENT, false, false),
              "any other picture is handed over");
        check(!avf_host_picture_stays(true, AVF_HOST_PICTURE_SHOWN, true, false) &&
              !avf_host_picture_stays(true, AVF_HOST_PICTURE_SHOWN, false, true),
              "and one the layer lost, or that is made for each redraw");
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
