#!/usr/bin/env bash
# Install pinned musl link drivers in the Actions workspace and expose them to later steps.
set -euo pipefail

root="$GITHUB_WORKSPACE/tmp/musl-toolchain"
mkdir -p "$root"
for arch in "$@"; do
    case "$arch" in
        x86_64) digest=9752ecb10bafc0fc2ea75b3ed864a78137f3e5ba9b1579f1f16923d444c48096 ;;
        aarch64) digest=0fc483607d9ed83bdf75e7539bacc66721d7e37ca606377aed6a90cef82e45da ;;
        *) echo "Unsupported musl architecture: $arch" >&2; exit 1 ;;
    esac
    target="$arch-unknown-linux-musl"
    bin="$root/$target/bin"
    if [[ ! -x "$bin/$target-g++" ]]; then
        archive="$root/$target.tar.xz"
        curl -fsSL --retry 3 --connect-timeout 20 --max-time 600 \
            "https://github.com/cross-tools/musl-cross/releases/download/20260823/$target.tar.xz" -o "$archive"
        echo "$digest  $archive" | sha256sum --check
        tar -xJf "$archive" -C "$root"
    fi
    chmod u+w "$bin"
    for driver in gcc g++; do
        ln -sf "$target-$driver" "$bin/$arch-linux-musl-$driver"
    done
    echo "$bin" >> "$GITHUB_PATH"
done
