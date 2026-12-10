// Behavioral test for ao_avfoundation's PCM sink: how it asks the renderer
// for data, the end of a stream, the channel layouts and what reaches a
// closed output
// (patches/mpv/pool/0366-avfoundation-ask-the-renderer-only-while-playing.patch,
// 0367-avfoundation-the-end-of-pcm-is-when-it-was-heard.patch,
// 0368-avfoundation-standard-channel-layouts.patch,
// 0371-avfoundation-nothing-reaches-a-closed-output.patch).
// It drives the driver the way mpv's core does, against a real
// AVSampleBufferAudioRenderer and synchronizer, which only ever get silence
// at volume 0. mp_time_ns() is the host clock the synchronizer runs against.
// Run scripts/test_ao_avfoundation_pcm.sh, which builds it against the
// patched mpv source, with the address sanitizer.

#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#import <AudioToolbox/AudioToolbox.h>

#include "audio/out/ao_avfoundation.m"

// The parts of mpv the driver calls.
static _Atomic int reloads, asks, reads, tails, finishes;
static _Atomic int64_t finish_at;
// The first read that gave sound after `note_read` was set: the time the
// core was told it ends, and when that was.
static _Atomic bool note_read;
static _Atomic int64_t noted_out_ns, noted_at_ns;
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
void ao_finish_streaming(struct ao *ao)
{
    atomic_store(&finish_at, mp_time_ns());
    finishes++;
}
void ao_set_end_time_ns(struct ao *ao, int64_t out_time_ns) {}
void ao_set_sound_waits(struct ao *ao, bool waits) { abort(); }
int ao_read_data(struct ao *ao, void **data, int samples, int64_t out_time_ns,
                 bool *eof, bool pad_silence, bool blocking)
{
    *eof = false;
    asks++;
    if (core_paused || core_empty)
        return 0;
    memset(data[0], 0, samples * ao->sstride);
    reads++;
    if (atomic_exchange(&note_read, false)) {
        atomic_store(&noted_out_ns, out_time_ns);
        atomic_store(&noted_at_ns, mp_time_ns());
    }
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
    int channels = ao->channels.num;
    *asbd = (AudioStreamBasicDescription){
        .mSampleRate = ao->samplerate,
        .mFormatID = kAudioFormatLinearPCM,
        .mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
        .mBytesPerPacket = 4 * channels, .mFramesPerPacket = 1, .mBytesPerFrame = 4 * channels,
        .mChannelsPerFrame = channels, .mBitsPerChannel = 32,
    };
}
void ca_get_device_list(struct ao *ao, struct ao_device_list *list) { abort(); }
CFStringRef cfstr_from_cstr(const char *str) { abort(); }
char *cfstr_get_cstr(const CFStringRef cfstr) { return strdup("notification"); }
static _Atomic int handovers, stuck_ends;
// (0412: the notes on the sink are made, as with a verbose log.)
int mp_msg_level(struct mp_log *log) { return MSGL_V; }
void mp_msg(struct mp_log *log, int lev, const char *format, ...)
{
    // (Either line of pcm_restart(): the clock had started, or had not.)
    if (strstr(format, "queued buffers handed over"))
        handovers++;
    if (lev == MSGL_WARN && strstr(format, "taken as played"))
        stuck_ends++;
}

static int failures;
#define CHECK(cond, ...) do { \
    if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

#define MS(n) MP_TIME_MS_TO_NS(n)
#define RATE 48000
// One buffer of feed(): a tenth of a second.
#define BUFFER_NS MS(100)

static void sleep_ms(int ms) { usleep(ms * 1000); }

#define MAP(n, ...) ((struct mp_chmap)MP_CHMAP ## n(__VA_ARGS__))

static struct ao *open_ao(struct mp_chmap channels, double max_lookahead)
{
    struct ao *ao = calloc(1, sizeof(*ao));
    struct priv *p = calloc(1, sizeof(*p));
    // As ao_alloc() does, before any init().
    *p = *(const struct priv *)audio_out_avfoundation.priv_defaults;
    p->opt_max_lookahead = max_lookahead;
    ao->priv = p;
    ao->format = AF_FORMAT_FLOAT;
    ao->samplerate = RATE;
    ao->channels = channels;
    atomic_store(&ao->gain, 1.0f);
    if (audio_out_avfoundation.init(ao) < 0) {
        free(p);
        free(ao);
        return NULL;
    }
    // ao_init() sets sstride only after the driver's init().
    ao->sstride = 4 * ao->channels.num;
    float volume = 0;
    audio_out_avfoundation.control(ao, AOCONTROL_SET_VOLUME, &volume);
    core_paused = core_empty = core_eof = false;
    return ao;
}

static void close_ao(struct ao *ao)
{
    audio_out_avfoundation.uninit(ao);
    // As ao_uninit() does right after: whatever still used them is seen by
    // the address sanitizer.
    free(ao->priv);
    free(ao);
}

// The sink as its queue sees it: its state, the synchronizer's time and rate,
// the clock the driver goes by, and the buffers it holds: whether they
// follow one another without a gap or an overlap, from which time to which,
// and where the first one after `after` starts.
struct seen {
    struct priv p;
    int64_t time, clock, mp;
    float rate;
    int count;
    int64_t first, end, next;
    bool contiguous, ready;
};

static struct seen look_after(struct ao *ao, int64_t after)
{
    struct priv *p = ao->priv;
    __block struct seen s = {0};
    dispatch_sync(p->queue, ^{
        s.mp = mp_time_ns();
        s.clock = pcm_clock_ns(p);
        s.time = CMTimeGetNanoseconds([p->synchronizer currentTime]);
        s.rate = p->synchronizer.rate;
        s.ready = p->renderer.readyForMoreMediaData;
        memcpy(&s.p, p, sizeof(s.p));
        s.count = (int)p->pcm_queued.count;
        s.contiguous = true;
        s.next = -1;
        for (int n = 0; n < s.count; n++) {
            CMSampleBufferRef b = (CMSampleBufferRef)p->pcm_queued[n];
            int64_t start = CMTimeGetNanoseconds(CMSampleBufferGetPresentationTimeStamp(b));
            int64_t length = CMTimeGetNanoseconds(CMTimeMake(CMSampleBufferGetNumSamples(b), RATE));
            if (!n)
                s.first = start;
            else if (start != s.end)
                s.contiguous = false;
            if (s.next < 0 && start >= after)
                s.next = start;
            s.end = start + length;
        }
    });
    return s;
}

static struct seen look(struct ao *ao) { return look_after(ao, 0); }

// Until the sink holds `ms` of sound, or 2 s.
static struct seen filled(struct ao *ao, int ms)
{
    struct seen s = look(ao);
    for (int n = 0; n < 400 && s.p.end_time_av - s.clock < MS(ms); n++) {
        sleep_ms(5);
        s = look(ao);
    }
    return s;
}

// --- 0368: the layouts.

// The label Apple's layout has for a speaker of one of the sink's layouts.
static AudioChannelLabel label_for(const struct mp_chmap *map, int speaker)
{
    bool sides = avf_has_speaker(map, MP_SPEAKER_ID_SL);
    switch (speaker) {
    case MP_SPEAKER_ID_FL:  return kAudioChannelLabel_Left;
    case MP_SPEAKER_ID_FR:  return kAudioChannelLabel_Right;
    case MP_SPEAKER_ID_FC:  return map->num == 1 ? kAudioChannelLabel_Mono : kAudioChannelLabel_Center;
    case MP_SPEAKER_ID_LFE: return kAudioChannelLabel_LFEScreen;
    case MP_SPEAKER_ID_SL:  return kAudioChannelLabel_LeftSurround;
    case MP_SPEAKER_ID_SR:  return kAudioChannelLabel_RightSurround;
    case MP_SPEAKER_ID_BL:  return sides ? kAudioChannelLabel_RearSurroundLeft : kAudioChannelLabel_LeftSurround;
    case MP_SPEAKER_ID_BR:  return sides ? kAudioChannelLabel_RearSurroundRight : kAudioChannelLabel_RightSurround;
    case MP_SPEAKER_ID_BC:  return kAudioChannelLabel_CenterSurround;
    }
    return kAudioChannelLabel_Unknown;
}

static bool same_map(struct mp_chmap a, struct mp_chmap b)
{
    return a.num == b.num && !memcmp(a.speaker, b.speaker, a.num);
}

// avf_pick_layout() of `in`: the map the core is asked for, and the tag.
static bool picks(struct mp_chmap in, struct mp_chmap out, AudioChannelLayoutTag tag)
{
    struct mp_chmap map = in;
    AudioChannelLayoutTag got = avf_pick_layout(&map);
    return got == tag && same_map(map, out);
}

static void test_layouts(void)
{
    // Every layout the sink has: Apple's own description of its tag has the
    // channels where mpv has the speakers, and none of them is a "surround
    // direct" one, or without a label.
    for (int n = 0; n < MP_ARRAY_SIZE(avf_layouts); n++) {
        const struct avf_layout *l = &avf_layouts[n];
        UInt32 size = 0;
        AudioFormatGetPropertyInfo(kAudioFormatProperty_ChannelLayoutForTag, sizeof(l->tag), &l->tag, &size);
        AudioChannelLayout *apple = calloc(1, size + sizeof(*apple));
        OSStatus err = AudioFormatGetProperty(kAudioFormatProperty_ChannelLayoutForTag, sizeof(l->tag),
                                              &l->tag, &size, apple);
        CHECK(err == noErr && apple->mNumberChannelDescriptions == l->map.num &&
              AudioChannelLayoutTag_GetNumberOfChannels(l->tag) == l->map.num,
              "layout %d: Apple knows the tag, with %d channels (%d, error %d)", n, l->map.num,
              (int)apple->mNumberChannelDescriptions, (int)err);
        for (int c = 0; err == noErr && c < l->map.num && c < apple->mNumberChannelDescriptions; c++) {
            AudioChannelLabel label = apple->mChannelDescriptions[c].mChannelLabel;
            CHECK(label == label_for(&l->map, l->map.speaker[c]) && label != kAudioChannelLabel_Unknown,
                  "layout %d channel %d: label %d where mpv has speaker %d", n, c, (int)label, l->map.speaker[c]);
            CHECK(label != kAudioChannelLabel_LeftSurroundDirect && label != kAudioChannelLabel_RightSurroundDirect,
                  "layout %d channel %d is a surround direct one", n, c);
        }
        free(apple);
        // And it is its own choice.
        CHECK(picks(l->map, l->map, l->tag), "layout %d is given as it is", n);
    }

    // What films have: 5.1(side) (Dolby Digital, DTS, TrueHD) stays as it
    // is, so the core changes nothing, and is 5.1 to Apple.
    CHECK(picks(MAP(6, FL, FR, FC, LFE, SL, SR), MAP(6, FL, FR, FC, LFE, SL, SR), kAudioChannelLayoutTag_MPEG_5_1_A),
          "5.1(side) is given as it is, as 5.1");
    CHECK(picks(MAP(5, FL, FR, FC, SL, SR), MAP(5, FL, FR, FC, SL, SR), kAudioChannelLayoutTag_MPEG_5_0_A),
          "5.0(side) as 5.0");
    CHECK(picks(MAP(4, FL, FR, SL, SR), MAP(4, FL, FR, SL, SR), kAudioChannelLayoutTag_Quadraphonic),
          "quad(side) as quad");
    // 7.1 and 6.1 in Apple's order (the core reorders): the sides are its
    // surrounds, the backs its rear surrounds.
    CHECK(picks(MAP(8, FL, FR, FC, LFE, BL, BR, SL, SR), MAP(8, FL, FR, FC, LFE, SL, SR, BL, BR),
                kAudioChannelLayoutTag_MPEG_7_1_C), "7.1 with the sides before the backs");
    CHECK(picks(MAP(7, FL, FR, FC, LFE, BC, SL, SR), MAP(7, FL, FR, FC, LFE, SL, SR, BC),
                kAudioChannelLayoutTag_MPEG_6_1_A), "6.1 with the back centre last");
    CHECK(picks(MAP(7, FL, FR, FC, LFE, BL, BR, BC), MAP(7, FL, FR, FC, LFE, BL, BR, BC),
                kAudioChannelLayoutTag_MPEG_6_1_A), "6.1(back) as it is");
    CHECK(picks((struct mp_chmap)MP_CHMAP_INIT_MONO, (struct mp_chmap)MP_CHMAP_INIT_MONO, kAudioChannelLayoutTag_Mono),
          "mono");
    CHECK(picks(MAP(2, FL, FR), MAP(2, FL, FR), kAudioChannelLayoutTag_Stereo), "stereo");
    // Layouts Apple has no such tag for: the most of their speakers one of
    // the sink's has, which the core mixes the others into.
    CHECK(picks(MAP(12, FL, FR, FC, LFE, BL, BR, SL, SR, TFL, TFR, TBL, TBR),
                MAP(8, FL, FR, FC, LFE, SL, SR, BL, BR), kAudioChannelLayoutTag_MPEG_7_1_C), "7.1.4 as 7.1");
    CHECK(picks(MAP(8, FL, FR, FC, LFE, SL, SR, TFL, TFR), MAP(6, FL, FR, FC, LFE, SL, SR),
                kAudioChannelLayoutTag_MPEG_5_1_A), "5.1.2 as 5.1(side)");
    CHECK(picks(MAP(8, FL, FR, FC, LFE, BL, BR, FLC, FRC), MAP(6, FL, FR, FC, LFE, BL, BR),
                kAudioChannelLayoutTag_MPEG_5_1_A), "7.1(wide) as 5.1");
    CHECK(picks(MAP(8, FL, FR, FC, LFE, BL, BR, SDL, SDR), MAP(6, FL, FR, FC, LFE, BL, BR),
                kAudioChannelLayoutTag_MPEG_5_1_A), "7.1(rear) as 5.1");
    CHECK(picks(MAP(3, FL, FR, BC), MAP(2, FL, FR), kAudioChannelLayoutTag_Stereo), "3.0(back) as stereo");
    CHECK(picks(MAP(6, NA, NA, NA, NA, NA, NA), MAP(2, FL, FR), kAudioChannelLayoutTag_Stereo),
          "speakers nobody knows as stereo");

    // The renderer takes them and plays: a 5.1(side) and a 7.1 stream.
    struct { struct mp_chmap in, out; AudioChannelLayoutTag tag; } streams[] = {
        {MAP(6, FL, FR, FC, LFE, SL, SR), MAP(6, FL, FR, FC, LFE, SL, SR), kAudioChannelLayoutTag_MPEG_5_1_A},
        {MAP(8, FL, FR, FC, LFE, BL, BR, SL, SR), MAP(8, FL, FR, FC, LFE, SL, SR, BL, BR),
         kAudioChannelLayoutTag_MPEG_7_1_C},
    };
    for (int n = 0; n < MP_ARRAY_SIZE(streams); n++) {
        struct ao *ao = open_ao(streams[n].in, 0);
        CHECK(ao, "a %d channel output opens", streams[n].in.num);
        if (!ao)
            continue;
        struct priv *p = ao->priv;
        CHECK(same_map(ao->channels, streams[n].out), "and asks the core for the layout it gives the renderer");
        size_t size = 0;
        const AudioChannelLayout *given = CMAudioFormatDescriptionGetChannelLayout(p->format_description, &size);
        CHECK(given && given->mChannelLayoutTag == streams[n].tag && given->mNumberChannelDescriptions == 0,
              "which is the standard tag, without descriptions of its own");
        audio_out_avfoundation.start(ao);
        struct seen s = filled(ao, 500);
        sleep_ms(300);
        struct seen later = look(ao);
        CHECK(s.count > 0 && later.time > s.time && later.contiguous, "the renderer takes it and the clock runs");
        CHECK(p->renderer.status != AVQueuedSampleBufferRenderingStatusFailed && !p->renderer.error,
              "and the renderer has not failed");
        close_ao(ao);
    }
}

// --- 0366: asking the renderer for data.

static void test_feed(double max_lookahead)
{
    const char *which = max_lookahead > 0 ? "bounded (macOS)" : "unbounded (tvOS, iOS)";
    struct ao *ao = open_ao(MAP(2, FL, FR), max_lookahead);
    CHECK(ao, "%s: a PCM output opens", which);
    if (!ao)
        return;
    struct priv *p = ao->priv;
    int64_t ahead = p->opt_start_ahead * 1e9;
    // What the sink holds once it has enough: the renderer's own depth, or
    // the bound.
    int deep = max_lookahead > 0 ? 300 : 1000;

    // A start: the renderer is given buffers until it has enough.
    audio_out_avfoundation.start(ao);
    struct seen s = filled(ao, deep);
    CHECK(s.p.end_time_av - s.clock >= MS(deep) && s.contiguous,
          "%s: the renderer is fed until it has enough (%.0f ms)", which, (s.p.end_time_av - s.clock) / 1e6);
    sleep_ms(300);

    // A pause: the core gives nothing, and nothing is asked of it. (The
    // renderer went on calling for data wherever it was not full, and with
    // nothing given called again at once, for as long as the pause lasted.)
    core_paused = true;
    audio_out_avfoundation.set_pause(ao, true);
    struct seen paused = look(ao);
    int asks_then = asks;
    sleep_ms(400);
    s = look(ao);
    CHECK(asks == asks_then, "%s: nothing is read through a pause (%d reads; the renderer %s for more)", which,
          asks - asks_then, s.ready ? "was ready" : "was not ready");
    CHECK(s.count == paused.count && s.p.end_time_av == paused.p.end_time_av && s.rate == 0,
          "%s: and what the sink holds stays", which);

    // The resume: the renderer is asked again, and what comes follows what
    // it held, with no gap.
    core_paused = false;
    int reads_then = reads;
    audio_out_avfoundation.set_pause(ao, false);
    sleep_ms(500);
    s = look(ao);
    CHECK(reads > reads_then && s.p.end_time_av > paused.p.end_time_av,
          "%s: after the resume the sink is fed again (%d buffers)", which, reads - reads_then);
    CHECK(s.contiguous && s.p.pcm_gaps == 0 && s.p.end_time_av - s.clock >= MS(deep - 150),
          "%s: without a gap, to its depth (%.0f ms, %d gaps)", which,
          (s.p.end_time_av - s.clock) / 1e6, s.p.pcm_gaps);

    // A pause the driver has not been told of yet, and an underrun: the core
    // has nothing, the renderer is ready. It is asked every 10 ms, not
    // without a break.
    s = filled(ao, deep);
    int64_t end_before = s.p.end_time_av;
    core_empty = true;
    sleep_ms(50);
    asks_then = asks;
    // (Longer than the sink holds sound for: it runs dry.)
    sleep_ms(2600);
    int polled = asks - asks_then;
    CHECK(polled >= 20 && polled <= 2600 / 10 + 60,
          "%s: with nothing to give the core is asked every 10 ms (%d times in 2.6 s)", which, polled);
    s = look(ao);
    CHECK(s.clock > end_before && s.rate == 1, "%s: the sink ran dry (%.0f ms ago)", which,
          (s.clock - end_before) / 1e6);
    // Sound again: it is due as far ahead as the clock is started at a
    // start, not at once (where its head was late for the output), and the
    // core is told when it plays.
    note_read = true;
    struct seen dry = look(ao);
    core_empty = false;
    for (int n = 0; n < 200 && note_read; n++)
        sleep_ms(5);
    s = look_after(ao, end_before);
    int64_t stamped_ahead = s.next - (dry.clock + (noted_at_ns - dry.mp));
    CHECK(!note_read && s.next >= 0, "%s: sound comes again", which);
    CHECK(llabs(stamped_ahead - ahead) < MS(3),
          "%s: stamped %.0f ms ahead of the clock (%.1f ms)", which, ahead / 1e6, stamped_ahead / 1e6);
    CHECK(llabs((noted_out_ns - noted_at_ns) - (ahead + BUFFER_NS)) < MS(3),
          "%s: and the core is told it ends that much and its length later (%.1f ms)", which,
          (noted_out_ns - noted_at_ns) / 1e6);
    sleep_ms(300);
    s = look_after(ao, end_before);
    CHECK(s.p.pcm_gaps == 1, "%s: one gap is counted for it (%d)", which, s.p.pcm_gaps);
    // The same with the clock started at once (--ao-avfoundation-start-ahead=0).
    CHECK(reloads == 0, "%s: nothing asked for a reload", which);
    close_ao(ao);
}

// --- 0367: the end of the stream.

// Play a moment, then let the core's queue end; the sink as it is then.
static struct seen play_to_eof(struct ao *ao)
{
    int tails_then = tails;
    core_empty = false;
    audio_out_avfoundation.start(ao);
    filled(ao, 800);
    sleep_ms(200);
    core_eof = true;
    for (int n = 0; n < 200 && tails == tails_then; n++)
        sleep_ms(5);
    return look(ao);
}

static void test_end(void)
{
    struct ao *ao = open_ao(MAP(2, FL, FR), 0);
    CHECK(ao, "a PCM output opens");
    if (!ao)
        return;
    CHECK(ao->ends_when_heard, "the sink says itself when the end was heard");

    // EOF is read about 2 s before it is heard. The core is told at the
    // time the clock gets there.
    int finishes_then = finishes;
    struct seen tail = play_to_eof(ao);
    CHECK(tail.p.pcm_eof && tail.end - tail.clock > MS(500) && finishes == finishes_then,
          "EOF is read with sound still to play (%.0f ms) and is not the end", (tail.end - tail.clock) / 1e6);
    int64_t due = tail.mp + (tail.end - tail.clock);
    for (int n = 0; n < 800 && finishes == finishes_then; n++)
        sleep_ms(5);
    struct seen s = look(ao);
    CHECK(finishes == finishes_then + 1, "the end is told");
    CHECK(finish_at >= due - MS(2) && finish_at < due + MS(100) && s.time >= tail.end,
          "when the clock has reached it (%.1f ms after)", (finish_at - due) / 1e6);
    sleep_ms(300);
    CHECK(finishes == finishes_then + 1, "once");
    audio_out_avfoundation.reset(ao);

    // A pause in between stops it with the clock, and the resume (the clock
    // starts some way ahead) goes on to the end.
    finishes_then = finishes;
    tail = play_to_eof(ao);
    sleep_ms(200);
    audio_out_avfoundation.set_pause(ao, true);
    struct seen paused = look(ao);
    CHECK(paused.rate == 0 && paused.end - paused.clock > MS(300), "a pause after EOF stops the rest");
    sleep_ms(paused.end - paused.clock > MS(2000) ? 2500 : 2200);
    CHECK(finishes == finishes_then, "the end is not told while paused, however long");
    audio_out_avfoundation.set_pause(ao, false);
    s = look(ao);
    due = s.mp + (s.p.end_time_av - s.clock);
    CHECK(s.p.end_time_av - s.clock >= paused.end - paused.clock, "the resume plays all of the rest");
    for (int n = 0; n < 800 && finishes == finishes_then; n++)
        sleep_ms(5);
    s = look(ao);
    CHECK(finishes == finishes_then + 1 && finish_at >= due - MS(2) && finish_at < due + MS(100) &&
          s.time >= paused.end,
          "and the end is told when it was played (%.1f ms after)", (finish_at - due) / 1e6);
    audio_out_avfoundation.reset(ao);

    // More sound before the end (the next song, through the same output):
    // it follows the rest, and no end is told.
    finishes_then = finishes;
    tail = play_to_eof(ao);
    core_empty = false;
    audio_out_avfoundation.start(ao);
    for (int n = 0; n < 500; n++) {
        s = look(ao);
        if (s.time > tail.end + MS(300))
            break;
        sleep_ms(5);
    }
    CHECK(s.time > tail.end && finishes == finishes_then && s.contiguous && s.p.pcm_gaps == 0 &&
          s.p.end_time_av > tail.end,
          "sound that comes before the end follows it, and no end is told");
    audio_out_avfoundation.reset(ao);

    // A stop before the end (a seek): no end is told either.
    finishes_then = finishes;
    tail = play_to_eof(ao);
    audio_out_avfoundation.reset(ao);
    sleep_ms((int)((tail.end - tail.clock) / 1000000) + 300);
    CHECK(finishes == finishes_then, "a stop before the end tells none");
    CHECK(stuck_ends == 0, "no end so far was one of a clock that stood");

    // The clock stops under the driver after EOF (the system stopped the
    // synchronizer; the driver still has it started): the end is told once
    // it has stood for PCM_END_STUCK_NS, not never, and with a warning.
    finishes_then = finishes;
    tail = play_to_eof(ao);
    struct priv *p = ao->priv;
    __block int64_t stood_at = 0;
    dispatch_sync(p->queue, ^{
        [p->synchronizer setRate:0];
        stood_at = mp_time_ns();
    });
    s = look(ao);
    CHECK(s.p.pcm_running && s.rate == 0 && s.p.end_time_av - s.clock > MS(500) &&
          finishes == finishes_then,
          "the clock stands short of the end (%.0f ms)", (s.p.end_time_av - s.clock) / 1e6);
    sleep_ms((int)(PCM_END_STUCK_NS / 1000000) - 300);
    CHECK(finishes == finishes_then, "a clock that stands is given time");
    for (int n = 0; n < 1200 && finishes == finishes_then; n++)
        sleep_ms(5);
    CHECK(finishes == finishes_then + 1 && stuck_ends == 1,
          "a clock that stands for good is the end all the same (%d ends, %d warnings)",
          finishes - finishes_then, stuck_ends);
    CHECK(finish_at - stood_at >= PCM_END_STUCK_NS - MS(300) &&
          finish_at - stood_at < PCM_END_STUCK_NS + MS(3500),
          "told %.1f s after it stopped", (finish_at - stood_at) / 1e9);
    sleep_ms(300);
    CHECK(finishes == finishes_then + 1, "once");
    audio_out_avfoundation.reset(ao);

    // A clock that stood for a while and goes on is not: the end is told
    // when it was played.
    finishes_then = finishes;
    tail = play_to_eof(ao);
    dispatch_sync(p->queue, ^{ [p->synchronizer setRate:0]; });
    sleep_ms(1200);
    dispatch_sync(p->queue, ^{ [p->synchronizer setRate:1]; });
    s = look(ao);
    CHECK(finishes == finishes_then && s.p.end_time_av > s.clock, "a clock that stood for a moment is not the end");
    due = s.mp + (s.p.end_time_av - s.clock);
    for (int n = 0; n < 1200 && finishes == finishes_then; n++)
        sleep_ms(5);
    // (Set going again behind the driver, the clock is not where it was
    // read at once: the time is only near.)
    CHECK(finishes == finishes_then + 1 && stuck_ends == 1 && finish_at >= due - MS(150) &&
          finish_at < due + MS(1100),
          "and the end is told when the rest was played (%.1f ms after)", (finish_at - due) / 1e6);
    audio_out_avfoundation.reset(ao);
    CHECK(reloads == 0, "nothing asked for a reload");
    close_ao(ao);
}

// --- 0371: what reaches a closed output.

static pthread_mutex_t current_lock = PTHREAD_MUTEX_INITIALIZER;
static AVObserver *current;
static _Atomic bool posting;
static _Atomic int posted;

static void *post(void *unused)
{
    @autoreleasepool {
        NSNotification *note = [NSNotification
            notificationWithName:AVSampleBufferAudioRendererWasFlushedAutomaticallyNotification object:nil];
        while (posting) {
            pthread_mutex_lock(&current_lock);
            AVObserver *o = [current retain];
            pthread_mutex_unlock(&current_lock);
            if (o) {
                [o handleRestartNotification:note];
                [o release];
                posted++;
            }
            // Many a millisecond, but no more than the queue gets through.
            usleep(100);
        }
    }
    return NULL;
}

static void test_close(void)
{
    // A notification that is delivered after the output was closed and
    // freed, through the observer and through the notification center.
    struct ao *ao = open_ao(MAP(2, FL, FR), 0);
    CHECK(ao, "a PCM output opens");
    if (!ao)
        return;
    struct priv *p = ao->priv;
    AVObserver *observer = [p->observer retain];
    AVSampleBufferAudioRenderer *renderer = [p->renderer retain];
    dispatch_queue_t queue = p->queue;
    dispatch_retain(queue);
    audio_out_avfoundation.start(ao);
    filled(ao, 500);
    [observer handleRestartNotification:[NSNotification
        notificationWithName:AVSampleBufferAudioRendererWasFlushedAutomaticallyNotification object:renderer]];
    look(ao);
    CHECK(handovers == 1, "an open output takes a notification (%d)", (int)handovers);
    close_ao(ao);
    [[NSNotificationCenter defaultCenter]
        postNotificationName:AVSampleBufferAudioRendererWasFlushedAutomaticallyNotification object:renderer];
    [observer handleRestartNotification:[NSNotification
        notificationWithName:AVSampleBufferAudioRendererWasFlushedAutomaticallyNotification object:renderer]];
    __block struct ao *left = (struct ao *)1;
    dispatch_sync(queue, ^{ left = observer->ao; });
    CHECK(left == NULL && handovers == 1, "a closed output is not reached by one");
    CHECK(!observer->tokens[0] && !observer->tokens[1] && [observer retainCount] == 1,
          "and nothing of the system's holds its observer any more (%d)", (int)[observer retainCount]);
    [renderer release];
    [observer release];
    dispatch_release(queue);

    // Notifications that come all the time while outputs are opened, played
    // and closed, from another thread, as the system posts them.
    pthread_t thread;
    posting = true;
    pthread_create(&thread, NULL, post, NULL);
    for (int n = 0; n < 25; n++) {
        ao = open_ao(MAP(2, FL, FR), n % 2 ? 0.5 : 0);
        if (!ao)
            break;
        p = ao->priv;
        pthread_mutex_lock(&current_lock);
        current = p->observer;
        [current retain];
        pthread_mutex_unlock(&current_lock);
        audio_out_avfoundation.start(ao);
        sleep_ms(n % 5 * 4);
        // Closed and freed while they still come.
        close_ao(ao);
        sleep_ms(2);
        pthread_mutex_lock(&current_lock);
        [current release];
        current = nil;
        pthread_mutex_unlock(&current_lock);
    }
    posting = false;
    pthread_join(thread, NULL);
    CHECK(posted > 100, "notifications came all through opening and closing 25 outputs (%d)", (int)posted);
    CHECK(reloads == 0, "nothing asked for a reload");
}

int main(void)
{
    @autoreleasepool {
        test_layouts();
        test_feed(0);
        test_feed(0.5);
        test_end();
        test_close();
    }
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
