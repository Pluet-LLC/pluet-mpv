#!/usr/bin/env bash
# The Dolby Vision RPU check VideoToolbox runs before libdovi (FFmpeg 0301,
# its syntax walk FFmpeg 0326; the "dovi p7 rpu check" region of
# dovi_convert.c, compiled VERBATIM from the final Apple series), against
# libdovi itself at the dovi_tool commit versions.json records: libdovi's
# test RPUs, mutated and given a matching CRC32, go through the check and
# through libdovi's parse, conversion to 8.1 and write. None the check takes
# may stop libdovi, and every one of libdovi's test RPUs is taken.
# Usage: test_dovi_rpu_shape.sh [patched-ffmpeg-tree [dovi_tool-checkout]]
# MUTANTS (default 200000) and SEED set the run. Needs cargo (the pinned
# toolchain, toolchain/apple.txt) and, without a checkout, the network.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="${1:-}"
dovi_dir="${2:-}"
mutants="${MUTANTS:-200000}"
seed="${SEED:-20261216}"

workdir="$(mktemp -d)"
trap 'rm -rf "$workdir"' EXIT

if [[ -z "$source_dir" ]]; then
    source_dir="$workdir/source"
    (cd "$root" && python3 scripts/patches.py fetch-pinned ffmpeg apple "$source_dir")
fi

read -r dovi_url dovi_ref dovi_commit < <(python3 - "$root/versions.json" <<'PY'
import json, sys
up = json.load(open(sys.argv[1]))["components"]["libdovi"]["upstream"]
print(up["url"], up["ref"], up["commit"])
PY
)
if [[ -z "$dovi_dir" ]]; then
    dovi_dir="$workdir/dovi_tool"
    git -c advice.detachedHead=false clone -q --depth 1 --branch "$dovi_ref" "$dovi_url" "$dovi_dir"
fi
dovi_dir="$(cd "$dovi_dir" && pwd)"
head="$(git -C "$dovi_dir" rev-parse HEAD)"
if [[ "$head" != "$dovi_commit" ]]; then
    echo "dovi_tool checkout is at $head, versions.json records $dovi_commit" >&2
    exit 1
fi

python3 "$root/scripts/extract.py" region "$source_dir/libavcodec/dovi_convert.c" \
    "$workdir/dovi_rpu_check.inc" --start "dovi p7 rpu check" \
    --require "ff_dovi_p7_rpu_check" --require "dovi_rpu_shape"

crate="$workdir/crate"
mkdir -p "$crate/src"
cp "$root/scripts/dovi_rpu_walk/gate.c" "$root/scripts/dovi_rpu_walk/build.rs" "$crate/"
cp "$root/scripts/dovi_rpu_walk/src/main.rs" "$crate/src/"
sed "s|@DOVI@|$dovi_dir|" "$root/scripts/dovi_rpu_walk/Cargo.toml.in" > "$crate/Cargo.toml"
rust_version="$(sed -n 's/^rust=//p' "$root/toolchain/apple.txt")"
cargo_cmd=(cargo)
if command -v rustup >/dev/null && rustup run "$rust_version" cargo --version >/dev/null 2>&1; then
    cargo_cmd=(rustup run "$rust_version" cargo)
fi
DOVI_RPU_CHECK_DIR="$workdir" CARGO_TARGET_DIR="$workdir/target" \
    "${cargo_cmd[@]}" build --quiet --release --manifest-path "$crate/Cargo.toml"
failing="${FAILING_DIR:-$workdir/failing}"
mkdir -p "$failing"
"$workdir/target/release/dovi-rpu-walk" "$mutants" "$seed" "$failing" \
    "$dovi_dir/assets/tests" || {
    echo "inputs kept in $failing (FAILING_DIR)" >&2
    exit 1
}
