# SPDX-License-Identifier: MIT
# Toolchain profiles (PLAN.md §5.7): host (dev machine), core-elf (Lumen Core kernel/userland),
# linux-musl (Lumen Linux userland, added in B1). clang + lld everywhere.

CC        := clang
LD        := ld.lld
AR        := llvm-ar
OBJCOPY   := llvm-objcopy

WARN      := -Wall -Wextra -Werror -Wno-unused-parameter
CSTD      := -std=c17

# --- host profile: native, with sanitizers for tests ---
HOST_CFLAGS  := $(CSTD) $(WARN) -O2 -g -march=x86-64-v2 -fno-omit-frame-pointer
HOST_SAN     := -fsanitize=address,undefined -fno-sanitize-recover=undefined

# --- core-elf kernel profile ---
KERNEL_CFLAGS := $(CSTD) $(WARN) -O2 -g --target=x86_64-unknown-none-elf \
    -ffreestanding -fno-stack-protector -fno-stack-check -fno-pic -fno-pie \
    -mno-red-zone -mcmodel=kernel -mgeneral-regs-only -march=x86-64-v2 \
    -fno-omit-frame-pointer -fno-builtin -nostdinc \
    -isystem $(shell $(CC) -print-resource-dir)/include
KERNEL_LDFLAGS := -nostdlib -static -z max-page-size=0x1000 --no-dynamic-linker
