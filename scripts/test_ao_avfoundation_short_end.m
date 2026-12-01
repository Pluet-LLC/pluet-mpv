// See test_ao_avfoundation_short_end.sh.
#import <AVFoundation/AVFoundation.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define MPMIN(a, b) ((a) < (b) ? (a) : (b))
#define MP_ERR(...) ((void)0)
#define MP_VERBOSE(...) ((void)0)
#define MP_TRACE(...) ((void)0)
#define AVP_ES_HISTORY_BYTES 4096
#define AVP_SCHEDULE_NS 50000000LL
#define AVP_START_GRACE_NS 2000000000LL
#define AVP_START_MIN_NS 1000000000LL
enum { AVP_START_PLAYER, AVP_START_CLOCK, AVP_START_JOIN };

@interface Data : NSObject
@property int64_t requestedOffset, requestedLength, currentOffset;
@property bool requestsAllDataToEndOfResource;
- (void)respondWithData:(NSData *)d;
@end
@implementation Data
@synthesize requestedOffset, requestedLength, currentOffset, requestsAllDataToEndOfResource;
- (void)respondWithData:(NSData *)d { self.currentOffset += d.length; }
@end
@interface Req : NSObject
@property(retain) Data *dataRequest;
@property int ended; // 1 finished, 2 refused
- (void)finishLoading;
- (void)finishLoadingWithError:(NSError *)e;
@end
@implementation Req
- (void)finishLoading { self.ended = 1; }
- (void)finishLoadingWithError:(NSError *)e { self.ended = 2; }
@end
@interface Loader : NSObject { @public NSMutableArray *requests; }
@end
@implementation Loader
@end
static CMTime CMTimeFromNanoseconds(int64_t ns) { return CMTimeMake(ns, 1000000000); }
@interface Item : NSObject
@property AVPlayerItemStatus status;
@end
@implementation Item
@end
@interface Player : NSObject
@property AVPlayerStatus status;
@property int starts;
- (void)setRate:(float)r time:(CMTime)t atHostTime:(CMTime)h;
@end
@implementation Player
- (void)setRate:(float)r time:(CMTime)t atHostTime:(CMTime)h { self.starts++; }
@end
#define AVAssetResourceLoadingRequest Req
#define AVAssetResourceLoadingDataRequest Data

struct priv {
    Loader *loader;
    Item *item;
    Player *player;
    uint8_t *es_buf;
    int es_len;
    int64_t es_head, es_pts, avp_start_deadline, avp_clock0, avp_sched_at, avp_sched_item;
    bool avp_eof, avp_start_plain, avp_rate_applied;
    int opt_compressed_start;
};
struct ao { struct priv *priv; };
static int64_t now_ns = 100000000000LL;
static int64_t mp_time_ns(void) { return now_ns; }

#include "short_end.inc"

static uint8_t buf[1 << 16];
static struct priv p;
static struct ao ao = { &p };

static Req *request(int64_t off, bool all, int64_t len)
{
    Req *r = [Req new];
    r.dataRequest = [Data new];
    r.dataRequest.requestedOffset = r.dataRequest.currentOffset = off;
    r.dataRequest.requestedLength = len;
    r.dataRequest.requestsAllDataToEndOfResource = all;
    [p.loader->requests addObject:r];
    return r;
}

static void open_(int bytes, double seconds, bool eof)
{
    p = (struct priv){ .loader = [Loader new], .item = [Item new], .player = [Player new], .es_buf = buf,
                       .es_len = bytes, .es_pts = seconds * 1e9, .avp_eof = eof };
    p.loader->requests = [NSMutableArray new];
    p.item.status = AVPlayerItemStatusReadyToPlay;
    p.player.status = AVPlayerStatusReadyToPlay;
}

int main(void)
{
    @autoreleasepool {
        // All of a short stream that ended: the request is over. The probe past
        // it is refused as ever.
        open_(1000, 1.2, true);
        Req *r = request(0, true, INT32_MAX), *probe = request(192348160, true, 1000);
        avp_serve_requests(&ao);
        CHECK(r.ended == 1 && r.dataRequest.currentOffset == 1000 && probe.ended == 2);
        CHECK(p.loader->requests.count == 0);
        // and again at the end of it
        r = request(1000, true, INT32_MAX);
        avp_serve_requests(&ao);
        CHECK(r.ended == 1);

        // More is to come, or the player plays: it stays open.
        open_(1000, 1.2, false);
        r = request(0, true, INT32_MAX);
        avp_serve_requests(&ao);
        CHECK(!r.ended && r.dataRequest.currentOffset == 1000);
        p.avp_eof = true;
        p.avp_start_deadline = -1;
        avp_serve_requests(&ao);
        CHECK(!r.ended && p.loader->requests.count == 1);
        // It ends while the player still waits for its start.
        p.avp_start_deadline = now_ns + 1;
        avp_serve_requests(&ao);
        CHECK(r.ended == 1);

        // A request for a part is over with it, as before.
        open_(1000, 1.2, false);
        r = request(0, false, 2);
        avp_serve_requests(&ao);
        CHECK(r.ended == 1 && r.dataRequest.currentOffset == 2);

        // A start at a time: of less than half a second only when that is all.
        for (int eof = 0; eof < 2; eof++) {
            open_(1000, 0.3, eof);
            p.opt_compressed_start = AVP_START_CLOCK;
            CHECK(avp_schedule_start(&ao, now_ns));
            CHECK(p.player.starts == eof && p.avp_rate_applied == eof);
        }
        // Nothing is left to join.
        open_(1000, 0.3, true);
        p.opt_compressed_start = AVP_START_JOIN;
        p.avp_clock0 = now_ns - 1000000000LL;
        CHECK(!avp_schedule_start(&ao, now_ns) && p.avp_start_plain && !p.player.starts);
        // The default is left to the player.
        open_(1000, 0.3, true);
        CHECK(!avp_schedule_start(&ao, now_ns) && !p.player.starts);
        printf("ao_avfoundation short end: ok\n");
    }
    return 0;
}
