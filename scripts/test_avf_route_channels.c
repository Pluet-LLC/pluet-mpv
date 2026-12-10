// See test_avf_route_channels.sh.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "avf_route.inc"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define S 1000000000LL

int main(void)
{
    struct avf_route_again r = {0};
    int64_t now = 100 * S;

    // A 5.1 film opened while the HDMI route said 2: the route offers 8 a
    // moment later. PCM asks for its own 6.
    CHECK(avf_route_ask_again(&r, 2, 8, 6, false, now) == 6, "PCM: 6 of the 8 offered");
    // The route followed: nothing more to ask.
    CHECK(avf_route_ask_again(&r, 6, 8, 6, false, now + S) == 0, "sound that has its channels is left alone");
    // It offers 6 where 8 were wanted (7.1 PCM): the 6 are asked for.
    r = (struct avf_route_again){0};
    CHECK(avf_route_ask_again(&r, 2, 6, 8, false, now) == 6, "PCM: what is offered, if fewer than wanted");
    // Nothing more than in use is offered: never asked.
    r = (struct avf_route_again){0};
    CHECK(avf_route_ask_again(&r, 2, 2, 6, false, now) == 0, "a route with only that many");
    CHECK(avf_route_ask_again(&r, 6, 2, 6, false, now) == 0, "fewer offered than in use");
    CHECK(r.at_ns == 0, "and nothing is noted for it");
    // More channels in use than wanted (a stereo stream on a route left at
    // 8): the sound is fine, the session is left alone.
    CHECK(avf_route_ask_again(&r, 8, 8, 2, false, now) == 0, "more in use than wanted");
    CHECK(avf_route_ask_again(&r, 2, 8, 2, false, now) == 0, "stereo on a route that offers 8");
    // Unknown number in use (no route): not asked.
    CHECK(avf_route_ask_again(&r, 0, 8, 6, false, now) == 0, "no output");

    // A stream the system decodes wants all the route offers (8 at most).
    r = (struct avf_route_again){0};
    CHECK(avf_route_ask_again(&r, 2, 6, 8, true, now) == 6, "passthrough: all 6 offered");
    CHECK(avf_route_ask_again(&r, 6, 8, 8, true, now + S) == 8, "and the 8 offered after that");
    CHECK(avf_route_ask_again(&r, 8, 8, 8, true, now + 2 * S) == 0, "then it has them");
    r = (struct avf_route_again){0};
    CHECK(avf_route_ask_again(&r, 2, 12, 8, true, now) == 12, "passthrough: all a route offers");

    // A route that does not take the number: the same question is not put at
    // every notification (the asking may cause one), but again after a while,
    // and at once when the route offers something else.
    r = (struct avf_route_again){0};
    CHECK(avf_route_ask_again(&r, 2, 8, 6, false, now) == 6, "asked");
    CHECK(avf_route_ask_again(&r, 2, 8, 6, false, now + S / 100) == 0, "not again 10 ms later");
    CHECK(avf_route_ask_again(&r, 2, 8, 6, false, now + 4 * S) == 0, "nor 4 s later");
    CHECK(avf_route_ask_again(&r, 2, 6, 6, false, now + 4 * S) == 6, "at once for another offer");
    CHECK(avf_route_ask_again(&r, 2, 6, 6, false, now + 5 * S) == 0, "which is noted too");
    CHECK(avf_route_ask_again(&r, 2, 6, 6, false, now + 4 * S + AVF_ROUTE_AGAIN_NS) == 6, "again after the wait");

    printf(failures ? "%d FAILED\n" : "avf route channels: ok\n", failures);
    return failures ? 1 : 0;
}
