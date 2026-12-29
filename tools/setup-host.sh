#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Install the host packages needed to build and test Lumen OS (PLAN.md §6 0.1).
set -euo pipefail
SUDO=""; [ "$(id -u)" -eq 0 ] || SUDO="sudo"

if command -v apt-get >/dev/null; then
  export DEBIAN_FRONTEND=noninteractive
  APT_OPTS="-o Acquire::Retries=3 -o Dpkg::Options::=--force-confdef -o Dpkg::Options::=--force-confold"
  $SUDO env DEBIAN_FRONTEND=noninteractive apt-get $APT_OPTS update -qq
  $SUDO env DEBIAN_FRONTEND=noninteractive apt-get $APT_OPTS install -y -qq --no-install-recommends clang lld llvm libclang-rt-dev nasm make python3 git \
    xorriso mtools qemu-system-x86 ipxe-qemu ovmf libsdl2-dev autoconf automake \
    flex bison bc libelf-dev libssl-dev cpio unzip curl libfuse3-dev fuse3 meson ninja-build pkg-config xvfb musl-tools
elif command -v dnf >/dev/null; then
  $SUDO dnf install -y clang lld llvm compiler-rt nasm make python3 git xorriso mtools \
    qemu-system-x86 edk2-ovmf SDL2-devel autoconf automake flex bison bc elfutils-libelf-devel \
    openssl-devel cpio fuse3-devel meson ninja-build pkgconf xorg-x11-server-Xvfb musl-gcc
elif command -v pacman >/dev/null; then
  $SUDO pacman -S --needed --noconfirm clang lld llvm compiler-rt nasm make python git libisoburn \
    mtools qemu-system-x86 edk2-ovmf sdl2 autoconf automake flex bison bc libelf openssl cpio \
    fuse3 meson ninja pkgconf xorg-server-xvfb musl
else
  echo "Unsupported package manager; install the tools listed in PLAN.md §6 0.1 manually." >&2
  exit 1
fi
command -v gh >/dev/null || echo "note: install the GitHub CLI (gh) to read CI results from the terminal"
"$(dirname "$0")/doctor.sh"
