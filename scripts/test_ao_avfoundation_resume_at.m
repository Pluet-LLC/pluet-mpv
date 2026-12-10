// See test_ao_avfoundation_resume_at.sh.
#import <AVFoundation/AVFoundation.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define MPCLAMP(a, lo, hi) ((a) < (lo) ? (lo) : (a) > (hi) ? (hi) : (a))
#define MP_VERBOSE(...) ((void)0)
#define AVP_SCHEDULE_NS 50000000LL
#define AVP_RESUME_CHECK_NS 250000000LL
enum { AVP_START_PLAYER, AVP_START_CLOCK, AVP_START_JOIN };

static CMTime CMTimeFromNanoseconds(int64_t ns) { return CMTimeMake(ns, 1000000000); }
@interface Item : NSObject
@property AVPlayerItemStatus status;
@end
@implementation Item
@end
@interface Player : NSObject
@property AVPlayerStatus status;
@property int plain, timed;
@property CMTime time, host;
- (void)setRate:(float)r;
- (void)setRate:(float)r time:(CMTime)t atHostTime:(CMTime)h;
@end
@implementation Player
- (void)setRate:(float)r { self.plain++; }
- (void)setRate:(float)r time:(CMTime)t atHostTime:(CMTime)h { self.timed++; self.time = t; self.host = h; }
@end

struct priv {
    Item *item;
    Player *player;
    int64_t avp_start_deadline, avp_clock0, avp_sched_at, avp_sched_item;
    int64_t avp_resume_check, avp_resume_item;
    bool avp_playing, avp_start_plain, avp_interrupted;
    int opt_compressed_start;
    double opt_compressed_resume_ahead;
};
struct ao { struct priv *priv; };
static int64_t now_ns = 100000000000LL;
static int64_t mp_time_ns(void) { return now_ns; }
static int64_t pos_ns;
static int64_t avp_current_time_ns(struct ao *ao) { return pos_ns; }
static int64_t avp_written_ns(struct ao *ao) { return 60000000000LL; }

#include "resume_at.inc"

static struct priv p;
static struct ao ao = { &p };

// A paused item that was playing, 7 s in.
static void open_(double ahead)
{
    p = (struct priv){ .item = [Item new], .player = [Player new], .avp_start_deadline = -1,
                       .avp_playing = true, .opt_compressed_resume_ahead = ahead };
    p.item.status = AVPlayerItemStatusReadyToPlay;
    p.player.status = AVPlayerStatusReadyToPlay;
    pos_ns = 7000000000LL;
}

int main(void)
{
    @autoreleasepool {
        const int64_t t0 = now_ns, ms = 1000000;
        // The default: the rate, as a resume always was; the clock is the playhead.
        open_(0);
        avp_resume(&ao);
        CHECK(p.player.plain == 1 && p.player.timed == 0 && !p.avp_sched_at && !p.avp_resume_check);
        CHECK(avp_clock_position_ns(&ao) == pos_ns);
        now_ns = t0 + 1000 * ms;
        avp_check_resume(&ao, now_ns);
        CHECK(p.player.plain == 1);

        // An item whose start is still watched, or that is not ready: the same.
        now_ns = t0;
        open_(0.1);
        p.avp_start_deadline = t0 + 2000 * ms;
        avp_resume(&ao);
        CHECK(p.player.plain == 1 && p.player.timed == 0 && !p.avp_resume_check);
        open_(0.1);
        p.item.status = AVPlayerItemStatusUnknown;
        avp_resume(&ao);
        CHECK(p.player.plain == 1 && p.player.timed == 0 && !p.avp_resume_check);

        // Set for a time: the item's own time (an invalid one asks for it),
        // 0.1 s of host time ahead. mpv's clock counts down to it, goes on
        // from it, and is the playhead again 50 ms later.
        open_(0.1);
        CMTime host = CMClockGetTime(CMClockGetHostTimeClock());
        avp_resume(&ao);
        CHECK(p.player.plain == 0 && p.player.timed == 1 && !CMTIME_IS_VALID(p.player.time));
        double lead = CMTimeGetSeconds(CMTimeSubtract(p.player.host, host));
        CHECK(lead >= 0.1 && lead < 0.15);
        CHECK(p.avp_sched_at == t0 + 100 * ms && p.avp_sched_item == pos_ns);
        CHECK(avp_clock_position_ns(&ao) == pos_ns - 100 * ms);
        now_ns = t0 + 60 * ms;
        CHECK(avp_clock_position_ns(&ao) == pos_ns - 40 * ms);
        now_ns = t0 + 120 * ms;
        CHECK(avp_clock_position_ns(&ao) == pos_ns + 20 * ms);
        now_ns = t0 + 150 * ms;
        pos_ns += 48 * ms;
        CHECK(avp_clock_position_ns(&ao) == pos_ns);
        // The playhead moved: nothing more is done.
        avp_check_resume(&ao, now_ns);
        CHECK(p.avp_resume_check);
        now_ns = t0 + 350 * ms;
        avp_check_resume(&ao, now_ns);
        CHECK(!p.avp_resume_check && p.player.plain == 0 && p.player.timed == 1);

        // It did not move: the rate is set plainly, once.
        now_ns = t0;
        open_(0.1);
        avp_resume(&ao);
        now_ns = t0 + 349 * ms;
        avp_check_resume(&ao, now_ns);
        CHECK(p.player.plain == 0);
        now_ns = t0 + 350 * ms;
        avp_check_resume(&ao, now_ns);
        CHECK(p.player.plain == 1 && !p.avp_resume_check);
        now_ns = t0 + 600 * ms;
        avp_check_resume(&ao, now_ns);
        CHECK(p.player.plain == 1 && p.player.timed == 1);
        // Not during an interruption, which holds the player on purpose.
        now_ns = t0;
        open_(0.1);
        avp_resume(&ao);
        p.avp_interrupted = true;
        now_ns = t0 + 400 * ms;
        avp_check_resume(&ao, now_ns);
        CHECK(p.player.plain == 0 && !p.avp_resume_check);
    }
    printf("ao_avfoundation resume at a time: ok\n");
    return 0;
}
