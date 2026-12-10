// See test_ao_avfoundation_rebuild.sh.
#import <AVFoundation/AVFoundation.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define MPMIN(a, b) ((a) < (b) ? (a) : (b))
#define MP_ERR(...) ((void)0)
#define MP_WARN(...) ((void)0)
#define AVP_ES_HISTORY_BYTES 256

static int64_t CMTimeGetNanoseconds(CMTime time)
{
    return CMTimeConvertScale(time, 1000000000, kCMTimeRoundingMethod_Default).value;
}
#include "rebuild_defs.inc"

@interface Data : NSObject
@property int64_t currentOffset;
@end
@implementation Data
@end
@interface Req : NSObject
@property(retain) Data *dataRequest;
@end
@implementation Req
@end
@interface Loader : NSObject { @public NSMutableArray *requests; }
@end
@implementation Loader
@end
#define AVAssetResourceLoadingRequest Req

struct priv {
    Loader *loader;
    id item;
    int spdif_rate;
    bool spdif_reload_requested;
    uint8_t *es_buf;
    int es_size, es_len;
    int64_t es_head, es_pts, pulled_samples, es_dropped_ns;
    int64_t *es_marks;
    int es_marks_size, es_marks_pos, es_marks_num;
    int64_t es_marks_first;
    bool avp_rebuilt;
    int avp_rebuilds;
};
struct ao { struct priv *priv; int samplerate; };

static int64_t pos_ns;
static int released, made, pcm_fallbacks;
static int64_t avp_current_time_ns(struct ao *ao) { return pos_ns; }
static void spdif_reload(struct ao *ao) { pcm_fallbacks++; }
static void avp_release_item(struct ao *ao) { released++; }
static void avp_new_item(struct ao *ao) { made++; }

#include "rebuild.inc"

// E-AC-3 as ad_spdif gives it: IEC 61937 at four times the stream's rate.
#define RATE 48000
#define UNIT_NS 32000000LL
#define IEC_PER_UNIT (4 * 1536)

static uint8_t buf[1 << 20];
static int64_t marks[4096];
static struct priv p;
static struct ao ao = { &p, 4 * RATE };

// Access unit n: a size of its own, its number in every pair of bytes after
// the syncword (as the spdif muxer hands it over, in swapped pairs).
static int unit_size(int n) { return 64 + 2 * (n * 37 % 200); }

static void append(int n)
{
    uint8_t in[512];
    int size = unit_size(n);
    in[0] = 0x77;
    in[1] = 0x0b;
    for (int i = 2; i < size; i += 2) {
        in[i] = n & 0xff;
        in[i + 1] = n >> 8;
    }
    avp_append_es(&ao, in, size);
    p.pulled_samples += IEC_PER_UNIT;
}

// Whether the window holds exactly the access units from..to-1, the first at
// stream offset `at`.
static bool holds(int from, int to, int64_t at)
{
    if (p.es_head != at)
        return false;
    int off = 0;
    for (int n = from; n < to; n++) {
        if (off + unit_size(n) > p.es_len)
            return false;
        const uint8_t *u = p.es_buf + off;
        if (u[0] != 0x0b || u[1] != 0x77 || u[2] != (n >> 8) || u[3] != (n & 0xff))
            return false;
        off += unit_size(n);
    }
    return off == p.es_len;
}

static void open_(int ring, int units)
{
    p = (struct priv){ .loader = [Loader new], .item = @"item", .spdif_rate = RATE, .es_buf = buf,
                       .es_size = sizeof(buf), .es_marks = marks, .es_marks_size = ring };
    p.loader->requests = [NSMutableArray new];
    pos_ns = 0;
    released = made = 0;
    for (int n = 0; n < units; n++)
        append(n);
}

// A request standing at the write head, as the player's does.
static void reader_at_head(void)
{
    Req *r = [Req new];
    r.dataRequest = [Data new];
    r.dataRequest.currentOffset = p.es_head + p.es_len;
    [p.loader->requests removeAllObjects];
    [p.loader->requests addObject:r];
}

static int64_t offset_of(int n)
{
    int64_t off = 0;
    for (int i = 0; i < n; i++)
        off += unit_size(i);
    return off;
}

int main(void)
{
    @autoreleasepool {
        // 300 access units (9.6 s), the playhead 3.21 s in, inside unit 100.
        open_(1024, 300);
        CHECK(AVP_BURST_NS(&p) == UNIT_NS && p.es_pts == 300 * UNIT_NS && holds(0, 300, 0));
        CHECK(avp_mark(&p, 0) == 0 && avp_mark(&p, 100) == offset_of(100));
        CHECK(avp_mark(&p, 300) == p.es_len && avp_mark(&p, 301) == -1);
        CHECK(avp_written_ns(&ao) == p.es_pts);

        // The reader is at the write head, and the history bound is far
        // behind the playhead's access unit: the window keeps the stream
        // from that one on (it kept only the bound).
        pos_ns = 3210000000LL;
        reader_at_head();
        avp_trim_window(&ao);
        CHECK(holds(100, 300, offset_of(100)));
        CHECK(avp_mark(&p, 99) == -1 && avp_mark(&p, 100) == offset_of(100));
        // Further on it follows the playhead, and never passes it.
        pos_ns = 3232000000LL;
        avp_trim_window(&ao);
        CHECK(holds(101, 300, offset_of(101)));
        pos_ns = 3210000000LL;
        avp_trim_window(&ao);
        CHECK(holds(101, 300, offset_of(101)));

        // A new item from the playhead: the unit it had not begun (101, at
        // 3.232 s) is offset 0 and time 0, and the counts moved with it.
        int64_t clock_before = avp_written_ns(&ao) - pos_ns;
        CHECK(avp_rebuild_item(&ao));
        CHECK(released == 1 && made == 1 && p.avp_rebuilt && p.avp_rebuilds == 1);
        CHECK(holds(101, 300, 0) && p.es_pts == 199 * UNIT_NS);
        CHECK(avp_mark(&p, 0) == 0 && avp_mark(&p, 1) == unit_size(101));
        CHECK(avp_mark(&p, 199) == p.es_len && p.es_marks_num == 199);
        CHECK(avp_written_ns(&ao) == p.es_pts);
        // mpv's clock is what was written less the playhead (now 0): it goes
        // on from where it stood, later by what was left of the unit.
        int64_t step = clock_before - avp_written_ns(&ao);
        CHECK(step == 101 * UNIT_NS - 3210000000LL && step >= 0 && step < UNIT_NS);
        // The stream goes on in the new item's counts.
        append(300);
        CHECK(holds(101, 301, 0) && avp_mark(&p, 199) == p.es_len - unit_size(300));
        CHECK(avp_written_ns(&ao) == p.es_pts && p.es_pts == 200 * UNIT_NS);
        // And once more, from a playhead on an access unit's start.
        pos_ns = 10 * UNIT_NS;
        CHECK(avp_rebuild_item(&ao) && holds(111, 301, 0) && p.avp_rebuilds == 2);
        CHECK(p.es_pts == 190 * UNIT_NS && avp_written_ns(&ao) == p.es_pts);

        // A playhead at the end of what was fed: an empty window, which the
        // stream fills from offset 0.
        pos_ns = p.es_pts;
        CHECK(avp_rebuild_item(&ao) && p.es_len == 0 && p.es_pts == 0 && p.es_marks_num == 0);
        append(301);
        CHECK(holds(301, 302, 0) && avp_mark(&p, 0) == 0);

        // Access units the stream dropped (never appended) are not time of
        // the item's: the counts still agree after a new item.
        open_(1024, 50);
        p.pulled_samples += 3 * IEC_PER_UNIT;
        p.es_dropped_ns += 3 * UNIT_NS;
        pos_ns = 20 * UNIT_NS + 1;
        CHECK(avp_rebuild_item(&ao) && holds(21, 50, 0));
        CHECK(avp_written_ns(&ao) == p.es_pts && p.es_pts == 29 * UNIT_NS);

        // The ring of marks wrapped (more fed ahead than it was sized for):
        // the oldest are forgotten, the rest still found, also across the
        // wrap.
        open_(64, 100);
        CHECK(p.es_marks_first == 36 && p.es_marks_num == 64);
        CHECK(avp_mark(&p, 35) == -1 && avp_mark(&p, 36) == offset_of(36));
        CHECK(avp_mark(&p, 99) == offset_of(99) && avp_mark(&p, 100) == p.es_len);
        // A playhead before them: no new item can be made, and nothing is
        // touched.
        pos_ns = 10 * UNIT_NS;
        struct priv was = p;
        CHECK(!avp_rebuild_item(&ao) && released == 0 && made == 0);
        CHECK(!memcmp(&was, &p, sizeof(p)) && holds(0, 100, 0));
        // One among them: made, with the marks that are left.
        pos_ns = 70 * UNIT_NS - 5;
        CHECK(avp_rebuild_item(&ao) && holds(70, 100, 0));
        CHECK(avp_mark(&p, 0) == 0 && avp_mark(&p, 29) == p.es_len - unit_size(99));
        for (int n = 100; n < 200; n++)
            append(n);
        CHECK(avp_mark(&p, p.es_marks_first) == offset_of(p.es_marks_first + 70) - offset_of(70));

        // The window's bytes from the playhead on were dropped some other
        // way: no new item.
        open_(1024, 100);
        memmove(p.es_buf, p.es_buf + offset_of(50), p.es_len - offset_of(50));
        p.es_len -= offset_of(50);
        p.es_head = offset_of(50);
        pos_ns = 40 * UNIT_NS;
        CHECK(!avp_rebuild_item(&ao) && released == 0);
        pos_ns = 50 * UNIT_NS;
        CHECK(avp_rebuild_item(&ao) && holds(50, 100, 0));

        // Without an item (stopped) there is none to make anew.
        open_(1024, 10);
        p.item = nil;
        CHECK(!avp_rebuild_item(&ao));
        CHECK(pcm_fallbacks == 0);
    }
    printf("ao_avfoundation new item for a stalled stream: ok\n");
    return 0;
}
