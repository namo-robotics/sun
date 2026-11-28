#!/usr/bin/env bash
# Verify the release compiler links and runs all Linux exception archives on x86-64.
set -euo pipefail

compiler=${1:?Usage: test-linux-exception-runtimes.sh COMPILER}
mkdir -p tmp
scratch=$(mktemp -d "$PWD/tmp/exception-archives.XXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
mkdir "$scratch/include"
# A working C++ frontend must not mask an absent or incorrectly selected archive.
echo '#error The packaged exception runtime should already be compiled' > "$scratch/include/cstddef"
unset SUN_CC
for arch in x86_64 aarch64; do
    for libc in gnu musl; do
        target="$arch-linux-$libc"
        mode=--dynamic
        if [[ "$libc" == musl ]]; then
            mode=--static
        fi
        binary="$scratch/$target"
        # The static driver must choose musl even for a GNU object triple.
        CPLUS_INCLUDE_PATH="$scratch/include" "$compiler" -c "$mode" --target "$arch-linux-gnu" \
            tests/errors/fixtures/trace_capture.sun -o "$binary"
        runner=()
        if [[ "$arch" == aarch64 ]]; then
            runner=(qemu-aarch64 -L "${QEMU_LD_PREFIX:-/usr/aarch64-linux-gnu}")
        fi
        status=0
        "${runner[@]}" "$binary" 2>"$scratch/trace" || status=$?
        cat "$scratch/trace"
        test "$status" -eq 42
        grep -Fq 'throw Failure()' "$scratch/trace"
    done
done
