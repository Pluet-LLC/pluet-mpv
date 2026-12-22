// A disc's title plays to its last frame, however far the reader is ahead
// (mpv 0440). See test_disc_end.sh.
//   disc_end <url> <seconds of the film> <case>
#include <math.h>
#include <mpv/client.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static mpv_handle *h;
static double film, pos = -1, high = -1;
static int ended = -1, eofs, edition = -1, edition_early, failures;
static long long titles[8];
static int num_titles, last_title;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

#define CHECK(c, f, ...) do { if (!(c)) { failures++; printf("  FAIL %s: " f "\n", #c, ##__VA_ARGS__); } } while (0)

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

// The skip-... cases: played from the start with no skip before, the way an
// app does it (--keep-open, exact seeks, some ten seconds of sound ahead), and
// then a skip in the last seconds, which the reader has long been through. A
// disc that has stopped is started over for it: a counter libdvdnav tells a
// move by starts over too, so what came before a skip matters, and with a film
// of one chapter nothing else tells.
static void command(const char *c)
{
    printf("  at %.2f, %s\n", pos, c);
    mpv_command_string(h, c);
}

static void skip(const char *what)
{
    double to = film - 14;
    if (!strcmp(what, "replay") || !strcmp(what, "title")) {
        for (int n = 0; n < 2 * (film + 10) && !eofs; n++)
            play(0.5);
        CHECK(eofs == 1 && high >= film - 0.2, "the end is told %d times, at %.2f", eofs, high);
    } else {
        for (int n = 0; n < 20 * (film + 10) && pos < film - 4; n++)
            play(0.05);
        CHECK(!eofs, "the end is told at %.2f", pos);
    }
    int told = eofs;
    if (!strcmp(what, "beyond")) {
        command("seek 1000 absolute+exact");
        play(1.5);
        CHECK(eofs == 1, "past the end, the end is told %d times", eofs);
        told = eofs;
    } else if (!strcmp(what, "twice")) {
        command("seek -3 relative+exact");
    } else if (!strcmp(what, "paused")) {
        command("set pause yes");
        play(0.5);
    } else if (!strcmp(what, "far")) {
        to = 0; // thirty seconds back, from here
    } else if (!strcmp(what, "chapter")) {
        to = 0; // two chapters back, from the third
    }
    if (!strcmp(what, "title")) {
        to = 0;
        command("set edition 0");
        high = -1;
        play(0.5);
    } else if (!strcmp(what, "chapter")) {
        command("add chapter -2");
        high = -1;
        play(0.5);
    } else {
        seek(to);
    }
    if (!strcmp(what, "paused")) {
        double at = pos;
        play(1);
        CHECK(fabs(pos - at) < 0.05, "it moved from %.2f to %.2f while paused", at, pos);
    }
    // (Told the end, --keep-open paused it.)
    mpv_set_property_string(h, "pause", "no");
    play(2.5);
    CHECK(pos > to + 1.5 && pos < to + 6, "2.5 s on from %.2f it is at %.2f", to, pos);
    CHECK(eofs == told && ended < 0, "the end is told right after the skip (at %.2f)", pos);
    for (int n = 0; n < 2 * (film + 10) && eofs == told; n++)
        play(0.5);
    play(1);
    printf("  the film to %.2f of %.2f, the end told %d times\n", high, film, eofs);
    CHECK(high >= film - 0.2, "the film stops at %.2f of %.2f", high, film);
    CHECK(eofs == told + 1, "the end is told %d times after the skip", eofs - told);
    CHECK(!edition_early && edition == last_title, "title %d", edition);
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
    bool app = !strncmp(what, "skip-", 5);
    if (app) {
        mpv_set_option_string(h, "keep-open", "yes");
        mpv_set_option_string(h, "audio-spdif", "ac3");
        // (The core holds as much again.)
        mpv_set_option_string(h, "ao-null-buffer", "5");
        // A skip into what is read already, kept on the storage as apps keep
        // it, and one with nothing kept: a disc is asked in both.
        if (!strcmp(what, "skip-disk")) {
            CHECK(mpv_set_option_string(h, "cache-on-disk", "yes") >= 0 &&
                  mpv_set_option_string(h, "demuxer-cache-dir", getenv("DISC_END_DIR")) >= 0 &&
                  mpv_set_option_string(h, "demuxer-seekable-cache", "yes") >= 0 &&
                  mpv_set_option_string(h, "cache-secs", "120") >= 0, "the cache's options");
        } else if (!strcmp(what, "skip-nocache")) {
            mpv_set_option_string(h, "cache", "no");
        }
    }
    if (mpv_initialize(h) < 0)
        return 2;
    mpv_observe_property(h, 0, "eof-reached", MPV_FORMAT_FLAG);
    mpv_observe_property(h, 0, "current-edition", MPV_FORMAT_INT64);
    mpv_command(h, (const char *[]){"loadfile", argv[1], NULL});
    play(1.5);
    CHECK(pos > 0, "it doesn't play (%.2f)", pos);
    if (app) {
        // (The disc that goes on to its second title ends with that.)
        last_title = strstr(argv[1], "next.iso") != NULL;
        skip(what + 5);
        mpv_terminate_destroy(h);
        printf("  %s\n", failures ? "FAILED" : "passed");
        return failures != 0;
    }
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
