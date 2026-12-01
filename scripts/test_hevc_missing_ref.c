// See test_hevc_missing_ref.sh.
#include <stdio.h>
#include <stdlib.h>
#include "hevc_skip_picture.h"

#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define FF_ARRAY_ELEMS(a) ((int)(sizeof(a) / sizeof((a)[0])))

enum { HEVC_MAX_REFS = 16, AV_PIX_FMT_VIDEOTOOLBOX = 7, AVDISCARD_DEFAULT = 0, AVDISCARD_NONREF = 8,
       HEVC_FRAME_FLAG_SHORT_REF = 2, HEVC_FRAME_FLAG_UNAVAILABLE = 16 };
typedef struct { int pix_fmt; } AVHWAccel;
typedef struct { const AVHWAccel *hwaccel; int skip_frame; } AVCodecContext;
typedef struct { void *f; int poc, flags; } HEVCFrame;
typedef struct { HEVCFrame DPB[32]; } HEVCLayerContext;
typedef struct { int num_delta_pocs; int delta_poc[32]; } ShortTermRPS;
typedef struct {
    AVCodecContext *avctx;
    HEVCLayerContext layers[2];
    struct { const ShortTermRPS *short_term_rps; } sh;
    int poc, skipped, irap, recovering;
} HEVCContext;
#define IS_IRAP(s) ((s)->irap)
#define HEVC_IS_RECOVERING(s) ((s)->recovering)

static int asked[16], nb_asked, refs_then[16], nb_refs_then, refuse;
static int ff_videotoolbox_hevc_missing_ref(AVCodecContext *c, int poc, const int *refs, int nb_refs)
{
    (void)c;
    if (refuse)
        return -1;
    asked[nb_asked++] = poc;
    memcpy(refs_then, refs, nb_refs * sizeof(*refs));
    nb_refs_then = nb_refs;
    return 0;
}

static HEVCFrame *generate_missing_ref(HEVCContext *s, HEVCLayerContext *l, int poc)
{
    (void)s;
    for (int i = 0; i < FF_ARRAY_ELEMS(l->DPB); i++) {
        if (!l->DPB[i].f) {
            l->DPB[i] = (HEVCFrame){ l, poc, HEVC_FRAME_FLAG_UNAVAILABLE };
            return &l->DPB[i];
        }
    }
    return NULL;
}

#include "missing.inc"

int main(void)
{
    // The order of the references: negative differences first, each by
    // distance, the nearest one used; nothing twice, nothing at the picture.
    srand(1);
    for (int k = 0; k < 200000; k++) {
        HEVCSkipPicture p = { .poc = rand() % 64 - 32 };
        int refs[20], n = rand() % 18, want = n >= 1 && n <= HEVC_SKIP_MAX_REFS, near = 1 << 20;

        for (int i = 0; i < n; i++) {
            refs[i] = p.poc + rand() % 80 - 40;
            want &= refs[i] != p.poc;
            for (int j = 0; j < i; j++)
                want &= refs[j] != refs[i];
            if (abs(refs[i] - p.poc) < near)
                near = abs(refs[i] - p.poc);
        }
        int got = hevc_skip_set_refs(&p, refs, n);
        CHECK((got >= 0) == want);
        if (!want)
            continue;
        CHECK(p.nb_refs == n && abs(p.delta_poc[p.ref_used]) == near);
        for (int i = 0; i < n; i++) {
            int found = 0, d = p.delta_poc[i], before = i ? p.delta_poc[i - 1] : 0;

            for (int j = 0; j < n; j++)
                found += refs[j] - p.poc == d;
            CHECK(found == 1);
            CHECK(d < 0 ? d < before || !i : before < 0 || d > before);
        }
    }

    static int frame;
    AVHWAccel vt = { AV_PIX_FMT_VIDEOTOOLBOX }, other = { 1 };
    AVCodecContext c = { .hwaccel = &vt };
    ShortTermRPS rps = { 4, { -2, -5, -9, 3 } };
    HEVCContext s = { .avctx = &c, .poc = 20, .sh.short_term_rps = &rps };
    HEVCLayerContext *l = &s.layers[0];
    HEVCLayerContext full = { .DPB = { { &frame, 18, 0 }, { &frame, 15, 0 }, { &frame, 11, 0 }, { &frame, 23, 0 }, { NULL, 99, 0 } } };

    // Nothing is missing.
    *l = full;
    replace_missing_refs(&s, l);
    CHECK(!nb_asked);

    // Two are: each is put there, the second with the first among its
    // references, and they are reference pictures that nobody is shown.
    l->DPB[1].f = NULL;
    l->DPB[3].f = NULL;
    HEVCLayerContext two = *l;
    replace_missing_refs(&s, l);
    CHECK(nb_asked == 2 && asked[0] == 15 && asked[1] == 23);
    CHECK(nb_refs_then == 3 && refs_then[0] == 18 && refs_then[1] == 11 && refs_then[2] == 15);
    int flags = 0;
    for (int i = 0; i < FF_ARRAY_ELEMS(l->DPB); i++)
        if (l->DPB[i].f && (l->DPB[i].poc == 15 || l->DPB[i].poc == 23))
            flags += l->DPB[i].flags == HEVC_FRAME_FLAG_SHORT_REF;
    CHECK(flags == 2);
    nb_asked = 0;
    replace_missing_refs(&s, l);
    CHECK(!nb_asked);

    // None are left: the session's own last one is what it repeats.
    memset(l, 0, sizeof(*l));
    replace_missing_refs(&s, l);
    CHECK(nb_asked == 4 && nb_refs_then == 3);

    // The session doesn't take it: as it was.
    refuse = 1;
    *l = two;
    replace_missing_refs(&s, l);
    CHECK(!memcmp(l, &two, sizeof(two)));
    refuse = 0;

    // Not where pictures are left out on purpose, for an IRAP picture, where
    // decoding began in the middle, for other layers and other hwaccels.
#define NOT(set, unset) do { nb_asked = 0; *l = two; set; replace_missing_refs(&s, l); CHECK(!nb_asked); unset; } while (0)
    NOT(s.skipped = 1, s.skipped = 0);
    NOT(c.skip_frame = AVDISCARD_NONREF, c.skip_frame = 0);
    NOT(s.irap = 1, s.irap = 0);
    NOT(s.recovering = 1, s.recovering = 0);
    NOT(c.hwaccel = &other, c.hwaccel = &vt);
    NOT(c.hwaccel = NULL, c.hwaccel = &vt);
    nb_asked = 0;
    s.layers[1] = two;
    replace_missing_refs(&s, &s.layers[1]);
    CHECK(!nb_asked);
    *l = two;
    replace_missing_refs(&s, l);
    CHECK(nb_asked == 2);
    printf("ok\n");
    return 0;
}
