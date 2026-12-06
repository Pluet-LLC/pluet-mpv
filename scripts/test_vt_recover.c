// What VideoToolbox's hwaccel does with a picture that is refused (FFmpeg
// patch 0311): videotoolbox.c's functions, verbatim, over a model of a
// decompression session, which behaves as measured on macOS 27: a damaged
// picture makes it refuse everything up to the next IDR picture (H.264) or
// IRAP picture (HEVC), and it begins with a keyframe; a picture an HEVC session was never given makes it
// refuse what refers to it, and an H.264 session does without.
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
    session.valid = session.fresh = session.poisoned = true; // until a keyframe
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
    if (ok && p.ref >= 0 && !session.have[p.ref] && session.hevc && !p.key)
        ok = false;
    if (!ok)
        session.poisoned = true;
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

#include "vt_recover.inc"

static struct internal in = { &vt };
static AVCodecContext avctx = { &in };
static unsigned flushes;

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
static int gop(int first, int n, int damaged, bool idr, int *failed)
{
    int shown = 0;

    for (int i = 0; i < n; i++) {
        Pic p = { .id = first + i, .ref = i ? first + i - 1 : -1, .key = !i, .idr = !i && idr, .damaged = i == damaged };
        int ret = send_(p, false, false);

        shown += ret >= 0;
        if (failed && ret < 0)
            *failed = first + i;
    }
    return shown;
}

int main(void)
{
    for (int hevc = 0; hevc < 2; hevc++) {
        int failed = -1;

        // Without damage nothing is different.
        reset(hevc);
        CHECK(gop(0, 20, -1, true, NULL) == 20 && gop(20, 20, -1, false, NULL) == 20);
        CHECK(!sessions && !decoded_again);

        // A damaged picture in a GOP: H.264 loses it alone, HEVC repeats another.
        reset(hevc);
        CHECK(gop(0, 20, 7, true, &failed) == 20 - !hevc);
        CHECK(hevc || failed == 7);
        CHECK(sessions == 1 && decoded_again == 7);

        // Without an IDR picture behind it as well (an H.264 session never
        // recovers there by itself), and in the second GOP.
        reset(hevc);
        CHECK(gop(0, 20, -1, true, NULL) == 20);
        CHECK(gop(20, 20, 3, false, NULL) == 20 - !hevc);
        CHECK(decoded_again == 3);
        CHECK(gop(40, 20, -1, false, NULL) == 20);

        // A damaged keyframe: from the one before it
        reset(hevc);
        CHECK(gop(0, 20, -1, true, NULL) == 20);
        CHECK(gop(20, 20, 0, false, NULL) == 20 - !hevc);
        CHECK(decoded_again == 20);
        CHECK(vt.nb_kept == 40 - !hevc);
        CHECK(gop(40, 20, 5, false, NULL) == 20 - !hevc);
        CHECK(decoded_again == 25);

        // The first picture of all: there is nothing to decode again.
        reset(hevc);
        failed = -1;
        CHECK(gop(0, 5, 0, true, NULL) == 0);
        CHECK(!decoded_again);
        CHECK(gop(5, 5, -1, true, NULL) == 5);

        // A lost session: nothing is lost.
        reset(hevc);
        CHECK(gop(0, 10, -1, true, NULL) == 10);
        session.valid = false;
        CHECK(send_((Pic){ .id = 10, .ref = 9 }, false, false) == 0);
        CHECK(decoded_again == 10 && session.have[10]);
        CHECK(send_((Pic){ .id = 11, .ref = 10 }, false, false) == 0);
        // Lost with a damaged picture
        session.valid = false;
        CHECK((send_((Pic){ .id = 12, .ref = 11, .damaged = 1 }, false, false) == 0) == hevc);
        CHECK(send_((Pic){ .id = 13, .ref = hevc ? 12 : 11 }, false, false) == 0);

        // After a seek nothing of before it is used.
        reset(hevc);
        CHECK(gop(0, 10, -1, true, NULL) == 10);
        flushes++;
        CHECK(gop(20, 10, 0, true, NULL) == 0 || !hevc);
        CHECK(!decoded_again);

        // Pictures shown before the keyframe, which refer to what is before
        // it, aren't decoded again, and left out until the first other one.
        reset(hevc);
        CHECK(gop(0, 10, -1, true, NULL) == 10);
        CHECK(send_((Pic){ .id = 10, .ref = -1, .key = 1 }, false, false) == 0);
        CHECK(send_((Pic){ .id = 11, .ref = 9 }, true, false) == 0);
        CHECK(send_((Pic){ .id = 12, .ref = 9, .damaged = 1 }, true, false) < 0);
        CHECK(decoded_again == 1);
        CHECK(send_((Pic){ .id = 13, .ref = 9 }, true, false) < 0);
        CHECK(send_((Pic){ .id = 14, .ref = 10 }, false, false) == 0);
        CHECK(send_((Pic){ .id = 15, .ref = 14 }, false, false) == 0);

        // Non-reference pictures aren't kept.
        reset(hevc);
        CHECK(gop(0, 4, -1, true, NULL) == 4);
        CHECK(send_((Pic){ .id = 4, .ref = 3 }, false, true) == 0);
        CHECK(vt.nb_kept == 4);

        // Too much to keep: as it was without this, up to the next keyframe.
        reset(hevc);
        CHECK(gop(0, 4, -1, true, NULL) == 4);
        CHECK(send_((Pic){ .id = 4, .ref = 3, .size = 33 << 20 }, false, false) == 0);
        CHECK(!vt.nb_kept && !vt.kept_size);
        CHECK(send_((Pic){ .id = 5, .ref = 4, .damaged = 1 }, false, false) < 0);
        CHECK(send_((Pic){ .id = 6, .ref = 5 }, false, false) < 0 || !hevc);
        CHECK(!decoded_again);
        CHECK(gop(10, 10, 5, true, NULL) == 10 - !hevc);

        // A stream that is refused all the time: eight times, and then as
        // it was without this, until it was decoded for a while.
        reset(hevc);
        for (int g = 0; g < 4; g++) {
            decoded_again = 0;
            for (int i = 0; i < 20; i++)
                send_((Pic){ .id = g * 20 + i, .ref = i - 1, .key = !i, .idr = !i, .damaged = i > 5 }, false, false);
            CHECK(decoded_again == (g ? 0 : hevc ? 6 + 7 + 8 + 9 + 10 + 11 + 12 + 13 : 8 * 6));
            CHECK(!vt.proven);
        }
        for (int i = 0; i < 47; i++)
            CHECK(send_((Pic){ .id = 100 + i, .ref = 99 + i, .key = !i, .idr = !i }, false, false) == 0);
        CHECK(!vt.proven);
        CHECK(send_((Pic){ .id = 147, .ref = 146 }, false, false) == 0);
        CHECK(vt.proven);
        CHECK((send_((Pic){ .id = 148, .ref = 147, .damaged = 1 }, false, false) == 0) == hevc);
        CHECK(decoded_again == 48);

        // From the beginning: the player is to find out that it won't do.
        reset(hevc);
        vt.proven = false;
        CHECK(send_((Pic){ .id = 0, .ref = -1, .key = 1, .idr = 1 }, false, false) == 0);
        CHECK(send_((Pic){ .id = 1, .ref = 0, .damaged = 1 }, false, false) < 0);
        CHECK(!decoded_again);

        // Or two seconds, which is when no other one is begun.
        reset(hevc);
        session_ms = 100;
        CHECK(gop(0, 25, -1, true, NULL) == 25);
        CHECK((send_((Pic){ .id = 25, .ref = 24, .damaged = 1 }, false, false) == 0) == hevc);
        CHECK(sessions == 1);
        CHECK(send_((Pic){ .id = 26, .ref = 24, .damaged = 1 }, false, false) < 0);
        CHECK(decoded_again == 25);

        // The pictures aren't taken again: waits for the next keyframe, and
        // keeps nothing meanwhile.
        reset(hevc);
        CHECK(gop(0, 10, -1, true, NULL) == 10);
        not_taken = 4;
        CHECK(send_((Pic){ .id = 10, .ref = 9, .damaged = 1 }, false, false) < 0);
        CHECK(!vt.nb_kept && vt.reconfig_needed);
        send_((Pic){ .id = 11, .ref = 10 }, false, false);
        CHECK(!vt.nb_kept);
        CHECK(gop(20, 10, -1, true, NULL) == 10);
        CHECK(vt.nb_kept == 10);
    }
    printf("ok\n");
    return 0;
}
