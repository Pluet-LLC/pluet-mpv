// A disc's title plays to its last frame, however far the reader is ahead
// (mpv 0440). See test_disc_end.sh.
//   disc_end <url> <seconds of the film> <case>
#include <mpv/client.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static mpv_handle *h;
static double film, pos = -1, high = -1;
static int ended = -1, eofs, edition = -1, edition_early, failures;
static long long titles[8];
static int num_titles;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

#define CHECK(c, ...) do { if (!(c)) { failures++; printf("  FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } } while (0)

// Plays on for some seconds, or until the file ends.
static void play(double secs)
{
    for (double until = now() + secs; now() < until && ended < 0;) {
        mpv_event *ev = mpv_wait_event(h, 0.01);
        if (ev->event_id == MPV_EVENT_END_FILE)
            ended = ((mpv_event_end_file *)ev->data)->reason;
        if (ev->event_id == MPV_EVENT_PROPERTY_CHANGE) {
            mpv_event_property *p = ev->data;
            if (!strcmp(p->name, "eof-reached") && p->format == MPV_FORMAT_FLAG)
                eofs += *(int *)p->data;
            if (!strcmp(p->name, "current-edition") && p->format == MPV_FORMAT_INT64) {
                edition = *(int64_t *)p->data;
                if (num_titles < 8)
                    titles[num_titles++] = edition;
                // The film is title 0: nothing else shows before its end.
                if (edition != 0 && high < film - 0.2)
                    edition_early++;
            }
        }
        double t;
        if (mpv_get_property(h, "time-pos", MPV_FORMAT_DOUBLE, &t) >= 0) {
            pos = t;
            if (edition == 0 && t > high)
                high = t;
        }
    }
}

static void seek(double to)
{
    char s[32];
    snprintf(s, sizeof(s), "%.2f", to);
    printf("  at %.2f, seek to %s\n", pos, s);
    mpv_command(h, (const char *[]){"seek", s, "absolute+exact", NULL});
    high = -1;
    // (The place the seek asks for is told at once; wait for the picture.)
    for (int n = 0; n < 500; n++) {
        mpv_event *ev = mpv_wait_event(h, 0.01);
        if (ev->event_id == MPV_EVENT_PLAYBACK_RESTART)
            break;
        if (ev->event_id == MPV_EVENT_END_FILE) {
            ended = ((mpv_event_end_file *)ev->data)->reason;
            break;
        }
    }
    play(0.3);
    CHECK(pos > to - 0.1 && pos < to + 1.5, "the seek to %.2f is at %.2f", to, pos);
}

int main(int argc, char **argv)
{
    if (argc < 4)
        return 2;
    film = atof(argv[2]);
    const char *what = argv[3];
    printf("%s\n", what);
    h = mpv_create();
    const char *o[][2] = {
        {"config", "no"}, {"vo", "null"}, {"hwdec", "no"}, {"ao", "null"},
        // As much as an output for Dolby Digital sent as it is holds, which
        // is what takes the reader past the end that far before the picture.
        {"ao-null-buffer", "10"}, {"cache", "yes"}, {"demuxer-readahead-secs", "30"},
        {"stream-network-retry", "20"}, {"log-file", getenv("DISC_END_LOG")}};
    for (unsigned n = 0; n < sizeof(o) / sizeof(o[0]); n++) {
        if (o[n][1] && mpv_set_option_string(h, o[n][0], o[n][1]) < 0)
            CHECK(0, "option %s", o[n][0]);
    }
    if (mpv_initialize(h) < 0)
        return 2;
    mpv_observe_property(h, 0, "eof-reached", MPV_FORMAT_FLAG);
    mpv_observe_property(h, 0, "current-edition", MPV_FORMAT_INT64);
    mpv_command(h, (const char *[]){"loadfile", argv[1], NULL});
    play(1.5);
    CHECK(pos > 0, "it doesn't play (%.2f)", pos);
    if (!strcmp(what, "near")) {
        seek(film - 4);
    } else if (!strcmp(what, "tail")) {
        // Into the stretch the disc has left already, and back out of it.
        seek(film - 5);
        play(1.5);
        seek(3);
        play(1);
        CHECK(edition == 0, "title %d after the seek back", edition);
        seek(film - 3);
    } else if (!strcmp(what, "sound")) {
        // Another sound track once the disc is through: it has nothing more
        // to give, and the end comes all the same.
        seek(film - 5);
        play(1.5);
        mpv_command(h, (const char *[]){"set", "aid", "2", NULL});
    }
    double t0 = now();
    play(film + 30);
    printf("  the film to %.2f of %.2f, last at %.2f, ended (%d) after %.1f s\n",
           high, film, pos, ended, now() - t0);
    CHECK(high >= film - 0.2, "the film stops at %.2f of %.2f", high, film);
    CHECK(!edition_early, "another title before the film's end");
    CHECK(ended == MPV_END_FILE_REASON_EOF, "end reason %d", ended);
    int want = !strcmp(what, "next") ? 2 : 1;
    CHECK(num_titles == want, "%d titles", num_titles);
    if (!strcmp(what, "next"))
        CHECK(edition == 1 && pos > 5.8, "title %d to %.2f", edition, pos);
    mpv_terminate_destroy(h);
    printf("  %s\n", failures ? "FAILED" : "passed");
    return failures != 0;
}
