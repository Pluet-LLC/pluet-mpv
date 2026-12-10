// See test_demux_hysteresis.sh.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

#define MP_NOPTS_VALUE (-0x1p+63)
struct demux_queue { double last_ts; };
struct demux_stream {
    bool eager;
    void *reader_head;
    double base_ts;
    struct demux_queue *queue;
    uint64_t fw_bytes;
};
struct sh_stream { struct demux_stream *ds; };
struct demux_internal {
    bool hyst_active;
    double hyst_secs;
    size_t hyst_bytes;
    struct sh_stream **streams;
    int num_streams;
};
static uint64_t get_forward_buffered_bytes(struct demux_stream *ds)
{
    return ds->reader_head ? ds->fw_bytes : 0;
}

// Whether a packet taken from ds leaves the demuxer thread asleep.
static bool holds(struct demux_internal *in, struct demux_stream *ds)
{
#include "hyst_holds.inc"
    return hyst_holds;
}

int main(void)
{
    int head;
    struct demux_queue vq = {.last_ts = 110}, aq = {.last_ts = 109};
    struct demux_stream v = {.eager = true, .reader_head = &head, .base_ts = 100, .queue = &vq,
                             .fw_bytes = 90 << 20};
    struct demux_stream a = {.eager = true, .reader_head = &head, .base_ts = 100, .queue = &aq,
                             .fw_bytes = 2 << 20};
    struct sh_stream sv = {&v}, sa = {&a}, *st[2] = {&sv, &sa};
    struct demux_internal in = {.streams = st, .num_streams = 2};

    // No hysteresis (the default), or none active yet: every packet wakes.
    CHECK(!holds(&in, &v));
    in.hyst_secs = 5;
    CHECK(!holds(&in, &v));

    // The seconds alone: asleep while the stream has more than them queued.
    in.hyst_active = true;
    CHECK(holds(&in, &v) && holds(&in, &a));
    v.base_ts = 105.5;
    CHECK(!holds(&in, &v) && holds(&in, &a));
    v.base_ts = 100;

    // The bytes alone: asleep while more than them are queued ahead over all
    // streams, woken once they are down to the limit. (Before: asleep until
    // the stream had nothing left, as any queued time is above 0 seconds.)
    in.hyst_secs = 0;
    in.hyst_bytes = 32 << 20;
    CHECK(holds(&in, &v) && holds(&in, &a));
    v.fw_bytes = 31 << 20;                  // 33 MiB with the sound's
    CHECK(holds(&in, &v));
    v.fw_bytes = 30 << 20;                  // 32 MiB: at the limit
    CHECK(!holds(&in, &v) && !holds(&in, &a));
    v.fw_bytes = 1 << 20;
    CHECK(!holds(&in, &v));

    // Both: whichever is reached first.
    in.hyst_secs = 5;
    v.fw_bytes = 90 << 20;
    CHECK(holds(&in, &v));
    v.base_ts = 105.5;
    CHECK(!holds(&in, &v));
    v.base_ts = 100;
    v.fw_bytes = 1 << 20;
    CHECK(!holds(&in, &v));

    // A stream without a queue position, or not read eagerly, as before.
    v.fw_bytes = 90 << 20;
    v.reader_head = NULL;
    CHECK(!holds(&in, &v));
    v.reader_head = &head;
    v.eager = false;
    CHECK(!holds(&in, &v));

    printf("demux hysteresis: %s\n", failures ? "failed" : "ok");
    return failures != 0;
}
