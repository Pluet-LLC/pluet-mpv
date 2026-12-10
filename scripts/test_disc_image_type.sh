#!/usr/bin/env bash
# disc://<address> (patch 0315) opens a Blu-ray or DVD image through mpv's
# streams, but the stream is stream_info_disc_image ("disc_image"), and the
# demuxers and the player told a disc by the stream's info->name ("bd",
# "bdmv/bluray", "dvdnav", "ifo_dvdnav"): an image played as a plain file to
# demux_disc (no BD timestamp handling, no DVD subtitle palette, no nav
# state), demux_lavf (no DVD/BD timestamp rules) and the player (no disc
# menu, no BD-J pumping, no --bluray-angle). The image now carries the disc
# it holds (stream->disc_type) and those checks go by stream_kind_name().
#
# Compiles stream_kind_name() (stream/stream.c), disc_nav_get_stream()
# (player/discnav.c) and demux_disc's naming of the disc kind out of the
# patched tree and checks them with a bd://, a dvd://, a disc:// image of
# each kind and a plain file; then checks that no disc check in demux/ or
# player/ reads info->name any more, and that disc_image_open() names each
# kind as the stream that opens it from a path is named.
# Usage: test_disc_image_type.sh [patched-mpv]
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi

python3 - "$source_dir" <<'PY'
import re
import sys
from pathlib import Path

root = Path(sys.argv[1])
failures = []
names = ("bd", "bdnav", "bdmv/bluray", "dvdnav", "ifo_dvdnav")
# A disc check is a comparison of info->name with a disc stream's name; each
# such check must go through stream_kind_name(), which knows disc images.
for sub in ("demux", "player", "stream", "common", "filters", "video", "audio", "sub"):
    for path in sorted((root / sub).rglob("*.c")):
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        for n, line in enumerate(lines):
            if "info->name" not in line:
                continue
            near = "\n".join(lines[max(0, n - 2):n + 4])
            if any(f'"{name}"' in near for name in names) and ".name =" not in line:
                failures.append(f"{path.relative_to(root)}:{n + 1}: a disc check reads info->name: {line.strip()}")

# disc_image_open() names each kind as the stream that opens it from a path.
def info_name(path, var):
    text = (root / path).read_text(encoding="utf-8")
    m = re.search(r"const stream_info_t " + var + r" = \{\s*\.name = \"([^\"]+)\"", text)
    if not m:
        failures.append(f"{path}: {var} has no name")
        return None
    return m.group(1)

bd = info_name("stream/stream_bluray.c", "stream_info_bluray")
dvd = info_name("stream/stream_dvdnav.c", "stream_info_dvdnav")
image = (root / "stream/stream_disc_image.c").read_text(encoding="utf-8")
for opener, name in (("mp_bluray_open_image", bd), ("mp_dvdnav_open_image", dvd)):
    m = re.search(re.escape(opener) + r"\(s, image\) == STREAM_OK\) \{(.*?)\n    \}", image, re.S)
    if not m:
        failures.append(f"disc_image_open() does not open with {opener}()")
    elif name and f's->disc_type = "{name}";' not in m.group(1):
        failures.append(f"disc_image_open() does not name an image {opener}() opens \"{name}\"")

for f in failures:
    print("FAIL:", f)
if failures:
    sys.exit(1)
print("disc image type: structure ok")
PY

E="$root/scripts/extract.py"
inc="$workdir/disc_type.inc"
python3 "$E" symbol "$source_dir/stream/stream.c" "$inc" --fn stream_kind_name --return "const char *"
python3 "$E" symbol "$source_dir/player/discnav.c" "$inc" --append --fn disc_nav_get_stream
# demux_disc's open: from the kind's name to the flags it sets.
echo "static void disc_kind(struct priv *p, struct demuxer *demuxer) {" >> "$workdir/kind.inc"
echo "    struct { const char *force_format; } params = {0}; (void)params;" >> "$workdir/kind.inc"
python3 "$E" range "$source_dir/demux/demux_disc.c" "$workdir/kind.body" \
    --first "const char *sname = stream_kind_name(demuxer->stream);" --last "char *t = NULL;"
cat "$workdir/kind.body" >> "$workdir/kind.inc"
echo "}" >> "$workdir/kind.inc"
cat "$workdir/kind.inc" >> "$inc"

cat > "$workdir/test.c" <<'C'
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

typedef struct stream_info_st { const char *name; } stream_info_t;
typedef struct stream {
    const stream_info_t *info;
    const char *disc_type;
} stream_t;
struct demuxer { struct stream *stream; };
struct MPContext { struct demuxer *demuxer; };
struct priv { bool is_dvd, is_dvda, is_cdda, is_bd; };

#include "disc_type.inc"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: "); printf(__VA_ARGS__); \
    printf("\n"); } } while (0)

static void check(const char *what, const char *info_name, const char *disc_type, bool bd, bool dvd)
{
    stream_info_t info = {info_name};
    struct stream s = {info_name ? &info : NULL, disc_type};
    struct demuxer d = {&s};
    struct MPContext mpctx = {&d};
    struct priv p = {0};
    disc_kind(&p, &d);
    CHECK(p.is_bd == bd && p.is_dvd == dvd, "%s: demux_disc sees bd=%d dvd=%d, not bd=%d dvd=%d",
          what, p.is_bd, p.is_dvd, bd, dvd);
    CHECK((disc_nav_get_stream(&mpctx) == &s) == (bd || dvd), "%s: the player %s it as a disc", what,
          bd || dvd ? "does not take" : "takes");
}

int main(void)
{
    check("bd://", "bd", NULL, true, false);
    check("a BDMV folder", "bdmv/bluray", NULL, true, false);
    check("dvd://", "dvdnav", NULL, false, true);
    check("a disc:// Blu-ray image", "disc_image", "bd", true, false);
    check("a disc:// DVD image", "disc_image", "dvdnav", false, true);
    check("a plain file", "file", NULL, false, false);
    check("a stream without info", NULL, NULL, false, false);
    stream_info_t info = {"disc_image"};
    struct stream s = {&info, "bd"};
    CHECK(!strcmp(stream_kind_name(&s), "bd"), "a Blu-ray image is named %s", stream_kind_name(&s));
    struct stream none = {0};
    CHECK(!strcmp(stream_kind_name(&none), ""), "a stream without info is named %s", stream_kind_name(&none));
    printf(failures ? "%d FAILED\n" : "disc image type: behaviour ok\n", failures);
    return failures ? 1 : 0;
}
C
cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -I"$workdir" "$workdir/test.c" -o "$workdir/test"
"$workdir/test"
