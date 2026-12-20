#!/usr/bin/env bash
set -euo pipefail

version="${1:-20261006}"
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
dest="$root/toolchain/llvm-mingw"
if [[ -x "$dest/bin/i686-w64-mingw32-clang++" ]]; then
    printf 'toolchain is already in %s\n' "$dest"
    exit 0
fi

name="llvm-mingw-${version}-ucrt-ubuntu-22.04-x86_64"
url="https://github.com/mstorsjo/llvm-mingw/releases/download/${version}/${name}.tar.xz"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

mkdir -p "$root/toolchain"
printf 'downloading %s\n' "$url"
curl --fail --location --retry 3 "$url" --output "$tmp/toolchain.tar.xz"
tar -xJf "$tmp/toolchain.tar.xz" -C "$tmp"
mv "$tmp/$name" "$dest"
printf 'toolchain is in %s\n' "$dest"
