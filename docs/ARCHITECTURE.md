# Architecture overview

The authoritative design is PLAN.md §5. This file records what actually exists in the tree.

## Current state (Phase 0)

- **Build:** a top-level `Makefile` with fragments in `mk/` (toolchain profiles, LVGL, ISO) and
  per-component `.mk` files (`core/kernel/kernel.mk`, `shared/pal/host-sdl/host.mk`, `tests/unit/unit.mk`).
  Everything builds out of tree into `build/`.
- **Dependencies:** pinned in `deps/VERSIONS`, fetched to `deps/src/` by `tools/fetch-deps.sh`. Limine is
  built from source.
- **Lumen Core kernel (`core/kernel/`):** a Limine-protocol (base revision 6) higher-half ELF. It sets up
  COM1 serial, reads extra arguments from QEMU fw_cfg (`opt/lumen/cmdline`), draws a boot pattern on the
  framebuffer and runs self-tests in test mode. No memory management, interrupts or scheduling yet (A1+).
- **Host preview (`shared/pal/host-sdl/`):** LVGL in an SDL window with a placeholder screen; `--screenshot`
  renders headless and writes a PNG through `shared/lib/libpngw`.
- **Tests:** see [harness.md](harness.md).
