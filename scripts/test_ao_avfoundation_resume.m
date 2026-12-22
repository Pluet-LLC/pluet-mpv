// Behavioral test for ao_avfoundation's PCM sink at a start, a resume and a
// change of the output
// (patches/mpv/pool/0364-avfoundation-start-the-clock-ahead-at-a-start-and-a-resume.patch).
// It drives the driver the way mpv's core does, against a real
// AVSampleBufferAudioRenderer and synchronizer, which only ever get silence
// at volume 0. mp_time_ns() is the host clock the synchronizer is started
// against, so the times the driver reports can be compared with the times
// the clock really runs at. Run scripts/test_ao_avfoundation_resume.sh, which
// builds it against the patched mpv source.

#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "audio/out/ao_avfoundation.m"

// The parts of mpv the driver calls.
static _Atomic int reloads, reads, anchors, tails;
static _Atomic int64_t last_out_ns, first_out_ns, anchor_ns;
// What the core's queue does: nothing while paused or empty, EOF once.
static _Atomic bool core_paused, core_empty, core_eof;

int64_t mp_time_ns(void)
{
    return CMTimeGetNanoseconds(CMClockGetTime(CMClockGetHostTimeClock()));
}
void ao_request_reload(struct ao *ao) { reloads++; }
void ao_request_pcm_fallback(struct ao *ao) { abort(); }
void ao_stop_streaming(struct ao *ao) { abort(); }
void ao_stop_streaming_tail(struct ao *ao) { tails++; }
void ao_finish_streaming(struct ao *ao) { abort(); }
// (Only the compressed sink waits for the sound of a resume.)
void ao_set_sound_waits(struct ao *ao, bool waits) { abort(); }
void ao_set_end_time_ns(struct ao *ao, int64_t out_time_ns)
{
    anchors++;
    atomic_store(&anchor_ns, out_time_ns);
}
int ao_read_data(struct ao *ao, void **data, int samples, int64_t out_time_ns,
                 bool *eof, bool pad_silence, bool blocking)
{
    *eof = false;
    if (core_paused || core_empty)
        return 0;
    memset(data[0], 0, samples * ao->sstride);
    if (!reads++)
        atomic_store(&first_out_ns, out_time_ns);
    atomic_store(&last_out_ns, out_time_ns);
    if (core_eof) {
        *eof = true;
        core_eof = false;
        core_empty = true;
    }
    return samples;
}
bool af_fmt_is_spdif(int format) { return false; }
int af_fmt_to_bytes(int format) { return 4; }
int af_fmt_from_planar(int format) { return format; }
bool af_fmt_is_planar(int format) { return false; }
void *(ta_alloc_size)(void *ta_parent, size_t size) { return calloc(1, size); }
void *ta_dbg_set_loc(void *ptr, const char *name) { return ptr; }
void ta_free(void *ptr) { free(ptr); }
const m_option_type_t m_option_type_bool = {0}, m_option_type_double = {0}, m_option_type_choice = {0};
void ca_fill_asbd(struct ao *ao, AudioStreamBasicDescription *asbd)
{
    *asbd = (AudioStreamBasicDescription){
        .mSampleRate = ao->samplerate,
        .mFormatID = kAudioFormatLinearPCM,
        .mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
        .mBytesPerPacket = 8, .mFramesPerPacket = 1, .mBytesPerFrame = 8,
        .mChannelsPerFrame = 2, .mBitsPerChannel = 32,
    };
}
AudioChannelLayout *ca_get_acl(struct ao *ao, size_t *out_layout_size)
{
    AudioChannelLayout *layout = calloc(1, sizeof(*layout));
    layout->mChannelLayoutTag = kAudioChannelLayoutTag_Stereo;
    *out_layout_size = sizeof(*layout);
    return layout;
}
void ca_get_device_list(struct ao *ao, struct ao_device_list *list) { abort(); }
CFStringRef cfstr_from_cstr(const char *str) { abort(); }
char *cfstr_get_cstr(const CFStringRef cfstr) { return strdup("notification"); }

// Warnings and worse, kept for the checks.
static struct { int lev; char text[200]; } lines[256];
static int line_count;
static pthread_mutex_t lines_lock = PTHREAD_MUTEX_INITIALIZER;

// (0412: the notes on the sink are made, as with a verbose log.)
int mp_msg_level(struct mp_log *log) { return MSGL_V; }
void mp_msg(struct mp_log *log, int lev, const char *format, ...)
{
    if (lev > MSGL_WARN)
        return;
    pthread_mutex_lock(&lines_lock);
    if (line_count < MP_ARRAY_SIZE(lines)) {
        va_list va;
        va_start(va, format);
        lines[line_count].lev = lev;
        vsnprintf(lines[line_count].text, sizeof(lines[0].text), format, va);
        va_end(va);
        line_count++;
    }
    pthread_mutex_unlock(&lines_lock);
}

static int logged(const char *needle)
{
    int n = 0;
    pthread_mutex_lock(&lines_lock);
    for (int i = 0; i < line_count; i++)
        n += !needle || strstr(lines[i].text, needle);
    pthread_mutex_unlock(&lines_lock);
    return n;
}

static int failures;
#define CHECK(cond, ...) do { \
    if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

#define MS(n) MP_TIME_MS_TO_NS(n)
#define RATE 48000
// One buffer of feed(): a tenth of a second.
#define BUFFER_NS MS(100)
// What a time the driver computes from two readings of the clock may be off by.
#define NEAR(a, b) (llabs((long long)((a) - (b))) < MS(5))

// A time the driver set `ahead` after its own reading of the clock, which it
// took between the readings t and now.
#define AHEAD_OF(at, t, ahead) ((at) >= (t) + (ahead) && (at) <= mp_time_ns() + (ahead))

static void sleep_ms(int ms) { usleep(ms * 1000); }

static struct ao *open_ao(double start_ahead)
{
    struct ao *ao = calloc(1, sizeof(*ao));
    struct priv *p = calloc(1, sizeof(*p));
    // As ao_alloc() does, before any init().
    *p = *(const struct priv *)audio_out_avfoundation.priv_defaults;
    if (start_ahead >= 0)
        p->opt_start_ahead = start_ahead;
    ao->priv = p;
    ao->format = AF_FORMAT_FLOAT;
    ao->samplerate = RATE;
    ao->channels.num = 2;
    atomic_store(&ao->gain, 1.0f);
    if (audio_out_avfoundation.init(ao) < 0) {
        free(p);
        free(ao);
        return NULL;
    }
    // ao_init() sets sstride only after the driver's init().
    ao->sstride = 8;
    float volume = 0;
    audio_out_avfoundation.control(ao, AOCONTROL_SET_VOLUME, &volume);
    return ao;
}

// The sink as its queue sees it: its state, the synchronizer's time and rate,
// the clock the driver goes by, and whether the buffers it holds follow one
// another without a gap or an overlap, from which time to which.
struct seen {
    struct priv p;
    int64_t time, clock, mp;
    float rate;
    int count;
    int64_t first, end;
    bool contiguous;
};

static struct seen look(struct ao *ao)
{
    struct priv *p = ao->priv;
    __block struct seen s = {0};
    dispatch_sync(p->queue, ^{
        s.mp = mp_time_ns();
        s.clock = pcm_clock_ns(p);
        s.time = CMTimeGetNanoseconds([p->synchronizer currentTime]);
        s.rate = p->synchronizer.rate;
        memcpy(&s.p, p, sizeof(s.p));
        s.count = (int)p->pcm_queued.count;
        s.contiguous = true;
        for (int n = 0; n < s.count; n++) {
            CMSampleBufferRef b = (CMSampleBufferRef)p->pcm_queued[n];
            int64_t start = CMTimeGetNanoseconds(CMSampleBufferGetPresentationTimeStamp(b));
            int64_t length = CMTimeGetNanoseconds(CMTimeMake(CMSampleBufferGetNumSamples(b), RATE));
            if (!n)
                s.first = start;
            else if (start != s.end)
                s.contiguous = false;
            s.end = start + length;
        }
    });
    return s;
}

// The sink once the renderer has asked for sound and got some.
static struct seen fed(struct ao *ao)
{
    struct seen s = look(ao);
    for (int n = 0; n < 400 && !s.count; n++) {
        sleep_ms(5);
        s = look(ao);
    }
    return s;
}

// Whether the first buffer held is the one stamped at `time`; on a machine
// too busy to look before that one was played and forgotten, nothing is said.
static bool first_at(struct seen s, int64_t time)
{
    return s.count > 0 && (s.first == time || s.time - time >= BUFFER_NS);
}

static void notify(struct ao *ao)
{
    struct priv *p = ao->priv;
    [p->observer handleRestartNotification:[NSNotification
        notificationWithName:AVSampleBufferAudioRendererWasFlushedAutomaticallyNotification
                      object:p->renderer]];
}

int main(void)
{
    @autoreleasepool {
        struct ao *ao = open_ao(-1);
        CHECK(ao, "a PCM output opens");
        if (!ao)
            return 1;
        struct priv *p = ao->priv;
        int64_t ahead = p->opt_start_ahead * 1e9;
        CHECK(ahead == MS(100), "the clock starts 0.1 s ahead by default");

        // (The first start of a process can take longer than the clock is
        // started ahead, on a machine that has played nothing yet: the
        // checks below read the sink inside that time.)
        audio_out_avfoundation.start(ao);
        sleep_ms(300);
        audio_out_avfoundation.reset(ao);
        reads = anchors = 0;

        // A start: the clock is started for a time ahead and stands until
        // then; the first sound is stamped at the time it stands at, and the
        // core is told it ends that far ahead plus its length.
        struct seen s0 = look(ao);
        int64_t t = mp_time_ns();
        audio_out_avfoundation.start(ao);
        struct seen s = look(ao);
        CHECK(s.p.pcm_running && AHEAD_OF(s.p.pcm_sched_at, t, ahead),
              "a start starts the clock %.0f ms ahead (%.1f ms)", ahead / 1e6, (s.p.pcm_sched_at - t) / 1e6);
        CHECK(s.time == s0.time && s.p.pcm_sched_time == s0.time, "and the clock stands where it stood until then");
        CHECK(NEAR(s.clock, s.time - (s.p.pcm_sched_at - s.mp)), "while the driver counts down to that time");
        int64_t sched_at = s.p.pcm_sched_at, sched_time = s.p.pcm_sched_time;
        s = fed(ao);
        CHECK(first_at(s, sched_time) && s.contiguous,
              "the first sound is stamped at the time the clock starts with (%d buffers)", s.count);
        CHECK(NEAR(first_out_ns, sched_at + BUFFER_NS),
              "and the core is told it ends when it will (%.1f ms after the clock starts)",
              (first_out_ns - sched_at) / 1e6);
        CHECK(!s.p.pcm_sched_at || s.time == s0.time, "the clock stands for as long as the driver counts down");
        sleep_ms(260);
        s = look(ao);
        CHECK(!s.p.pcm_sched_at && llabs((s.time - sched_time) - (s.mp - sched_at)) < MS(40),
              "the clock started when it was set to (%.1f ms off)",
              ((s.time - sched_time) - (s.mp - sched_at)) / 1e6);
        CHECK(s.contiguous && NEAR(last_out_ns, s.mp + s.end - s.time),
              "and the sound follows without a gap, ending when the core was told");
        CHECK(anchors == 0, "the reads alone told the core of its end");

        // A pause and a resume: the clock starts ahead again, at the time it
        // was paused at, and the core is told the held sound ends that much
        // later than if it had gone on at once.
        core_paused = true;
        audio_out_avfoundation.set_pause(ao, true);
        struct seen paused = look(ao);
        CHECK(!paused.p.pcm_running && paused.rate == 0 && paused.end > paused.time,
              "a pause stops the clock with sound held (%.0f ms)", (paused.end - paused.time) / 1e6);
        sleep_ms(60);
        core_paused = false;
        t = mp_time_ns();
        audio_out_avfoundation.set_pause(ao, false);
        s = look(ao);
        CHECK(s.p.pcm_running && AHEAD_OF(s.p.pcm_sched_at, t, ahead) && s.time == paused.time,
              "a resume starts the clock ahead, at the time it was paused at");
        CHECK(anchors == 1 && NEAR(anchor_ns, s.p.pcm_sched_at + paused.p.end_time_av - paused.time),
              "and tells the core when the held sound ends now (%.1f ms off)",
              (anchor_ns - (s.p.pcm_sched_at + paused.p.end_time_av - paused.time)) / 1e6);
        CHECK(s.count == paused.count || s.count == paused.count + 1, "what was held stays");
        audio_out_avfoundation.set_pause(ao, false);
        struct seen twice = look(ao);
        CHECK(twice.p.pcm_sched_at == s.p.pcm_sched_at && anchors == 1, "a resume of a running clock changes nothing");
        sched_at = s.p.pcm_sched_at;
        sleep_ms(300);
        s = look(ao);
        CHECK(llabs((s.time - paused.time) - (s.mp - sched_at)) < MS(40) && s.contiguous,
              "the clock went on when it was set to (%.1f ms off)",
              ((s.time - paused.time) - (s.mp - sched_at)) / 1e6);

        // A pause while the clock's start is still ahead. The pause comes
        // 30 ms after the resume, well inside the 100 ms ahead; on a busy
        // machine (a shared CI runner) the sleep can last past the start,
        // and then this is not the case being checked: it is done again.
        // Whether it came before the start is when the pause was made, set
        // against the start the resume set: the synchronizer stops as of
        // that moment, though setRate:0 returns only some 40 ms later (more
        // on a busy machine), so the time after the pause says nothing of it.
        int64_t pause_before_start = 0;
        int tries = 0;
        for (;; tries++) {
            core_paused = true;
            audio_out_avfoundation.set_pause(ao, true);
            paused = look(ao);
            core_paused = false;
            audio_out_avfoundation.set_pause(ao, false);
            int64_t start_at = look(ao).p.pcm_sched_at;
            sleep_ms(30);
            core_paused = true;
            int64_t pause_at = mp_time_ns();
            audio_out_avfoundation.set_pause(ao, true);
            s = look(ao);
            pause_before_start = start_at - pause_at;
            if (pause_before_start >= MS(10) || tries == 20)
                break;
        }
        CHECK(pause_before_start >= MS(10),
              "the pause is made before the clock's start (%.1f ms before it, %d tries)",
              pause_before_start / 1e6, tries + 1);
        CHECK(!s.p.pcm_running && !s.p.pcm_sched_at && s.time == paused.time && s.clock == s.time,
              "a pause before the clock started leaves it where it stood (moved %.1f ms)",
              (s.time - paused.time) / 1e6);
        // The start it was set for comes and goes: the pause took it back,
        // and the clock does not start by itself (nothing is played).
        sleep_ms(250);
        struct seen later = look(ao);
        CHECK(later.rate == 0 && later.time == paused.time && !later.p.pcm_running,
              "the time the start was set for passes and the clock stands (rate %.1f, moved %.1f ms)",
              later.rate, (later.time - paused.time) / 1e6);
        CHECK(later.count == s.count && later.first == s.first,
              "and what the renderer holds is all still to be played (%d of %d buffers)",
              later.count, s.count);

        // An underrun, then a pause and a resume: the core does not resume
        // the driver, it starts it, with no stop before. What the renderer
        // holds stays, and the new sound follows it. (That is `later`, not
        // `paused`: the resume between the two may have read one buffer more,
        // and forgotten one that had been played, when little was held.)
        CHECK(later.contiguous && later.p.end_time_av >= paused.p.end_time_av,
              "nothing of the sound held was lost over the two pauses");
        int reads_then = reads, anchors_then = anchors;
        core_paused = false;
        t = mp_time_ns();
        audio_out_avfoundation.start(ao);
        s = look(ao);
        CHECK(s.p.pcm_running && AHEAD_OF(s.p.pcm_sched_at, t, ahead) && s.time == paused.time,
              "a start without a stop starts the clock ahead where it stood");
        CHECK(s.p.end_time_av >= later.p.end_time_av && s.count >= later.count && s.first == later.first,
              "keeps what the renderer holds (%d of %d buffers)", s.count, later.count);
        CHECK(anchors == anchors_then + 1 && NEAR(anchor_ns, s.p.pcm_sched_at + later.p.end_time_av - later.time),
              "tells the core when that ends");
        // The renderer is asked for more once what it holds is under the
        // lookahead (macOS: max-lookahead 0.5 s, the feed timer set for half
        // that, with 50 ms leeway): about 250 to 300 ms after this start, and
        // on a busy machine later. Waited for until the sound held runs out,
        // which is when a read is late (the sound would stop).
        int64_t held_ns = s.p.end_time_av - s.clock;
        while (reads == reads_then && mp_time_ns() - t < held_ns)
            sleep_ms(5);
        int64_t read_after = mp_time_ns() - t;
        if (read_after < MS(300))
            sleep_ms((int)((MS(300) - read_after) / MS(1)));
        s = look(ao);
        CHECK(reads > reads_then && read_after < held_ns && s.contiguous,
              "and the new sound follows it without lying over it (read %.0f ms after the start, "
              "%.0f ms held)", read_after / 1e6, held_ns / 1e6);
        CHECK(logged(NULL) == 0, "nothing warned so far");

        // The output changes: the system tells of it twice. The clock stops,
        // the sound is handed over again, the clock starts ahead; told again
        // before it started, the sound is handed over once more and the
        // clock has not moved: one break, and no reload.
        struct seen before = look(ao);
        notify(ao);
        struct seen first = look(ao);
        notify(ao);
        struct seen second = look(ao);
        CHECK(logged("the audio output changed") == 1, "two notifications of a change are one break");
        CHECK(first.p.pcm_running && first.p.pcm_sched_at && second.p.pcm_sched_at >= first.p.pcm_sched_at,
              "after which the clock starts ahead");
        CHECK(second.time == first.time && first.time >= before.time && first.time - before.time < MS(50),
              "and has not moved between the two");
        CHECK(second.p.pcm_held && second.count > 0 && second.contiguous && second.first <= first.time + BUFFER_NS,
              "the held sound is the renderer's again (%d buffers)", second.count);
        CHECK(NEAR(anchor_ns, second.p.pcm_sched_at + second.p.end_time_av - second.time),
              "the core is told when it ends now");
        CHECK(reloads == 0, "no reload was asked for");
        sched_at = second.p.pcm_sched_at;
        sleep_ms(300);
        s = look(ao);
        CHECK(llabs((s.time - second.time) - (s.mp - sched_at)) < MS(40) && s.contiguous,
              "and the clock goes on when it was set to (%.1f ms off)",
              ((s.time - second.time) - (s.mp - sched_at)) / 1e6);
        // While paused the clock stays stopped.
        core_paused = true;
        audio_out_avfoundation.set_pause(ao, true);
        notify(ao);
        s = look(ao);
        CHECK(!s.p.pcm_running && s.rate == 0 && !s.p.pcm_sched_at, "a change while paused leaves the clock stopped");
        core_paused = false;
        audio_out_avfoundation.set_pause(ao, false);
        sleep_ms(150);

        // A stop (a seek) empties the renderer; the start after it is new.
        audio_out_avfoundation.reset(ao);
        s = look(ao);
        CHECK(!s.p.pcm_running && !s.p.pcm_held && s.count == 0 && s.rate == 0, "a stop stops the clock and empties the sink");
        int64_t stopped_at = s.time;
        audio_out_avfoundation.start(ao);
        s = fed(ao);
        CHECK(first_at(s, stopped_at) && s.p.pcm_sched_time == stopped_at && s.contiguous,
              "the start after it stamps its first sound at the time the clock starts with");

        // EOF: what was read plays on. More to play before it has: a start
        // without a stop, which follows the rest and leaves the running
        // clock alone.
        sleep_ms(200);
        core_eof = true;
        for (int n = 0; n < 100 && !tails; n++)
            sleep_ms(10);
        struct seen tail = look(ao);
        CHECK(tails == 1 && tail.p.pcm_eof && tail.end > tail.time, "EOF leaves the rest playing");
        core_empty = false;
        anchors_then = anchors;
        audio_out_avfoundation.start(ao);
        s = look(ao);
        CHECK(s.p.pcm_running && !s.p.pcm_sched_at && s.rate == 1 && s.time >= tail.time && anchors == anchors_then,
              "a start during it leaves the running clock alone");
        sleep_ms(200);
        s = look(ao);
        CHECK(s.contiguous && s.end > tail.end, "and what comes follows the rest");

        audio_out_avfoundation.uninit(ao);
        free(p);
        free(ao);

        // --ao-avfoundation-start-ahead=0: the clock runs at once, as before.
        struct ao *plain = open_ao(0);
        CHECK(plain, "a PCM output opens with --ao-avfoundation-start-ahead=0");
        if (plain) {
            core_empty = false;
            s0 = look(plain);
            audio_out_avfoundation.start(plain);
            s = look(plain);
            CHECK(s.p.pcm_running && !s.p.pcm_sched_at && s.rate == 1, "which starts the clock at once");
            sleep_ms(150);
            s = look(plain);
            // (Its first sound is due at once, so a late feed leaves a gap.)
            CHECK(s.time - s0.time > MS(50) && s.count > 0, "and it runs");
            audio_out_avfoundation.uninit(plain);
            free(plain->priv);
            free(plain);
        }
        CHECK(reloads == 0, "nothing asked for a reload");
    }
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
