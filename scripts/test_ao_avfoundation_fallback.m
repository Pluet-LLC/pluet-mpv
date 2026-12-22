// Behavioral test for ao_avfoundation's compressed (AVPlayer) sink when the
// stream never starts
// (patches/mpv/pool/0040-ao-decode-the-playing-track-to-pcm-when-passthrough-fails.patch,
// patches/mpv/pool/0041-avfoundation-say-when-avplayer-never-asked-for-the-stream.patch),
// and of the clock anchor it keeps while the playhead is parked
// (patches/mpv/pool/0042-avfoundation-anchor-the-passthrough-clock-to-the-playhead.patch),
// and of the mid-stream stall watchdog
// (patches/mpv/pool/0302-avfoundation-supervise-the-passthrough-sink-mid-stream.patch),
// and of what follows a stream that will not play again (0408: three new
// items, then the output opened again, still compressed, with longer waits),
// and of a resume whose sound is waited for (0413), as far as a player that
// never plays shows it: the wait, its end at a pause, a stop and its limit.
// It drives the driver the way mpv does, against a real AVPlayer, in a process
// whose main thread never services the main dispatch queue. AVPlayer attaches
// an item there, so it never asks the resource loader for the stream and the
// startup supervisor has to give up. mp_time_ns() is a clock the test moves,
// so the supervisor's two 2 s deadlines pass at once, and the feed timer's
// ticks are the test's own. Run scripts/test_ao_avfoundation_fallback.sh,
// which builds it against the patched mpv source.

#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The feed timer's ticks are tick() below. Left to the real 50 ms timer, the
// driver would also run feed_avp() on its own between the test's steps, as
// soon as 50 ms after start(), and every check that counts reads or clock
// anchors across a tick would count that one too. Every timer the driver sets
// stays idle; the driver's own source is still created, resumed and cancelled.
static void idle_timer(dispatch_source_t source, dispatch_time_t start,
                       uint64_t interval, uint64_t leeway)
{
    dispatch_source_set_timer(source, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0);
}
#define dispatch_source_set_timer idle_timer

#include "audio/out/ao_avfoundation.m"

// The parts of mpv the driver calls.
static _Atomic int reloads, fallbacks, reads, streaming_stops, anchors;
static _Atomic int64_t clock_ns, end_time_ns;
int64_t mp_time_ns(void) { return atomic_load(&clock_ns); }
void ao_request_reload(struct ao *ao) { reloads++; }
void ao_request_pcm_fallback(struct ao *ao) { fallbacks++; }
void ao_stop_streaming(struct ao *ao) { streaming_stops++; }
void ao_stop_streaming_tail(struct ao *ao) { streaming_stops++; }
void ao_finish_streaming(struct ao *ao) { streaming_stops++; }
void ao_set_end_time_ns(struct ao *ao, int64_t out_time_ns)
{
    anchors++;
    atomic_store(&end_time_ns, out_time_ns);
}
// (0413: whether the sound of a resume is waited for, and how often the
// player was woken at the end of that.)
static _Atomic int sound_waits, sound_wait_ends;
void ao_set_sound_waits(struct ao *ao, bool waits)
{
    if (atomic_exchange(&sound_waits, waits) && !waits)
        sound_wait_ends++;
}
bool af_fmt_is_spdif(int format) { return format >= AF_FORMAT_S_AAC && format < AF_FORMAT_COUNT; }
int af_fmt_to_bytes(int format) { return 2; }
void *(ta_alloc_size)(void *ta_parent, size_t size) { return calloc(1, size); }
void *ta_dbg_set_loc(void *ptr, const char *name) { return ptr; }
void ta_free(void *ptr) { free(ptr); }
const m_option_type_t m_option_type_bool = {0}, m_option_type_double = {0}, m_option_type_choice = {0};
// Only the PCM path calls these, and this test opens compressed outputs only.
int af_fmt_from_planar(int format) { abort(); }
bool af_fmt_is_planar(int format) { abort(); }
void ca_fill_asbd(struct ao *ao, AudioStreamBasicDescription *asbd) { abort(); }
AudioChannelLayout *ca_get_acl(struct ao *ao, size_t *out_layout_size) { abort(); }
void ca_get_device_list(struct ao *ao, struct ao_device_list *list) { abort(); }
CFStringRef cfstr_from_cstr(const char *str) { abort(); }
char *cfstr_get_cstr(const CFStringRef cfstr) { abort(); }

// Messages at MSGL_INFO and above, kept for the checks and echoed when severe.
static struct { int lev; char text[200]; } lines[1024];
static int line_count;
static pthread_mutex_t lines_lock = PTHREAD_MUTEX_INITIALIZER;

// (0412: the notes on the sink are made, as with a verbose log.)
int mp_msg_level(struct mp_log *log) { return MSGL_V; }
void mp_msg(struct mp_log *log, int lev, const char *format, ...)
{
    if (lev > MSGL_INFO)
        return;
    char text[200];
    va_list va;
    va_start(va, format);
    vsnprintf(text, sizeof(text), format, va);
    va_end(va);
    if (lev <= MSGL_WARN)
        printf("log: %s", text);
    pthread_mutex_lock(&lines_lock);
    if (line_count < MP_ARRAY_SIZE(lines)) {
        lines[line_count].lev = lev;
        snprintf(lines[line_count].text, sizeof(lines[0].text), "%s", text);
        line_count++;
    }
    pthread_mutex_unlock(&lines_lock);
}

// Lines logged at exactly lev that contain needle; NULL counts every line at
// lev or above.
static int logged(int lev, const char *needle)
{
    int n = 0;
    pthread_mutex_lock(&lines_lock);
    for (int i = 0; i < line_count; i++) {
        n += needle ? lines[i].lev == lev && strstr(lines[i].text, needle)
                    : lines[i].lev <= lev;
    }
    pthread_mutex_unlock(&lines_lock);
    return n;
}

// ad_spdif's output: one IEC 61937 burst per (E-)AC-3 syncframe, Pa Pb Pc Pd
// and the frame as 16-bit little-endian words, zero-padded to the burst
// period, repeated for as long as the driver reads.
static uint8_t carrier[24576];
static int carrier_size, carrier_pos;

int ao_read_data(struct ao *ao, void **data, int samples, int64_t out_time_ns,
                 bool *eof, bool pad_silence, bool blocking)
{
    reads++;
    uint8_t *dst = data[0];
    for (int i = 0; i < samples * ao->sstride; i++) {
        dst[i] = carrier[carrier_pos];
        carrier_pos = (carrier_pos + 1) % carrier_size;
    }
    *eof = false;
    return samples;
}

static void load_carrier(int format)
{
    // 384-byte (96 kb/s) 48 kHz 2/0 syncframes of 1536 samples. Only the
    // headers carry anything; AVPlayer never asks for the silence after them.
    // E-AC-3: independent substream 0, frmsiz 191, fscod 0, 6 blocks,
    // acmod 2, bsid 16, dialnorm 31.
    static const uint8_t eac3[] = {0x0b, 0x77, 0x00, 0xbf, 0x34, 0x87, 0xc0};
    // AC-3: crc1, fscod 0 with frmsizecod 12, bsid 8, acmod 2.
    static const uint8_t ac3[] = {0x0b, 0x77, 0x00, 0x00, 0x0c, 0x40, 0x40};
    bool is_eac3 = format == AF_FORMAT_S_EAC3;
    uint8_t frame[384] = {0};
    memcpy(frame, is_eac3 ? eac3 : ac3, sizeof(eac3));
    // Pd counts bytes for E-AC-3 and bits for AC-3.
    int pd = is_eac3 ? sizeof(frame) : sizeof(frame) * 8;
    uint8_t header[IEC61937_HEADER_SIZE] = {
        0x72, 0xf8, 0x1f, 0x4e, is_eac3 ? IEC61937_EAC3 : IEC61937_AC3, 0, pd & 0xff, pd >> 8,
    };
    memset(carrier, 0, sizeof(carrier));
    memcpy(carrier, header, sizeof(header));
    for (int i = 0; i < sizeof(frame); i += 2) {
        carrier[sizeof(header) + i] = frame[i + 1];
        carrier[sizeof(header) + i + 1] = frame[i];
    }
    // A burst period is 4 bytes per frame of 1536 samples, at 4x for E-AC-3.
    carrier_size = is_eac3 ? 24576 : 6144;
    carrier_pos = 0;
}

static int failures;
#define CHECK(cond, ...) do { \
    if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

#define GRACE AVP_START_GRACE_NS
#define UNASKED "AVPlayer has made no resource requests"
#define SSTRIDE 4

static void set_clock(int64_t ns) { atomic_store(&clock_ns, ns); }

// A compressed output as ad_spdif sets it up: 16-bit stereo IEC 61937 at
// 192 kHz for E-AC-3, 48 kHz for AC-3. Returns NULL when init() refuses.
static struct ao *open_ao(int format)
{
    struct ao *ao = calloc(1, sizeof(*ao));
    struct priv *p = calloc(1, sizeof(*p));
    // As ao_alloc() does, before any init().
    *p = *(const struct priv *)audio_out_avfoundation.priv_defaults;
    ao->priv = p;
    ao->format = format;
    ao->samplerate = format == AF_FORMAT_S_EAC3 ? 192000 : 48000;
    ao->channels.num = 2;
    atomic_store(&ao->gain, 1.0f);
    load_carrier(format);
    if (audio_out_avfoundation.init(ao) < 0) {
        free(p);
        free(ao);
        return NULL;
    }
    // ao_init() sets sstride only after the driver's init().
    ao->sstride = SSTRIDE;
    return ao;
}

// What ao_uninit() does after uninit(): talloc_free(ao) with its children.
static void free_ao(struct ao *ao)
{
    struct priv *p = ao->priv;
    free(p->stash);
    free(p->es_buf);
    free(p);
    free(ao);
}

// The driver's state, read on its queue; with feed, after what the feed
// timer does on each of its 50 ms ticks.
static struct priv on_queue(struct ao *ao, bool feed)
{
    struct priv *p = ao->priv;
    __block struct priv seen;
    dispatch_sync(p->queue, ^{
        if (feed)
            feed_avp(ao);
        memcpy(&seen, p, sizeof(seen));
    });
    return seen;
}

static struct priv tick(struct ao *ao) { return on_queue(ao, true); }

// Feed until the stream holds its startup lead. The playhead never moves, so
// the feed stops there and the startup deadline no longer moves.
static struct priv prime(struct ao *ao)
{
    struct priv s = tick(ao);
    for (int n = 0; n < 20 && s.es_pts < AVP_START_LEAD_NS(&s); n++)
        s = tick(ao);
    return s;
}

// An item that was made for a stream that played (or by an output opened
// again for one) and does not start: its rate is set, its first deadline
// seeks to the start, its second gives it up (avp_recover()). Returns whether
// it went that way.
static bool retry_step(struct ao *ao, int64_t *t, int64_t grace)
{
    int warned = logged(MSGL_WARN, "the new item did not start");
    set_clock(*t);
    struct priv s = tick(ao);
    bool ok = s.avp_rate_applied && s.avp_rebuilt && s.avp_start_deadline == *t + grace;
    set_clock(*t += grace);
    s = tick(ao);
    ok &= s.avp_start_seeked && s.avp_start_deadline == *t + grace;
    set_clock(*t += grace);
    tick(ao);
    return ok && logged(MSGL_WARN, "the new item did not start") == warned + 1;
}

// A stream's first item has just been given up: the new items made for it
// (avp_retry_first()), none of which starts either. Returns whether each was
// made without PCM being asked for, up to the last one's second deadline.
static bool first_steps(struct ao *ao, int64_t *t, int64_t grace)
{
    int fallbacks_then = fallbacks, reloads_then = reloads;
    bool ok = true;
    for (int n = 1; n <= AVP_RETRY_ITEMS; n++) {
        struct priv s = tick(ao);
        ok &= s.avp_retry.items == n && s.avp_rebuilds == n && !s.avp_rebuilt && s.avp_rate_applied &&
              s.avp_start_deadline == *t + grace;
        set_clock(*t += grace);
        s = tick(ao);
        ok &= s.avp_start_seeked && s.avp_start_deadline == *t + grace;
        ok &= fallbacks == fallbacks_then && reloads == reloads_then;
        set_clock(*t += grace);
        if (n < AVP_RETRY_ITEMS)
            tick(ao);
    }
    return ok;
}

static void *run(void *unused)
{
    @autoreleasepool {
        const int64_t t0 = MP_TIME_S_TO_NS(1000);
        set_clock(t0);
        // No AVAssetResourceLoadingRequest can be made outside AVFoundation.
        // The loader takes a missing one as a request without data, which it
        // finishes at once.
        AVAssetResourceLoadingRequest *no_request = nil;

        // E-AC-3 opens on the AVPlayer path and primes its startup lead.
        struct ao *ao = open_ao(AF_FORMAT_S_EAC3);
        CHECK(ao, "E-AC-3 opens");
        if (!ao)
            return NULL;
        struct priv *p = ao->priv;
        CHECK(p->spdif && p->player, "on the AVPlayer path");
        audio_out_avfoundation.start(ao);
        struct priv s = prime(ao);
        CHECK(s.es_pts >= AVP_START_LEAD_NS(&s), "the stream primes its startup lead (%.3f s)", s.es_pts / 1e9);
        CHECK(s.avp_rate_applied && reads > 0, "and the rate is applied");
        CHECK(!s.avp_loader_asked, "AVPlayer never asks for the stream while nothing services the main queue");
        CHECK(logged(MSGL_WARN, NULL) == 0, "priming warns about nothing");

        // 0042: a tick that reads nothing still anchors the clock, against
        // the playhead AVPlayer has not moved: the clock stands at the start
        // and the pulled stream is all still to play.
        int reads_primed = reads, anchors_primed = anchors;
        set_clock(t0 + GRACE / 2);
        s = tick(ao);
        int64_t written = CMTimeGetNanoseconds(CMTimeMake(s.pulled_samples, ao->samplerate)) - s.es_dropped_ns;
        CHECK(reads == reads_primed && anchors == anchors_primed + 1, "a tick that reads nothing anchors the clock");
        CHECK(written > 0 && end_time_ns == t0 + GRACE / 2 + written,
              "to the end of the pulled stream against the parked playhead (%.3f s of %.3f s ahead)",
              (end_time_ns - (t0 + GRACE / 2)) / 1e9, written / 1e9);

        // The first deadline: a warning, a seek to the start, and (0041) why.
        set_clock(t0 + GRACE - 1);
        tick(ao);
        CHECK(logged(MSGL_WARN, "playback did not engage") == 0, "no warning before the first deadline");
        set_clock(t0 + GRACE);
        s = tick(ao);
        CHECK(logged(MSGL_WARN, "playback did not engage") == 1 && s.avp_start_seeked,
              "the first deadline warns and seeks to the start");
        CHECK(logged(MSGL_WARN, UNASKED) == 1, "and says AVPlayer made no resource requests");
        CHECK(fallbacks == 0 && reloads == 0, "without falling back yet");

        // The second deadline: one PCM fallback for this track, no reload.
        set_clock(t0 + 2 * GRACE - 1);
        tick(ao);
        CHECK(fallbacks == 0 && logged(MSGL_ERR, NULL) == 0, "nothing fails before the second deadline");
        int64_t tg = t0 + 2 * GRACE;
        set_clock(tg);
        tick(ao);
        CHECK(fallbacks == 0 && reloads == 0 && logged(MSGL_WARN, "the stream did not start") == 1,
              "the second deadline makes a new item, not PCM");
        CHECK(first_steps(ao, &tg, GRACE), "three new items, each with the time to start and none for PCM");
        s = tick(ao);
        CHECK(logged(MSGL_ERR, "did not start; falling back to PCM") == 1, "the last one's second deadline gives up");
        CHECK(logged(MSGL_ERR, UNASKED) == 1, "saying again that AVPlayer made no resource requests");
        CHECK(fallbacks == 1 && reloads == 0,
              "and requests one PCM fallback (%d), not an output reload (%d)", fallbacks, reloads);
        CHECK(s.spdif_reload_requested && p->player.rate == 0, "the player stops");

        // Nothing after the request feeds or asks again: ticks, a pause and
        // resume, a seek (reset, then start).
        int reads_then = reads, anchors_then = anchors;
        for (int n = 1; n <= 3; n++) {
            set_clock(tg + n * GRACE);
            tick(ao);
        }
        audio_out_avfoundation.set_pause(ao, true);
        audio_out_avfoundation.set_pause(ao, false);
        set_clock(tg + 4 * GRACE);
        tick(ao);
        audio_out_avfoundation.reset(ao);
        audio_out_avfoundation.start(ao);
        for (int n = 7; n <= 9; n++) {
            set_clock(tg + (n - 2) * GRACE);
            tick(ao);
        }
        CHECK(fallbacks == 1 && reloads == 0,
              "ticks, pause, reset and start request nothing more (%d fallbacks, %d reloads)", fallbacks, reloads);
        CHECK(reads == reads_then && anchors == anchors_then, "nor read any more audio or anchor the clock");
        CHECK(logged(MSGL_ERR, "did not start") == 1, "nor give up again");

        // uninit() after the fallback stops everything that could call back.
        dispatch_source_t timer = p->avp_timer;
        dispatch_retain(timer);
        AVPLoader *loader = [p->loader retain];
        AVAssetResourceLoader *resource_loader = [p->asset.resourceLoader retain];
        int severe = logged(MSGL_WARN, NULL);
        audio_out_avfoundation.uninit(ao);
        CHECK(dispatch_source_testcancel(timer), "uninit cancels the feed timer");
        CHECK(![loader resourceLoader:resource_loader shouldWaitForLoadingOfRequestedResource:no_request],
              "a loader call after uninit is refused");
        CHECK(fallbacks == 1 && reloads == 0 && streaming_stops == 0 && logged(MSGL_WARN, NULL) == severe,
              "uninit is quiet and requests nothing");
        dispatch_release(timer);
        [loader release];
        [resource_loader release];
        free_ao(ao);

        // The fallback belonged to that track: a fresh output for the same
        // format opens, streams and gets its own startup supervision.
        int64_t t1 = t0 + 20 * GRACE;
        set_clock(t1);
        struct ao *again = open_ao(AF_FORMAT_S_EAC3);
        CHECK(again, "a fresh E-AC-3 output opens after the fallback");
        if (again) {
            audio_out_avfoundation.start(again);
            s = prime(again);
            CHECK(s.es_pts >= AVP_START_LEAD_NS(&s) && s.avp_rate_applied && !s.spdif_reload_requested,
                  "and primes its startup lead (%.3f s)", s.es_pts / 1e9);
            // AVPlayer's first loader call, as it comes once the main queue
            // runs: a failure after it does not blame the host.
            struct priv *q = again->priv;
            dispatch_sync(q->queue, ^{
                [q->loader resourceLoader:q->asset.resourceLoader shouldWaitForLoadingOfRequestedResource:no_request];
            });
            int unasked = logged(MSGL_WARN, UNASKED) + logged(MSGL_ERR, UNASKED);
            set_clock(t1 + GRACE);
            s = tick(again);
            CHECK(s.avp_loader_asked, "the loader was asked");
            set_clock(t1 += 2 * GRACE);
            tick(again);
            CHECK(logged(MSGL_WARN, UNASKED) + logged(MSGL_ERR, UNASKED) == unasked,
                  "no no-resource-requests line once the loader was asked");
            CHECK(first_steps(again, &t1, GRACE), "its own new items");
            tick(again);
            CHECK(fallbacks == 2 && reloads == 0,
                  "its own failure requests its own fallback (%d)", fallbacks);
            audio_out_avfoundation.uninit(again);
            free_ao(again);
        }

        // So does AC-3.
        struct ao *ac3 = open_ao(AF_FORMAT_S_AC3);
        CHECK(ac3, "a fresh AC-3 output opens after the fallback");
        if (ac3) {
            audio_out_avfoundation.start(ac3);
            s = prime(ac3);
            CHECK(s.es_pts >= AVP_START_LEAD_NS(&s) && s.avp_rate_applied && !s.spdif_reload_requested,
                  "and primes its startup lead (%.3f s)", s.es_pts / 1e9);
            audio_out_avfoundation.uninit(ac3);
            free_ao(ac3);
        }
        CHECK(fallbacks == 2 && reloads == 0, "opening outputs requests nothing");

        // 0302: the mid-stream stall watchdog. AVPlayer never plays here, so
        // a sink whose startup supervisor is marked done stands in for one
        // whose playhead moved and then stopped, with its stream ahead.
        int64_t t2 = t1 + 20 * GRACE;
        set_clock(t2);
        struct ao *stall = open_ao(AF_FORMAT_S_EAC3);
        CHECK(stall, "an E-AC-3 output opens for the stall watchdog");
        if (stall) {
            struct priv *q = stall->priv;
            const int64_t timeout = q->avp_stall.timeout_ns;
            CHECK(timeout == MP_TIME_S_TO_NS(4), "the watchdog defaults to 4 s (%.3f)", timeout / 1e9);
            audio_out_avfoundation.start(stall);
            prime(stall);
            dispatch_sync(q->queue, ^{ q->avp_start_deadline = -1; });
            int warned = logged(MSGL_WARN, "playback stalled");
            s = tick(stall); // opens the window

            // Still for most of a window, then a pause: the feed timer is
            // idle while paused, so no tick runs until the resume, and the
            // resume must not restart at once (the paused time is not a
            // stall), nor may an interruption the session never ended keep
            // the watchdog off.
            set_clock(t2 + timeout - MP_TIME_MS_TO_NS(100));
            tick(stall);
            audio_out_avfoundation.set_pause(stall, true);
            set_clock(t2 + 50 * timeout);
            audio_out_avfoundation.set_pause(stall, false); // feeds once
            CHECK(logged(MSGL_WARN, "playback stalled") == warned,
                  "resuming after a pause restarted the player at once");
            // An interruption whose end the session never reported.
            audio_out_avfoundation.set_pause(stall, true);
            dispatch_sync(q->queue, ^{ q->avp_interrupted = true; });
            audio_out_avfoundation.set_pause(stall, false);
            s = on_queue(stall, false);
            CHECK(!s.avp_interrupted, "resuming left an unended interruption holding the watchdog");
            t2 += 50 * timeout; // the window opened at the resume
            set_clock(t2 + timeout - 1);
            tick(stall);
            CHECK(logged(MSGL_WARN, "playback stalled") == warned, "nothing before the timeout");
            set_clock(t2 + timeout);
            s = tick(stall);
            CHECK(logged(MSGL_WARN, "playback stalled") == warned + 1 && fallbacks == 2,
                  "a stalled playhead with stream ahead restarts the player once");
            CHECK(s.avp_stall.restarts == 1 && !s.spdif_reload_requested, "and does not fall back yet");

            // A pause in between, with no ticks while paused as with the
            // idle timer: its length does not count, and it does not buy a
            // second restart.
            audio_out_avfoundation.set_pause(stall, true);
            set_clock(t2 + 10 * timeout);
            audio_out_avfoundation.set_pause(stall, false); // feeds: a new window
            set_clock(t2 + 11 * timeout - 1);
            tick(stall);
            CHECK(fallbacks == 2, "the paused time does not count");
            // Still stalled: a new item for the stream from where the
            // playhead stands (here 0: all that was fed), and no PCM fallback
            // (it was one until the stall was made to try again).
            struct priv before = on_queue(stall, false);
            set_clock(t2 + 11 * timeout);
            s = tick(stall);
            CHECK(logged(MSGL_WARN, "playback stalled again") == 1 && fallbacks == 2 && reloads == 0,
                  "still stalled a timeout after resuming: no PCM fallback (%d)", fallbacks);
            CHECK(s.avp_rebuilt && s.avp_rebuilds == 1 && s.item && s.item != before.item &&
                  !s.spdif_reload_requested, "but a new item");
            CHECK(s.es_pts == before.es_pts && s.es_len == before.es_len && s.es_head == 0 &&
                  s.pulled_samples == before.pulled_samples,
                  "which has all of the stream the playhead had not reached (%.3f of %.3f s)",
                  s.es_pts / 1e9, before.es_pts / 1e9);
            // That one does not start either (nothing plays here): its start
            // is tried like any, and then another is made, as long as the
            // core has the sink playing.
            int64_t t3 = t2 + 11 * timeout;
            s = tick(stall);
            CHECK(s.avp_rate_applied && s.avp_start_deadline == t3 + GRACE, "its start is supervised");
            set_clock(t3 + GRACE);
            tick(stall);
            set_clock(t3 + 2 * GRACE);
            s = tick(stall);
            CHECK(logged(MSGL_WARN, "the new item did not start") == 1 && s.avp_rebuilds == 2 &&
                  fallbacks == 2 && reloads == 0 && !s.spdif_reload_requested,
                  "a new item that does not start is made again, not given up for PCM (%d)", fallbacks);
            audio_out_avfoundation.set_pause(stall, true);
            set_clock(t3 + 20 * GRACE);
            s = on_queue(stall, false);
            CHECK(s.avp_rebuilds == 2 && fallbacks == 2, "nothing while paused");

            // 0408: it goes on not starting. A third item is made, and then
            // no fourth: the core is asked to open the output again, still
            // for the compressed stream (a reload, not the PCM fallback).
            int64_t t4 = t3 + 20 * GRACE;
            audio_out_avfoundation.set_pause(stall, false);     // feeds once
            CHECK(retry_step(stall, &t4, GRACE) && (s = on_queue(stall, false)).avp_rebuilds == 3 &&
                  s.avp_retry.items == 3 && reloads == 0 && fallbacks == 2,
                  "a third item is made for a stream that does not start (%d)", s.avp_rebuilds);
            int reopened = logged(MSGL_WARN, "opening the output again, still for the compressed stream");
            CHECK(retry_step(stall, &t4, GRACE), "the third does not start either");
            s = on_queue(stall, false);
            CHECK(reloads == 1 && fallbacks == 2 && s.spdif_reload_requested && s.avp_rebuilds == 3,
                  "after three items the output is opened again, not a fourth made, and no PCM "
                  "(%d reloads, %d fallbacks)", reloads, fallbacks);
            CHECK(logged(MSGL_WARN, "opening the output again, still for the compressed stream") ==
                      reopened + 1 && logged(MSGL_WARN, "the picture waits for the sound") >= 2,
                  "and the log says so, and that the picture waits");
            audio_out_avfoundation.uninit(stall);
            free_ao(stall);

            // The output the core opens for it goes on from there: its items
            // are given twice as long, a start that does not come makes a
            // new item (no PCM for want of a start), and after three the
            // output is opened once more.
            set_clock(t4 += MP_TIME_S_TO_NS(1));
            struct ao *second = open_ao(AF_FORMAT_S_EAC3);
            CHECK(second, "the output opens again for the compressed stream");
            if (second) {
                q = second->priv;
                CHECK(q->avp_retry.reopens == 1 && AVP_GRACE_NS(q) == 2 * GRACE,
                      "it knows it was opened for a stream that did not play (%d)", q->avp_retry.reopens);
                audio_out_avfoundation.start(second);
                s = prime(second);
                CHECK(s.avp_rebuilt && s.avp_start_deadline == t4 + 2 * GRACE,
                      "its first item is given twice as long to start");
                bool made = true;
                for (int n = 1; n <= 3; n++) {
                    made &= retry_step(second, &t4, 2 * GRACE);
                    s = on_queue(second, false);
                    made &= s.avp_rebuilds == n && !s.spdif_reload_requested;
                }
                CHECK(made && fallbacks == 2 && reloads == 1,
                      "it makes its three items, and never falls back to PCM (%d fallbacks)", fallbacks);
                CHECK(retry_step(second, &t4, 2 * GRACE) && reloads == 2 && fallbacks == 2,
                      "and is opened again in its turn (%d reloads)", reloads);
                audio_out_avfoundation.uninit(second);
                free_ao(second);
            }
            set_clock(t4 += MP_TIME_S_TO_NS(1));
            struct ao *third = open_ao(AF_FORMAT_S_EAC3);
            if (third) {
                q = third->priv;
                CHECK(q->avp_retry.reopens == 2 && AVP_GRACE_NS(q) == 4 * GRACE,
                      "the next is given twice as long again (%d)", q->avp_retry.reopens);
                // A playhead that moves ends it (here: as the driver takes it).
                dispatch_sync(q->queue, ^{ avp_retry_moved(&q->avp_retry); });
                CHECK(AVP_GRACE_NS(q) == GRACE, "a stream that plays again is watched as before");
                audio_out_avfoundation.uninit(third);
                free_ao(third);
            }
            t2 = t4;
        }

        // 0413: a resume whose sound is waited for. The core is told from
        // the resume on that the sound has not gone on (the picture waits
        // for that), the feed timer looks every 5 ms meanwhile, and mpv's
        // clock stays anchored to the playhead. AVPlayer never plays here,
        // so the wait ends at its limit, which is the watchdog's time: the
        // picture is let go, and the watchdog does what it always did.
        set_clock(t2 += 30 * GRACE);
        struct ao *wait = open_ao(AF_FORMAT_S_EAC3);
        CHECK(wait, "an E-AC-3 output opens for the resume");
        if (wait) {
            struct priv *q = wait->priv;
            const int64_t timeout = q->avp_stall.timeout_ns;
            audio_out_avfoundation.start(wait);
            prime(wait);
            dispatch_sync(q->queue, ^{ q->avp_start_deadline = -1; });
            s = tick(wait);
            CHECK(!sound_waits && !s.avp_sound_wait.waiting && s.avp_tick == AVP_TICK_NS,
                  "nothing is waited for while it plays");
            int ends = sound_wait_ends, wait_reloads = reloads;
            audio_out_avfoundation.set_pause(wait, true);
            s = on_queue(wait, false);
            CHECK(!sound_waits && s.avp_tick == 0, "nor while paused");
            set_clock(t2 += MP_TIME_S_TO_NS(30));
            int warned = logged(MSGL_WARN, "playback stalled");
            int anchored = anchors;
            audio_out_avfoundation.set_pause(wait, false);
            s = on_queue(wait, false);
            CHECK(sound_waits && s.avp_sound_wait.waiting && s.avp_sound_wait.limit_ns == t2 + timeout,
                  "a resume: the sound is waited for, for as long as the watchdog gives it (%.3f s)",
                  (s.avp_sound_wait.limit_ns - t2) / 1e9);
            CHECK(s.avp_tick == AVP_FAST_TICK_NS, "and looked for every 5 ms");
            CHECK(anchors > anchored && atomic_load(&end_time_ns) == t2 + avp_written_ns(wait),
                  "with mpv's clock standing at the playhead");
            // The playhead stands: the wait goes on, the clock moves with the time.
            set_clock(t2 + MP_TIME_MS_TO_NS(300));
            s = tick(wait);
            CHECK(sound_waits && s.avp_sound_wait.waiting && sound_wait_ends == ends &&
                  atomic_load(&end_time_ns) == t2 + MP_TIME_MS_TO_NS(300) + avp_written_ns(wait),
                  "a playhead that stands is waited for");
            // A pause takes it back; the next resume waits anew, from then.
            audio_out_avfoundation.set_pause(wait, true);
            s = on_queue(wait, false);
            CHECK(!sound_waits && !s.avp_sound_wait.waiting && s.avp_tick == 0 &&
                  sound_wait_ends == ends + 1, "a pause ends the wait");
            set_clock(t2 += MP_TIME_S_TO_NS(10));
            audio_out_avfoundation.set_pause(wait, false);
            s = on_queue(wait, false);
            CHECK(sound_waits && s.avp_sound_wait.limit_ns == t2 + timeout,
                  "the next resume waits again");
            // The limit: the picture is let go, and the timer runs as usual.
            set_clock(t2 + timeout - 1);
            s = tick(wait);
            CHECK(sound_waits && s.avp_tick == AVP_FAST_TICK_NS, "waited for until the limit");
            set_clock(t2 + timeout);
            s = tick(wait);
            CHECK(!sound_waits && !s.avp_sound_wait.waiting && sound_wait_ends == ends + 2,
                  "a sound that has not gone on by the limit is waited for no longer");
            CHECK(s.avp_tick == AVP_TICK_NS, "and the timer runs at its own pace again");
            CHECK(logged(MSGL_WARN, "playback stalled") == warned + 1 && s.avp_stall.restarts == 1 &&
                  !s.spdif_reload_requested && reloads == wait_reloads,
                  "the watchdog restarts the player as it always did");
            // A stop (a seek) while it waits ends it too.
            audio_out_avfoundation.set_pause(wait, true);
            set_clock(t2 += MP_TIME_S_TO_NS(10));
            audio_out_avfoundation.set_pause(wait, false);
            CHECK(sound_waits, "(waited for again)");
            audio_out_avfoundation.reset(wait);
            s = on_queue(wait, false);
            CHECK(!sound_waits && !s.avp_sound_wait.waiting && !s.item, "a stop ends the wait");
            // An item whose start is still watched is given that time.
            audio_out_avfoundation.start(wait);
            s = prime(wait);
            CHECK(s.avp_rate_applied && s.avp_start_deadline >= 0 && !sound_waits,
                  "a new item's start is not a resume");
            audio_out_avfoundation.set_pause(wait, true);
            set_clock(t2 += MP_TIME_S_TO_NS(10));
            audio_out_avfoundation.set_pause(wait, false);
            s = on_queue(wait, false);
            CHECK(sound_waits && s.avp_sound_wait.limit_ns == t2 + GRACE,
                  "a resume of an item that has not started waits for its start's time");
            audio_out_avfoundation.uninit(wait);
            free_ao(wait);
        }
        // A resume set for a time says when the sound goes on: not waited for.
        set_clock(t2 += 30 * GRACE);
        struct ao *timed = open_ao(AF_FORMAT_S_EAC3);
        if (timed) {
            struct priv *q = timed->priv;
            audio_out_avfoundation.start(timed);
            prime(timed);
            audio_out_avfoundation.set_pause(timed, true);
            atomic_store(&sound_waits, 0);
            // (As avp_resume() leaves it for an item that is ready, with
            // --ao-avfoundation-compressed-resume-ahead: none is ready here.)
            dispatch_sync(q->queue, ^{
                q->avp_start_deadline = -1;
                q->opt_compressed_resume_ahead = 0.1;
            });
            audio_out_avfoundation.set_pause(timed, false);
            s = on_queue(timed, false);
            CHECK(s.avp_resume_check ? !sound_waits : sound_waits,
                  "a resume is waited for unless it was set for a time");
            audio_out_avfoundation.uninit(timed);
            free_ao(timed);
        }

        // With the watchdog off, a stalled player is left alone, as before.
        set_clock(t2 + 30 * GRACE);
        struct ao *off = open_ao(AF_FORMAT_S_EAC3);
        if (off) {
            struct priv *q = off->priv;
            q->avp_stall.timeout_ns = 0;
            audio_out_avfoundation.start(off);
            prime(off);
            dispatch_sync(q->queue, ^{ q->avp_start_deadline = -1; });
            int warned = logged(MSGL_WARN, "playback stalled");
            for (int n = 0; n < 5; n++) {
                set_clock(t2 + 30 * GRACE + n * MP_TIME_S_TO_NS(60));
                tick(off);
            }
            CHECK(logged(MSGL_WARN, "playback stalled") == warned && fallbacks == 2,
                  "--ao-avfoundation-compressed-stall-timeout=0 disables it");
            audio_out_avfoundation.uninit(off);
            free_ao(off);
        }
        int64_t tl = t2 + 30 * GRACE + MP_TIME_S_TO_NS(600);
        int fallbacks_then = fallbacks, reloads_then = reloads;
        // An output opened long after (another file) is none of it: its
        // stream is new, and one that never starts is still played as PCM.
        pthread_mutex_lock(&avp_retry_carry_lock);
        avp_retry_carry.reopens = 5;
        avp_retry_carry.at_ns = tl;
        avp_retry_carry.owner = NULL;
        pthread_mutex_unlock(&avp_retry_carry_lock);
        set_clock(tl += AVP_RETRY_CARRY_NS);
        struct ao *later = open_ao(AF_FORMAT_S_EAC3);
        if (later) {
            struct priv *q = later->priv;
            CHECK(q->avp_retry.reopens == 0, "an output opened later starts anew");
            audio_out_avfoundation.start(later);
            struct priv s = prime(later);
            CHECK(!s.avp_rebuilt, "(its item is a first one)");
            set_clock(tl += GRACE);
            tick(later);
            set_clock(tl += GRACE);
            tick(later);
            CHECK(fallbacks == fallbacks_then, "(not at once)");
            CHECK(first_steps(later, &tl, GRACE), "(new items first)");
            tick(later);
            CHECK(fallbacks == fallbacks_then + 1 && reloads == reloads_then,
                  "a stream that never started is still given up for PCM");
            audio_out_avfoundation.uninit(later);
            free_ao(later);
        }
        CHECK(logged(MSGL_FATAL, NULL) == 0, "no output was refused");
    }
    return NULL;
}

int main(void)
{
    // The main thread only waits for the test: it never runs the main run
    // loop or services the main dispatch queue, like a libmpv host that does
    // neither.
    pthread_t thread;
    pthread_create(&thread, NULL, run, NULL);
    pthread_join(thread, NULL);
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
