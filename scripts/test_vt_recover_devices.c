// What VideoToolbox's hwaccel does with a refused picture on devices that differ
// (FFmpeg patch 0315): as test_vt_recover.c, whose model this is, with what
// Apple's devices do or may do. Nothing here is proof of what a device does.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)

typedef int OSStatus;
typedef unsigned VTDecodeFrameFlags;
enum { noErr = 0, kVTInvalidSessionErr = -12903,
       kVTDecodeFrame_EnableAsynchronousDecompression = 1, kVTDecodeFrame_DoNotOutputFrame = 2 };
#define AVERROR_UNKNOWN     -1
#define AVERROR_EXTERNAL    -2
#define AVERROR_INVALIDDATA -3
#define AV_LOG_WARNING 0
#define FFMIN(a, b) ((a) < (b) ? (a) : (b))
static void av_log(void *c, int l, const char *f, ...) { (void)c; (void)l; (void)f; }
#define av_freep(p) (free(*(void **)(p)), *(void **)(p) = NULL)

static int64_t now;
static int64_t av_gettime_relative(void) { return now; }
static size_t allocated;
static void *av_memdup(const void *p, size_t n) { allocated += n; void *r = malloc(n); memcpy(r, p, n); return r; }
static void *av_fast_realloc(void *p, unsigned *size, size_t min) { if (min <= *size) return p; *size = min * 2; return realloc(p, *size); }

typedef struct { int poc; } HEVCContext;
typedef struct { int id; } AVFrame;
typedef struct AVVideotoolboxContext { void *session; } AVVideotoolboxContext;
typedef struct VTContext {
    uint8_t *bitstream;
    int bitstream_size;
    void *frame;
    bool reconfig_needed;
#include "vt_context.inc"
} VTContext;
struct internal { void *hwaccel_priv_data; };
typedef struct AVCodecContext { struct internal *internal; } AVCodecContext;

static int ff_hevc_nal_is_nonref(int type) { return type < 16 && !(type & 1); }

// One picture as sent: what it is, in place of its data
typedef struct { int id, ref, idr, key, damaged, size, repeat; } Pic;

static VTContext vt;
static AVVideotoolboxContext videotoolbox_ctx;
// What the device does: HARD is as measured on macOS 27 and tvOS 27 (A12),
// the others are what an A10X may do (tvOS 26: engine logs of 2026-12-01).
enum { HARD,        // refuses everything from a damaged picture to the next keyframe
       GOES_ON,     // the same session takes the next picture
       ANEW,        // a new session takes a picture that isn't a keyframe
       MISSES };    // H.264: as HARD, and what refers to a picture it was never given
static int device;
static struct { bool hevc, poisoned, valid, fresh; int have[256]; } session;
static int sessions, decoded_again, not_taken = -1, session_ms;

static AVVideotoolboxContext *videotoolbox_get_context(AVCodecContext *c) { (void)c; return &videotoolbox_ctx; }
static void videotoolbox_stop(AVCodecContext *c) { (void)c; videotoolbox_ctx.session = NULL; }

static int videotoolbox_start(AVCodecContext *c)
{
    bool hevc = session.hevc;

    (void)c;
    memset(&session, 0, sizeof(session));
    session.hevc  = hevc;
    session.valid = session.fresh = true;
    session.poisoned = device != ANEW; // until a keyframe
    videotoolbox_ctx.session = &session;
    sessions++;
    return 0;
}

static OSStatus videotoolbox_session_decode_frame(AVCodecContext *c, uint8_t *data, int size, VTDecodeFrameFlags flags)
{
    Pic p;
    bool ok, again = flags != 0;

    (void)c;
    (void)size;
    memcpy(&p, data, sizeof(p));
    if (!session.valid)
        return kVTInvalidSessionErr;
    now += session_ms * 1000;
    decoded_again += again;
    if (p.idr || (p.key && (session.hevc || session.fresh)))
        session.poisoned = session.fresh = false;
    ok = !session.poisoned && !p.damaged && p.id != not_taken;
    if (ok && p.ref >= 0 && !session.have[p.ref] && (session.hevc ? device == HARD : device == MISSES) && !p.key)
        ok = false;
    if (!ok)
        session.poisoned = device != GOES_ON;
    else
        session.have[p.id] = 1;
    if (again && !ok)
        vt.recover_errors++;
    if (!again) {
        vt.frame = ok ? &vt : NULL;
        if (!ok)
            vt.reconfig_needed = true;
    }
    return noErr;
}

static void VTDecompressionSessionWaitForAsynchronousFrames(void *s) { CHECK(s); }

static OSStatus videotoolbox_decode_bitstream(AVCodecContext *c)
{
    OSStatus status;

    vt.frame = NULL;
    status = videotoolbox_session_decode_frame(c, vt.bitstream, vt.bitstream_size, 0);
    vt.lost = status == kVTInvalidSessionErr;
    if (status)
        vt.reconfig_needed = true;
    return status;
}

static int ff_videotoolbox_common_end_frame(AVCodecContext *c, AVFrame *f)
{
    (void)f;
    if (vt.reconfig_needed) {
        vt.reconfig_needed = false;
        videotoolbox_stop(c);
        videotoolbox_start(c);
    }
    if (videotoolbox_decode_bitstream(c) != noErr || !vt.frame)
        return AVERROR_UNKNOWN;
    return 0;
}

static int videotoolbox_buffer_create(AVCodecContext *c, AVFrame *f)
{
    (void)c;
    (void)f;
    CHECK(vt.frame);
    return 0;
}

struct VTPicture;
static int videotoolbox_hevc_repeat_picture(AVCodecContext *c, const void *pic)
{
    Pic p;

    (void)c;
    (void)pic;
    memcpy(&p, vt.bitstream, sizeof(p));
    p.damaged = p.key = p.idr = 0;
    p.repeat = 1;
    for (p.ref = p.id - 1; p.ref >= 0 && !session.have[p.ref]; p.ref--)
        ;
    memcpy(vt.bitstream, &p, sizeof(p));
    return p.ref >= 0 ? 0 : -1;
}

static int h264_repeat(AVCodecContext *c, uint8_t **data, int *size)
{
    Pic p;

    memcpy(&p, vt.bitstream, sizeof(p));
    p.damaged = p.key = p.idr = 0;
    p.repeat = 1;
    for (p.ref = p.id - 1; p.ref >= 0 && !session.have[p.ref]; p.ref--)
        ;
    (void)c;
    if (data) {
        *data = av_memdup(&p, sizeof(p));
        *size = sizeof(p);
    } else {
        memcpy(vt.bitstream, &p, sizeof(p));
    }
    return 0;
}

#include "vt_recover.inc"

static struct internal in = { &vt };
static AVCodecContext avctx = { &in };
static unsigned flushes;
static int64_t time_again;

static void reset(bool hevc)
{
    videotoolbox_forget_pictures(&vt);
    free(vt.kept);
    free(vt.bitstream);
    memset(&vt, 0, sizeof(vt));
    memset(&session, 0, sizeof(session));
    session.hevc = hevc;
    videotoolbox_start(&avctx);
    vt.bitstream = calloc(1, 40 << 20);
    vt.proven = true;
    sessions = decoded_again = 0;
    not_taken = -1;
    session_ms = 0;
    flushes++;
}

static int send_(Pic p, bool leading, bool nonref)
{
    static HEVCContext h;
    AVFrame f;
    VTPicture pic = {
        .flushes = flushes, .start = p.key, .idr = p.idr, .reference = !nonref, .leading = leading,
        .frame = true, .hevc = session.hevc ? &h : NULL, .nal_unit_type = nonref ? 0 : 1,
        .repeat = session.hevc || p.idr ? NULL : h264_repeat,
        .time_again = time_again,
    };
    int ret;

    h.poc = p.id;
    memcpy(vt.bitstream, &p, sizeof(p));
    vt.bitstream_size = p.size ? p.size : 1000;
    ret = videotoolbox_end_frame(&avctx, &f, &pic);
    CHECK(!vt.bitstream_size);
    return ret;
}

// A GOP of n pictures, each refers to the one before, the first is a keyframe.
// A GOP of n pictures, each refers to the one before, the first is a keyframe.
static int gop(int first, int n, int damaged, int *shown)
{
    int failed = 0;

    for (int i = 0; i < n; i++) {
        Pic p = { .id = first + i, .ref = i ? first + i - 1 : -1, .key = !i, .idr = !i, .damaged = i == damaged };

        failed += send_(p, false, false) < 0;
    }
    if (shown)
        *shown = n - failed;
    return failed;
}

int main(void)
{
    for (int hevc = 0; hevc < 2; hevc++) {
        int n;

        // Pictures that take 5 ms: 60 are decoded again in 0.3 s. A device
        // that goes on by itself is left to it, and loses one picture.
        device = GOES_ON;
        reset(hevc);
        session_ms = 5;
        CHECK(gop(0, 100, 60, NULL) == 1);
        CHECK(!decoded_again && !sessions);
        CHECK(vt.nb_kept == 100);           // with one in its place
        // and where the session is lost behind it, nothing else is
        session.valid = false;
        CHECK(send_((Pic){ .id = 100, .ref = 99 }, false, false) == 0);
        CHECK(decoded_again == 100 && session.have[60]);

        // One that takes it in a new session: two.
        device = ANEW;
        reset(hevc);
        session_ms = 5;
        n = gop(0, 100, 60, NULL);
        CHECK(n == 1);
        CHECK(!decoded_again && sessions == 1);
        CHECK(vt.nb_kept == 100);

        // One that doesn't has them decoded again, with another in the place
        // of the damaged one for what refers to it, and loses one; and is not
        // asked again.
        device = HARD;
        reset(hevc);
        session_ms = 5;
        CHECK(gop(0, 100, 60, NULL) == 1);
        CHECK(decoded_again == 61 && session.have[60]);
        CHECK(sessions == 2 && vt.replay_only);
        decoded_again = sessions = 0;
        CHECK(gop(100, 100, 70, NULL) == !hevc);
        CHECK(decoded_again == 70 && sessions == 1);

        // Few pictures are decoded again at once, everywhere.
        for (device = HARD; device <= ANEW; device++) {
            reset(hevc);
            session_ms = 5;
            CHECK(gop(0, 60, -1, NULL) == 0);
            CHECK(gop(60, 60, 30, NULL) == !hevc);
            CHECK(decoded_again == 30 && sessions == 1);
        }

        // One at a time a picture takes 5 ms, but 1 ms with others behind it
        // (a small one, 2026-12-01: 99 in 61 ms): decoded again at once.
        for (device = HARD; device <= ANEW; device++) {
            reset(hevc);
            session_ms = 5;
            time_again = 1000;
            CHECK(gop(0, 60, -1, NULL) == 0);
            CHECK(gop(60, 100, 99, NULL) == !hevc);
            CHECK(decoded_again == 99 && sessions == 1 && !vt.waiting);
            // and not where that takes long too
            time_again = 3000;
            CHECK(send_((Pic){ .id = 160, .ref = 159 - !hevc, .damaged = 1 }, false, false) < 0);
            CHECK(vt.waiting);
            time_again = 0;
        }

        // The damaged picture is a keyframe, and the ones behind it are shown
        // before it: what they refer to is there when it was waited for.
        device = HARD;
        reset(hevc);
        session_ms = 5;
        CHECK(gop(0, 60, -1, NULL) == 0);
        CHECK(send_((Pic){ .id = 60, .ref = -1, .key = 1, .damaged = 1 }, false, false) < 0);
        CHECK(vt.waiting);
        CHECK(send_((Pic){ .id = 61, .ref = 59 }, true, false) == 0);
        CHECK(send_((Pic){ .id = 62, .ref = 59 }, true, false) == 0);
        CHECK(send_((Pic){ .id = 63, .ref = 60 }, false, false) == 0);
        CHECK(decoded_again == 61);

        // Nothing is left to wait for after a keyframe or a seek.
        device = HARD;
        reset(hevc);
        session_ms = 5;
        CHECK(gop(0, 61, 60, NULL) == 1);
        CHECK(vt.waiting && vt.pending.data);
        CHECK(gop(61, 20, -1, NULL) == 0);
        CHECK(!vt.waiting && !vt.pending.data && !decoded_again);
        CHECK(gop(100, 61, 60, NULL) == 1 && vt.waiting);
        flushes++;
        CHECK(send_((Pic){ .id = 170, .ref = -1, .key = 1, .idr = 1 }, false, false) == 0);
        CHECK(!vt.waiting && !vt.pending.data);

        // A damaged picture nothing refers to
        reset(hevc);
        session_ms = 5;
        CHECK(gop(0, 60, -1, NULL) == 0);
        CHECK(send_((Pic){ .id = 60, .ref = 59, .damaged = 1 }, false, true) < 0);
        CHECK(vt.waiting && !vt.pending.data);
        CHECK(send_((Pic){ .id = 61, .ref = 59 }, false, false) == 0);
        CHECK(decoded_again == 60);

        // Two in a row
        reset(hevc);
        session_ms = 5;
        CHECK(gop(0, 60, -1, NULL) == 0);
        CHECK(send_((Pic){ .id = 60, .ref = 59, .damaged = 1 }, false, false) < 0);
        n = send_((Pic){ .id = 61, .ref = 60, .damaged = 1 }, false, false);
        CHECK(hevc ? n == 0 : n < 0);
        CHECK(send_((Pic){ .id = 62, .ref = 61 }, false, false) == 0);
    }

    // H.264 on a device that misses a picture that was left out: it is decoded
    // again once more with another in its place, and from then on the same
    // at once (it was once for each of eight pictures, and then no more).
    device = MISSES;
    reset(false);
    CHECK(gop(0, 20, 7, NULL) == 1);
    CHECK(vt.needs_refs && session.have[7] && sessions == 2 && decoded_again == 7 + 8);
    sessions = decoded_again = 0;
    CHECK(gop(20, 20, 7, NULL) == 0);
    CHECK(sessions == 1 && decoded_again == 7);
    printf("ok\n");
    return 0;
}
