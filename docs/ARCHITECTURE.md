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
- **Shared libraries (`shared/lib/`)** are built twice for the host: normal (`build/host/lib`) and with
  ASan+UBSan (`build/host-san/lib`) for tests (`mk/hostlib.mk`).
  - `liblbus` — Lumen Bus client library (values, codec, text form, connections, exported objects).
  - `libconf` — INI configuration files.
  - `libpngw` — minimal PNG writer for screenshots.
  - `liblwp` — Lumen Window Protocol: codec, non-blocking connections with fd passing, sealed memfd buffers
    ([lwp.md](lwp.md)).
  - `libui` — LVGL apps in LWP windows (one lv_display per window, double-buffered shared memory, input devices).
    Links against `liblvgl.a`, the LVGL build without platform drivers (`mk/lvgl.mk`); the host preview uses
    `liblvgl-sdl.a`.
- **Services:**
  - `lbusd` (`shared/services/lbusd/`): the bus daemon — see [lbus.md](lbus.md).
  - `lumen-compositor` (`shared/services/compositor/`): display server and window manager — see [compositor.md](compositor.md).
- **PAL backends (`shared/pal/`):** `headless` (tests), `host-sdl` (developer machine); API in `shared/include/lumen/pal.h`.
  - `libkeymap` — keyboard layouts (evdev keycodes to keysyms and text), HID-to-evdev translation.
- **CLI:** `lbusctl` (`shared/cli/lbusctl/`).
- **Tests:** unit (`tests/unit`), integration with real processes (`tests/integration`), libFuzzer targets
  (`tests/fuzz`), QEMU boot suites (`tests/boot`); see [harness.md](harness.md).
