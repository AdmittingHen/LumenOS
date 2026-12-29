#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Check that every host tool needed at the current stage is present.
ok=1
check() { if command -v "$1" >/dev/null 2>&1; then printf "  ok      %s\n" "$1"; else printf "  MISSING %s\n" "$1"; ok=0; fi; }
echo "Lumen OS host check:"
for t in clang ld.lld llvm-ar llvm-objcopy nasm make python3 git xorriso qemu-system-x86_64 sdl2-config autoconf automake; do
  check "$t"
done
if compgen -G "/usr/share/OVMF/OVMF_CODE*.fd" >/dev/null || compgen -G "/usr/share/edk2/*/OVMF_CODE*.fd" >/dev/null; then
  echo "  ok      OVMF firmware"
else
  echo "  MISSING OVMF firmware"; ok=0
fi
if [ -w /dev/kvm ]; then echo "  ok      KVM (fast QEMU)"; else echo "  note    no KVM: QEMU tests use TCG (slower)"; fi
[ "$ok" = 1 ] && echo "All OK" || { echo "Some tools are missing: run tools/setup-host.sh"; exit 1; }
