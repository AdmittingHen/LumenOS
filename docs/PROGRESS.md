# Progress

Order of work: PLAN.md §13. A box is checked only when its acceptance test passes in `make check` (§2).
Last updated: 2026-12-29.

## Phase 0 — Foundations
- [x] 0.1 Host setup (`tools/setup-host.sh`, `tools/doctor.sh`)
- [x] 0.2 Pinned dependencies (`deps/VERSIONS`, `tools/fetch-deps.sh`, `deps/lv_conf.h`) — LVGL 9.5.0, Limine 12.12.0
- [x] 0.3 Build system; `make host` builds an LVGL window (host preview)
- [x] 0.4 Test harness (`tools/qemu-test.py`): serial `[TEST]` protocol, isa-debug-exit, fw_cfg test mode,
      QMP screenshots with pixel checks, JUnit + Markdown reports; Core boots on UEFI + BIOS, 1–4 CPUs, v2 CPU model
- [x] 0.5 CI (`.github/workflows/ci.yml`) green on GitHub (run 52557090262), license check in CI;
      the QEMU suite ran with KVM on the GitHub runner

## Infrastructure (§2A)
- [ ] Stage 1: `nightly.yml`, `release.yml`, GitHub Pages repo index
- [ ] Stage 2: Proxmox self-hosted runner (when access is given)
- [ ] Stage 3: real hardware (later)

## Track S — Shared desktop (host SDL)
- [x] S0 Lumen Bus — `liblbus`, `lbusd`, `lbusctl`, activation, policy; unit + integration tests, 3 fuzzers (docs/lbus.md)
- [x] S1 libui + LWP — docs/lwp.md, `liblwp` (codec, connections, sealed memfd buffers), `libui` (LVGL windows),
      end-to-end test with a real LVGL app (frames, click, typing, resize, close), fuzzer
- [x] S2 Compositor/WM part 1 — `lumen-compositor` (headless + SDL PAL), LVGL scene, decorations, move/resize,
      focus/stacking, placement, maximize, quick tiling (keys + edge snap), desktops, window menu, Alt+Tab, minimize,
      fullscreen, keep-above, pings; scripted test with screenshots (docs/compositor.md)
- [ ] S2b effects/overview
- [x] S3 Design system + theme — design-system.md v0.2 (reviewed), tokens (3 themes × 6 accents, contrast-tested), libtheme (appearance settings, Inter/JetBrains Mono, LVGL theme, live switching), libui themed, compositor chrome (integrated title bars, the wick, elevation, themed menu/snap/wallpaper), style sheet renderer
- [ ] S4c Platform services  - [ ] S5 Apps first pass  - [ ] S6 System Settings
- [ ] S7 Libraries — [x] libconf (with fuzzer)  [x] libauth (accounts, Argon2id, login checks, faillog, lsudo timestamps; 2 fuzzers)  [x] liblumenfs (format 1.0, journaled implementation, fsck, tools, FUSE; crash test, fuzzer, POSIX suite — docs/lumenfs.md)  [ ] libfat  [ ] libgpt  [ ] libpkg  [ ] libhttp
- [ ] S8 Browser first pass
- [ ] S9 Theming + icon set  - [ ] S10 App suite to full parity  - [ ] S11 Greeter  - [ ] S12 Polish
- [ ] Gate S

## Track B — Lumen Linux
- [ ] B1 Toolchain + kernel  - [ ] B2 lumen-init  - [ ] B3 ueventd  - [ ] B4 PAL linux  - [ ] B5 Userland
- [ ] B6 Networking  - [ ] B7 ISO  - [ ] B8 Installer  - [ ] B9 GPU compositor  - [ ] B10 Wayland + Xwayland
- [ ] B11 Flatpak, D-Bus bridge, portals, PipeWire  - [ ] B12 LumenFS Linux driver
- [ ] Gate B

## Track A — Lumen Core
- [ ] A1 Boot + diagnostics  - [ ] A2 Memory  - [ ] A3 ACPI/interrupts/time  - [ ] A4 SMP + scheduler
- [ ] A5 User mode + processes  - [ ] A6 VFS + LumenFS  - [ ] A7 libc + userland  - [ ] A7b Dynamic linker
- [ ] A8 PCI + storage  - [ ] A8b VM integration (guest agent)  - [ ] A9 Input + USB  - [ ] A10 Display
- [ ] A11 Networking  - [ ] A12 Audio  - [ ] A13 Power  - [ ] A14 Hardening  - [ ] A15 Integration
- [ ] Gate A  - [ ] A16 Real hardware (later)  - [ ] A17 Core Wi-Fi (final stretch)

## Track C — Convergence
- [ ] C1 Browser (pushed scope)  - [ ] C2 Store  - [ ] C3 Installer  - [ ] C4 a11y + i18n (en, es)
- [ ] C5 Polish  - [ ] C6 Performance  - [ ] C7 Docs  - [ ] C9 Video + recorder  - [ ] C10 Secure Boot

## Next up
S4 (shell UI) on the themed libui, per §13 (S7 is done for libconf, libauth, liblumenfs; the other S7 libraries
follow later in the order).