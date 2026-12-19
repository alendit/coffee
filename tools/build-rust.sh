#!/usr/bin/env bash
# Build the embedded static library with the pinned Espressif fork. Install
# into the build workspace only. The system host toolchain stays untouched.
set -euo pipefail
project=$(cd "$(dirname "$0")/.." && pwd)
workspace=$1
version=1.100.0.0
revision=860c29730837cf4d09ed05567438603730388d2a
prefix=${COFFEE_ESP_RUST:-"$workspace/esp-rust-$version"}
if [[ ! -x "$prefix/bin/rustc" && -z "${COFFEE_ESP_RUST:-}" ]]; then
    case "$(uname -s)-$(uname -m)" in
        Darwin-arm64)
            host=aarch64-apple-darwin
            digest=8f4f6b50d9988141e70eb709f1fe55566b885f1dd0ab90f4aff313410322c5b3 ;;
        Linux-x86_64)
            host=x86_64-unknown-linux-gnu
            digest=5a9fad3e2f842dd72719e47e38d58d76dfb8e26074c641083e02d7f66a340a0c ;;
        *) echo "Set COFFEE_ESP_RUST to an installation of esp-rs/rust-build v$version." >&2; exit 2 ;;
    esac
    packages="$workspace/rust-packages"
    mkdir -p "$packages"
    fetch_package() {
        local tarball="$packages/$1.tar.xz"
        curl --fail --location --retry 3 --silent --show-error \
            "https://github.com/esp-rs/rust-build/releases/download/v$version/$1.tar.xz" -o "$tarball"
        printf '%s  %s\n' "$2" "$tarball" | shasum -a 256 -c -
        tar -xJf "$tarball" -C "$packages"
    }
    fetch_package "rust-$version-$host" "$digest"
    fetch_package "rust-src-$version" bec4a2e7d914c237391f9dda1f530975d92fda6fb15b3c7ccc3053cb116f9d4e
    "$packages/rust-nightly-$host/install.sh" --prefix="$prefix" --disable-ldconfig \
        --components="rustc,cargo,rust-std-$host"
    "$packages/rust-src-nightly/install.sh" --prefix="$prefix" --disable-ldconfig
fi
export PATH="$prefix/bin:$PATH"
export RUSTC="$prefix/bin/rustc"
if ! "$RUSTC" -vV | grep -Fx "commit-hash: $revision" >/dev/null; then
    echo "Expected esp-rs/rust-build v$version under $prefix" >&2
    exit 2
fi
# Keep branch destinations explicit for the linked stack analysis.
export RUSTFLAGS="-C jump-tables=no"
target=xtensa-esp32s3-none-elf
features=""
if [[ ${COFFEE_BLE_ATT_RX_DIAG:-0} == 1 ]]; then
    features=ble-diagnostics
fi
"$prefix/bin/cargo" build --manifest-path "$project/Cargo.toml" --locked --release \
    -Z build-std=core --features "$features" --target "$target" --target-dir "$workspace/rust"
cp "$workspace/rust/$target/release/libcoffee.a" "$workspace/coffee_uart/libcoffee.a"
# The IDF toolchain owns libgcc and libm. The staticlib also bundles Rust's
# weak math symbols, which would otherwise replace IDF powf/expf for C callers.
archive="$workspace/coffee_uart/libcoffee.a"
ar=xtensa-esp32s3-elf-ar
builtins=$("$ar" t "$archive" | grep '^compiler_builtins-.*\.o$')
"$ar" d "$archive" "$builtins"
if "$ar" t "$archive" | grep '^compiler_builtins-' >/dev/null; then
    echo "Unexpected compiler_builtins members in $archive" >&2
    exit 2
fi
