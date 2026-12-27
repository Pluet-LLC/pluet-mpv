#!/usr/bin/env bash
# --http-origin-headers (mpv 0448, FFmpeg 0419): HTTP headers that belong to
# certain servers. A libmpv of the patched mpv on the patched FFmpeg opens
# files from loopback servers that keep every request as it came: the header
# is there on each request whose own address has the listed scheme, host and
# port (a seek, a kept connection, a retry, several connections, HLS and DASH
# playlists, segments, keys and init parts, an external subtitle or sound
# file, a disc image) and on no other (a redirect, a segment, key or init part
# elsewhere, a host hidden in a user name, http for https), its value is in no
# log line at any level nor in an error, a bad one is refused, and without the
# option the requests are the same bytes as before.
# (The disc image needs libdvdnav; without it that part is left out.)
# Needs pkg-config to find libass and libplacebo as mpv wants them (else it is
# skipped, or fails with REQUIRE=1), openssl (the command and the library),
# libxml2, meson, ninja and python3.
# Usage: test_origin_headers.sh [patched-mpv] [patched-ffmpeg]
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "${PKG_CONFIG_PATH:-}" ]] && command -v brew >/dev/null 2>&1; then
    for formula in openssl@3 libxml2; do
        prefix="$(brew --prefix "$formula" 2>/dev/null || true)"
        [[ -d "$prefix/lib/pkgconfig" ]] && PKG_CONFIG_PATH="$prefix/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
    done
fi
export PKG_CONFIG_PATH="${PKG_CONFIG_PATH:-}"
if ! pkg-config --exists libass "libplacebo >= 7.387.0" openssl libxml-2.0; then
    echo "origin headers: skipped (libass, libplacebo, openssl or libxml2 not found by pkg-config)"
    [[ -z "${REQUIRE:-}" ]]
    exit
fi
mpv_dir="${1:-}"
ffmpeg_dir="${2:-}"
if [[ -z "$mpv_dir" ]]; then
    mpv_dir="$workdir/mpv"
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv linux "$mpv_dir")
fi
if [[ -z "$ffmpeg_dir" ]]; then
    ffmpeg_dir="$workdir/ffmpeg"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg linux "$ffmpeg_dir")
fi
mpv_dir="$(cd "$mpv_dir" && pwd)"
ffmpeg_dir="$(cd "$ffmpeg_dir" && pwd)"
jobs="${JOBS:-$(getconf _NPROCESSORS_ONLN)}"
prefix="$workdir/prefix"
mkdir -p "$workdir/ffmpeg-build"
(cd "$workdir/ffmpeg-build" && "$ffmpeg_dir/configure" --prefix="$prefix" --enable-shared --disable-static \
    --disable-everything --disable-doc --disable-asm --disable-autodetect --disable-avdevice \
    --disable-ffplay --disable-ffprobe --enable-openssl --enable-libxml2 --enable-zlib \
    --enable-protocol=file,http,https,httpproxy,tcp,udp,tls,crypto \
    --enable-demuxer=hls,dash,mpegts,mov,aac,wav,srt --enable-muxer=hls,mpegts,mp4,dash \
    --enable-decoder=aac,pcm_s16le,subrip --enable-encoder=aac --enable-parser=aac \
    --enable-filter=aresample,aformat,anull,abuffer,abuffersink \
    --enable-bsf=aac_adtstoasc >"$workdir/configure.log" 2>&1) || { tail -30 "$workdir/configure.log"; exit 1; }
make -C "$workdir/ffmpeg-build" -j"$jobs" install >"$workdir/make.log" 2>&1 || { tail -50 "$workdir/make.log"; exit 1; }
export PKG_CONFIG_PATH="$prefix/lib/pkgconfig:$PKG_CONFIG_PATH"
export LD_LIBRARY_PATH="$prefix/lib:${LD_LIBRARY_PATH:-}"
discs=disabled
pkg-config --exists "dvdnav >= 4.2.0" "dvdread >= 4.1.0" && discs=enabled      # the disc image reader comes with it
meson setup "$workdir/mpv-build" "$mpv_dir" --buildtype=release --auto-features=disabled -Dgl=disabled -Dgpl=true \
    -Dlibmpv=true -Dcplayer=false -Ddvdnav=$discs >"$workdir/meson.log" 2>&1 || { tail -30 "$workdir/meson.log"; exit 1; }
ninja -C "$workdir/mpv-build" -j"$jobs" >"$workdir/ninja.log" 2>&1 || { tail -50 "$workdir/ninja.log"; exit 1; }
libmpv="$(find "$workdir/mpv-build" -maxdepth 1 \( -name 'libmpv.so' -o -name 'libmpv.dylib' \) | head -1)"
if [[ -n "${KEEP:-}" ]]; then cp -R "$prefix" "$KEEP/"; cp "$libmpv" "$KEEP/"; fi
mkdir "$workdir/run"
perl -e 'alarm 900; exec @ARGV' python3 "$root/scripts/test_origin_headers.py" "$libmpv" "$prefix/bin/ffmpeg" "$workdir/run"
echo "origin headers: passed"
