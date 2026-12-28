#!/usr/bin/env bash
# clock.sh <setting>: quiet, slow<ms>, load<n>, mutants<part>, mutants-load
set -uo pipefail
root=$PWD; w=$RUNNER_TEMP/clock; mkdir -p "$w/old"
python3 scripts/patches.py fetch-pinned mpv apple "$w/src" > "$w/fetch.txt" 2>&1 || { tail -20 "$w/fetch.txt"; exit 1; }
sed -n '/^    printf .#pragma once/,/config.h"$/p' scripts/test_ao_clock_watch.sh > /dev/null
printf '#pragma once\n#define HAVE_AVFOUNDATION 1\n#define HAVE_COREAUDIO 1\n#define HAVE_MACOS_11_3_FEATURES 1\n#define HAVE_MACOS_12_FEATURES 1\n' > "$w/config.h"
# The old test, telling when it asked and how it was looked at.
base=59d55797e4c992864fafb7cbd40d6eb09b6b8242
for f in test_ao_avfoundation_resume.m test_ao_spatial.m test_ao_clock_watch_pcm.m test_ao_clock_watch_spatial.m; do git show $base:scripts/$f > "$w/old/$f"; done
python3 - "$w/old" <<'P'
import sys
d=sys.argv[1]
def sub(f,a,b):
    t=open(f'{d}/{f}').read(); assert t.count(a)==1,(f,a); open(f'{d}/{f}','w').write(t.replace(a,b))
sub('test_ao_avfoundation_resume.m','void ao_request_reload(struct ao *ao) { reloads++; }','static _Atomic int64_t asked_ns;\nvoid ao_request_reload(struct ao *ao) { reloads++; asked_ns = mp_time_ns(); }')
sub('test_ao_clock_watch_pcm.m','CHECK(audio_out_avfoundation.init(ao) >= 0, "opens again");','CHECK(audio_out_avfoundation.init(ao) >= 0, "opens again");\n            printf("  output %d: open %.2f s after the one before it asked, %d counted\\n", n + 2, (mp_time_ns() - asked_ns) / 1e9, p->pcm_clock_watch.reopens);')
sub('test_ao_clock_watch_spatial.m','            state_of(ao);\n        }\n        usleep(25 * 1000);','            static int64_t last; int64_t h = ns_from_time(CMClockGetTime(CMClockGetHostTimeClock()));\n            if (ms == 700) printf("  look %.0f ms after the last\\n", (h - last) / 1e6);\n            last = h;\n            state_of(ao);\n        }\n        usleep(25 * 1000);')
P
cat > "$w/slow.h" <<'P'
#include <unistd.h>
static inline int slow_usleep(useconds_t u) { return usleep(u + SLOW_US); }
#define usleep slow_usleep
P
build() { # which source out slow_us
  local dir=$root/scripts; [ "$1" = old ] && dir=$w/old
  for o in pcm spatial; do
    xcrun --sdk macosx clang -x objective-c -std=c11 -fno-objc-arc -Wall -Wno-unused-parameter -Wno-unused-function -Wno-unused-variable \
      -DSLOW_US="${4:-0}" -include "$w/slow.h" -I"$w" -I"$2" -I"$2/include" -I"$dir" "$dir/test_ao_clock_watch_$o.m" \
      -framework AVFoundation -framework CoreAudio -framework CoreMedia -framework Foundation -framework QuartzCore -o "$3-$o" || echo "BUILD FAILED $1 $o"
  done
}
run() { # label binary
  for o in pcm spatial; do
    local t=$SECONDS; "$2-$o" > "$w/out.txt" 2>&1; local s=$?
    echo "== $1 $o: exit $s, $((SECONDS-t)) s"; cat "$w/out.txt"
  done
}
load() { pids=(); for _ in $(seq 1 $(( $1 * $(sysctl -n hw.ncpu) ))); do yes > /dev/null & pids+=($!); done; }
unload() { [ ${#pids[@]} -gt 0 ] && kill "${pids[@]}" 2>/dev/null; pids=(); }
pids=(); sysctl hw.ncpu
case $1 in
mutants-load|mutants*)
  all=($(python3 soak/mutate.py x list)); part=${1#mutants}; n=0
  for m in "${all[@]}"; do
    n=$((n+1)); [ "$part" = -load ] || [ $((n % 2)) = "$part" ] || continue
    rm -rf "$w/m"; cp -R "$w/src" "$w/m"; python3 soak/mutate.py "$w/m" "$m" || { echo "MUTANT FAILED $m"; continue; }
    if [ "$part" = -load ]; then build new "$w/m" "$w/b"; load 4; run "$m new load4" "$w/b"; unload
    else for k in old new; do build $k "$w/m" "$w/b"; run "$m $k" "$w/b"; done; fi
  done;;
*)
  us=0; ld=0; case $1 in slow*) us=$(( ${1#slow} * 1000 ));; load*) ld=${1#load};; esac
  if [ "$1" = quiet ]; then
    cp -R patches "$w/patches"; sed -i '' '/^0449-/d' patches/mpv/series.common
    python3 scripts/patches.py fetch-pinned mpv apple "$w/no0449" > /dev/null 2>&1; git checkout -q patches
    diff -r "$w/src/audio" "$w/no0449/audio" && echo "0449: audio/ is the same with and without it"
    diff -rq "$w/src" "$w/no0449" -x .git | head
  fi
  for k in old new; do build $k "$w/src" "$w/$k" $us; done
  for r in 1 2 3; do for k in old new; do [ $ld = 0 ] || load $ld; run "$1 $k #$r" "$w/$k"; unload; done; done;;
esac
exit 0
