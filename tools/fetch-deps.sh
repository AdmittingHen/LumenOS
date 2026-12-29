#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Fetch every pinned dependency listed in deps/VERSIONS into deps/src/<name>,
# verify the checked-out commit, and build the ones that need a host build (Limine).
# Idempotent: a dependency already at the right commit is left alone.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="$ROOT/deps/src"
mkdir -p "$SRC"

fetch() { # name url ref commit
  local name=$1 url=$2 ref=$3 commit=$4 dir="$SRC/$1"
  if [ -d "$dir/.git" ] && [ "$(git -C "$dir" rev-parse HEAD)" = "$commit" ]; then
    echo "[deps] $name ok ($ref)"; return 0
  fi
  rm -rf "$dir"
  echo "[deps] fetching $name $ref"
  git -c advice.detachedHead=false clone -q --depth 1 --branch "$ref" "$url" "$dir"
  local got; got="$(git -C "$dir" rev-parse HEAD)"
  if [ "$got" != "$commit" ]; then
    echo "[deps] ERROR: $name at $got, expected $commit" >&2; exit 1
  fi
}

while read -r name url ref commit; do
  case "$name" in ''|\#*) continue;; esac
  fetch "$name" "$url" "$ref" "$commit"
done < "$ROOT/deps/VERSIONS"

# --- Limine: build host tool + boot files (only GitHub-hosted sub-deps are used by ./bootstrap) ---
LIM="$SRC/limine"
if [ ! -f "$LIM/bin/limine" ] || [ ! -f "$LIM/bin/BOOTX64.EFI" ]; then
  echo "[deps] building limine"
  ( cd "$LIM"
    [ -f configure ] || ./bootstrap >/dev/null
    ./configure -q --enable-bios --enable-bios-cd --enable-uefi-x86-64 --enable-uefi-cd \
        CC_FOR_TARGET=clang LD_FOR_TARGET=ld.lld OBJCOPY_FOR_TARGET=llvm-objcopy \
        OBJDUMP_FOR_TARGET=llvm-objdump READELF_FOR_TARGET=llvm-readelf >/dev/null
    make -j"$(nproc)" >/dev/null )
fi
echo "[deps] limine ready: $("$LIM/bin/limine" --version | head -1)"

# --- Fonts (SIL Open Font License): release archives pinned by SHA-256, TTFs extracted to deps/src/fonts ---
FONTS="$SRC/fonts"
fetch_zip() { # name url sha256 member...
  local name=$1 url=$2 sum=$3; shift 3
  local zip="$SRC/$name.zip"
  if [ ! -f "$zip" ] || [ "$(sha256sum "$zip" | cut -d' ' -f1)" != "$sum" ]; then
    echo "[deps] fetching $name"
    curl -sSLf -o "$zip" "$url"
  fi
  if [ "$(sha256sum "$zip" | cut -d' ' -f1)" != "$sum" ]; then
    echo "[deps] ERROR: $name checksum mismatch" >&2; exit 1
  fi
  mkdir -p "$FONTS"
  for m in "$@"; do unzip -o -j -q "$zip" "$m" -d "$FONTS"; done
}
fetch_zip inter https://github.com/rsms/inter/releases/download/v4.1/Inter-4.1.zip \
  9883fdd4a49d4fb66bd8177ba6625ef9a64aa45899767dde3d36aa425756b11e \
  extras/ttf/Inter-Regular.ttf extras/ttf/Inter-Medium.ttf extras/ttf/Inter-SemiBold.ttf \
  extras/ttf/InterDisplay-SemiBold.ttf LICENSE.txt
mv -f "$FONTS/LICENSE.txt" "$FONTS/Inter-LICENSE.txt"
fetch_zip jetbrains-mono https://github.com/JetBrains/JetBrainsMono/releases/download/v2.304/JetBrainsMono-2.304.zip \
  6f6376c6ed2960ea8a963cd7387ec9d76e3f629125bc33d1fdcd7eb7012f7bbf \
  fonts/ttf/JetBrainsMono-Regular.ttf fonts/ttf/JetBrainsMono-Medium.ttf OFL.txt
mv -f "$FONTS/OFL.txt" "$FONTS/JetBrainsMono-LICENSE.txt"
echo "[deps] fonts ready: $(ls "$FONTS" | grep -c ttf) TTF files"
