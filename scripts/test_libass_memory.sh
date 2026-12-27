#!/usr/bin/env bash
# Memory errors of the pinned libass 0.17.5 that upstream fixed after it
# (patches/libass/pool/0019-*.patch): an empty file in another code page, the
# bracket array of right-to-left lines, a drawing's most negative coordinate,
# and allocations that fail while a subtitle's own fonts are added or lines
# are laid out. Built for the host under the address and undefined behaviour
# sanitizers; each case in a process of its own. Pass an already-patched
# libass tree for offline use; otherwise fetch and patch the pinned source.
# Needs what test_libass_series.sh needs.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
for pkg in freetype2 fribidi harfbuzz libunibreak; do
    pkg-config --exists "$pkg" || { echo "FAIL: host $pkg not found via pkg-config" >&2; exit 1; }
done
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned libass linux "$source_dir")
fi
flags="-g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all"
build="$workdir/build"
mkdir -p "$build"
(
    cd "$source_dir"
    [[ -f configure ]] || ./autogen.sh >/dev/null 2>&1
    cd "$build"
    CFLAGS="$flags" LDFLAGS="-fsanitize=address,undefined" "$source_dir/configure" --disable-shared \
        --enable-static --with-pic --disable-asm --disable-require-system-font-provider \
        >"$build/configure.log" 2>&1 || { cat "$build/configure.log" >&2; exit 1; }
    make -j"$(getconf _NPROCESSORS_ONLN)" CPPFLAGS="-include $root/scripts/test_libass_alloc.h" \
        libass/libass.la >"$build/make.log" 2>&1 || { tail -40 "$build/make.log" >&2; exit 1; }
)
link=()
case "$(uname -s)" in
    Darwin) link=(-liconv -framework CoreText -framework CoreFoundation) ;;
esac
libs="freetype2 fribidi harfbuzz libunibreak"
grep -q 'CONFIG_FONTCONFIG 1' "$build/config.h" && libs="$libs fontconfig"
# shellcheck disable=SC2086
cc $flags -std=gnu11 -Wall -Wextra -Werror -I"$source_dir" -o "$workdir/memory" \
    "$root/scripts/test_libass_memory.c" "$build/libass/.libs/libass.a" \
    $(pkg-config --libs $libs) ${link[@]+"${link[@]}"} -lpthread -lm

font=""
for f in "/System/Library/Fonts/Apple Braille.ttf" /System/Library/Fonts/*.ttf \
        /usr/share/fonts/truetype/*/*.ttf /usr/share/fonts/*/*.ttf; do
    [[ -f "$f" ]] && { font="$f"; break; }
done
status=0
export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0:allocator_may_return_null=1}"
for name in empty-file brackets drawing numbers lines font; do
    [[ $name != font || -n "$font" ]] || { echo "font: skipped, no font file here"; continue; }
    if ! "$workdir/memory" "$name" "$font" 2>"$workdir/err"; then
        echo "FAIL: $name: $(grep -m1 -E 'runtime error|ERROR: AddressSanitizer' "$workdir/err" | sed 's/^==[0-9]*==//')"
        grep -m4 -E '^ +#[0-9]+ ' "$workdir/err" || true
        status=1
    fi
done
exit $status
