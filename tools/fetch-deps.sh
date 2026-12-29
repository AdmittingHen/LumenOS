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
