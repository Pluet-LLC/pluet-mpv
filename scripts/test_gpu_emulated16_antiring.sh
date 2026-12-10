#!/usr/bin/env bash
# Emulated 16-bit unorm planes (patch 0203, GLES without norm16) under the
# separated scalers' anti-ringing: generates the first-pass shader with
# pass_sample_separated_gen() VERBATIM from video/out/gpu/video_shaders.c and
# runs that GLSL as C++ on a real unorm16 column and on the same samples as
# rg8 byte pairs; both must give the same value. Also checks that the polar
# scalers, which gather one channel per component, are given both channels of
# an emulated plane. Pass an already-patched mpv tree for offline use;
# otherwise fetch and patch the pinned source.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT
if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    # 0203 sits in series.common, so any group carries it.
    (cd "$root" && python3 scripts/patches.py fetch-pinned mpv apple "$source_dir")
fi
E="$root/scripts/extract.py"
shaders="$source_dir/video/out/gpu/video_shaders.c"
inc="$workdir/emulated16.inc"
python3 "$E" define "$source_dir/video/out/gpu/video_shaders.h" "$inc" --name EMULATED16_UNPACK
python3 "$E" symbol "$shaders" "$inc" --append \
    --fn pass_sample_separated_get_weights --fn pass_sample_separated_gen --return void
cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare \
    -I"$workdir" "$root/scripts/test_gpu_emulated16_antiring.c" -o "$workdir/gen"
"$workdir/gen" "$workdir/emulated16_kernels.inc"
c++ -std=c++11 -Wall -Werror -Wno-unused-variable -Wno-unused-function \
    -I"$workdir" "$root/scripts/test_gpu_emulated16_antiring_run.cpp" -o "$workdir/run"
"$workdir/run"

# The polar scalers (pass_sample_polar's gather, pass_compute_polar's shared
# memory) read one texture channel per component they are told of: an
# emulated plane has two per component, its byte pair.
python3 "$E" symbol "$source_dir/video/out/gpu/video.c" "$workdir/polar.c" \
    --fn pass_dispatch_sample_polar --return void
python3 - "$workdir/polar.c" <<'EOF'
import re, sys
body = open(sys.argv[1]).read()
if not re.search(r"image_is_emulated16\(img\)\s*\?\s*img\.components\s*\*\s*2", body):
    sys.exit("FAIL: pass_dispatch_sample_polar does not double the components of an emulated plane")
for call in ("pass_compute_polar(", "pass_sample_polar(", "shmem_req ="):
    stmt = body[body.find(call):].split(";")[0]
    if "img.components" in stmt:
        sys.exit(f"FAIL: {call} still takes img.components")
print("polar scalers: emulated planes give both channels")
EOF
