#!/usr/bin/env bash
# Compile what a change of the sound's decoder while playing does (--audio-spdif
# when the speed leaves or returns to 1x; player/command.c, patch 0353) and the
# demuxer's initiate_refresh_seek() (demux/demux.c): the sound that's queued is
# dropped, not drained with the picture standing, what wasn't heard of it is
# read again, and the demuxer reads on though it had reached the end. Since
# patch 0376 the option change only asks (audio_request_update()) and the
# work is done once after the commands of one step (audio_run_updates(),
# player/audio.c), with an output reload asked for in the same step; since
# 0375 the stream is read again from the demuxer's cache where it reaches
# (reread_demux_stream(), player/loadfile.c), and switched off and on, as
# before, where it does not. Pass an already-patched mpv tree for offline use;
# otherwise fetch and patch the pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    # 0353 sits in series.common, so any group carries it.
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv linux "$source_dir")
fi
E="$root/scripts/extract.py"
demux="$source_dir/demux/demux.c"
python3 "$E" symbol "$demux" "$workdir/refresh_seek.inc" --fn initiate_refresh_seek --return void
{
    echo 'static void update_ad(struct MPContext *mpctx, uint64_t flags)'
    echo '{'
    awk '/^    if \(flags & UPDATE_AD && mpctx->ao_chain\) \{$/ { on = 1 }
         on { print } on && /^    \}$/ { exit }' "$source_dir/player/command.c"
    echo '}'
} > "$workdir/update_ad.inc"
grep -q audio_request_update "$workdir/update_ad.inc"
python3 "$E" region "$source_dir/player/audio.c" "$workdir/audio_updates.inc" --start 'audio updates'
grep -q reinit_audio_chain "$workdir/audio_updates.inc"
python3 "$E" range "$source_dir/player/loadfile.c" "$workdir/reread.inc" \
    --first 'void reread_demux_stream(struct MPContext *mpctx, struct track *track,' \
    --last 'static void enable_demux_thread(struct MPContext *mpctx, struct demuxer *demux)'
cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function \
    -I"$workdir" "$root/scripts/test_audio_decoder_change.c" -o "$workdir/test" -lm
"$workdir/test"
