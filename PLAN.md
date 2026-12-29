# LUMEN OS — Master Build Plan (for autonomous execution by Claude Sonnet)

> **You are the implementer.** This file is your complete specification. Execute it end to end
> without stopping to ask questions. Every decision you might need to ask about is either answered
> here or covered by the **Autonomy Rules** (§2). When something is truly ambiguous, choose the option
> that is simplest to make correct, record it in `docs/DECISIONS.md`, and keep going.

---

## 0. Mission

Build **Lumen OS**: a complete, graphical, multi-user, networked x86-64 operating system written in
**C (C17)**, with every pixel on screen rendered by **LVGL v9.5.x**. Ship it as **two editions** from
one monorepo, as separate source trees and **separate bootable ISOs**:

| Edition | Kernel | ISO | Purpose |
|---|---|---|---|
| **Lumen Core** | Our own kernel, written from scratch | `build/lumen-core.iso` | A real, from-scratch OS: our kernel, drivers, libc, network stack, userland |
| **Lumen Linux** | Linux 6.18 LTS (only the kernel) | `build/lumen-linux.iso` | Same desktop and apps on Linux hardware support, **plus Wayland, X11 (Xwayland) and Flatpak apps** |

**Both editions run the same desktop, the same apps, and the same package manager.** That is the key
architectural idea. Each edition implements a small **Platform Abstraction Layer (PAL)** plus a
POSIX-compatible syscall surface, and everything in `shared/` compiles unchanged for both. A third
PAL backend (**host/SDL2**) lets the entire desktop run as a normal window on the dev machine for
fast iteration and automated testing.

**Targets:** **VMs only for 1.0:** QEMU/KVM and Proxmox VE (q35 and i440fx, OVMF/UEFI and SeaBIOS).
Real x86-64 PCs (UEFI, AHCI/NVMe, xHCI USB, Intel/Realtek Ethernet, Intel HDA audio) come later (A16). Hybrid ISOs boot on both UEFI and legacy BIOS through **Limine**.

**Pinned versions (check upstream at the start of Phase 0 and pin exact tags in `deps/VERSIONS`):**
- LVGL **v9.5.x** (latest 9.5 patch tag)
- Limine **v12.x** (latest binary release branch)
- Linux **6.18.y LTS** (latest point release)
- musl (latest stable), mbedTLS (latest LTS branch), uACPI (latest tag), QuickJS (latest release)

### 0.1 Locked project decisions (these override anything else in this file)

| Topic | Decision |
|---|---|
| License | **MIT** for all Lumen code in **both** editions (§3.1). |
| Test targets | **VMs only for 1.0:** QEMU/KVM and Proxmox VE (q35 + i440fx, OVMF + SeaBIOS). Real hardware comes later (A16). |
| Build infrastructure | Stage 1: Claude Code's cloud environment + GitHub Actions. Stage 2: a self-hosted runner on Proxmox. Stage 3: real hardware (§2A). |
| CPU baseline | **x86-64-v2** (roughly 2009+ CPUs) with **runtime dispatch** to AVX2/FMA and AVX-512 paths for hot code (blits, blending, blur, memcpy, codecs). Never require more than v2 to boot. |
| Filesystem | **LumenFS**: our own journaling filesystem, the root filesystem on **both** editions (§5.8). Lumen Linux mounts it through our own kernel driver, built into the kernel (B12). FAT32 stays for the ESP. |
| Linux app compatibility | **Lumen Linux only:** a Wayland server in the compositor, plus Xwayland and Flatpak with Flathub (§5.9). Lumen Core runs Lumen-native apps only. |
| Video | Video player and screen recorder **in scope**, using an **LGPL-only FFmpeg build** (§5.10). |
| Browser | **Push further:** aim to render most modern websites on both editions (§11 C1). |
| Visual style | **Lumen's own visual identity** with Plasma's layout and features. Do not imitate Breeze (§5.11). |
| Languages | **English + Spanish** shipped; everything translatable. |
| Package hosting | Signed packages on **GitHub Releases**, the signed repo index on **GitHub Pages** (§2A.4). |
| Secure Boot | A **late phase** (C10): our own keys, which users enroll. Turn Secure Boot off until then. |
| Core Wi-Fi | The **final stretch phase** (A17), after real-hardware bring-up. |
| Name | Lumen OS: Lumen Core and Lumen Linux. |

---

## 1. Kickoff — first actions in a fresh session

1. Create the repo layout from §4. `git init`. Add this file as `PLAN.md` at the repo root.
2. Create `CLAUDE.md` at the repo root containing exactly:
   ```
   Read PLAN.md (the spec) and docs/PROGRESS.md (where we are) before doing anything.
   Follow the Autonomy Rules in PLAN.md §2. Never stop to ask questions; log decisions in docs/DECISIONS.md.
   After every milestone: run `make check`, update docs/PROGRESS.md, commit.
   ```
3. Read §0.1 (locked decisions) and §2A (build infrastructure).
4. Create `docs/PROGRESS.md` with every phase and milestone from §6 to §11 (plus the §2A infrastructure stages) as unchecked boxes.
5. Create `docs/DECISIONS.md`, `docs/BLOCKERS.md`, `docs/ARCHITECTURE.md`, and `THIRD_PARTY.md`.
6. Start Phase 0.

**Resume protocol (every new session or after context compaction):** read `CLAUDE.md` → `docs/PROGRESS.md`
→ `docs/BLOCKERS.md` → the `docs/` file for the subsystem you are about to touch. Then continue at the first
unchecked box. Never redo checked work unless a test shows a regression.

---

## 2. Autonomy Rules (non-negotiable)

1. **Never stop for questions.** Decide, log it in `docs/DECISIONS.md` (date, decision, alternatives, reason), continue.
2. **Test-gated progress.** A milestone is done only when its acceptance tests pass in `make check`.
   No checkbox without a passing test.
3. **Commit after every green milestone.** Message format: `[track/phase] milestone: summary`.
4. **Getting stuck:** after 3 genuinely different attempts at the same failure, write the symptom, what
   you tried and your best hypothesis to `docs/BLOCKERS.md`. Put a clearly marked stub in place
   (`/* BLOCKER-nn: ... */`), and move to the next item that does not depend on it. Revisit blockers at
   the end of each phase.
5. **No silent stubs.** Every unimplemented path returns an error (`-ENOSYS`, `-ENOTSUP`) and logs it once.
   Never fake success.
6. **Keep files small.** Aim for under 800 lines per `.c` file, with one responsibility each. This keeps
   files readable within your context window.
7. **Document as you go.** Each subsystem gets `docs/<subsystem>.md`: purpose, data structures, locking
   rules, and the public API. Future sessions depend on these.
8. **Use only allowed third-party code (§3).** Everything else is written by us. Never copy GPL code into
   non-GPL trees.
9. **Warnings are errors.** Build with `-Wall -Wextra -Werror` (vendored code is exempt in its own
   compile rule). Run host-testable code under `-fsanitize=address,undefined`.
10. **Verify visually.** For any GUI milestone, capture a QEMU `screendump` (or SDL screenshot), convert it
    to PNG, and **look at it with your image-reading tool** before checking the box. Save the reference
    shots in `tests/screens/`.
11. **Order of work:** Phase 0 → Shared GUI on host (S) → Lumen Linux (B) → Lumen Core (A) → Convergence (C).
    The Linux track gets a working desktop ISO early and proves the shared layer before the long
    custom-kernel journey.
12. **Long builds and QEMU runs** use timeouts (`timeout 600`). KVM may not be available, so assume TCG,
    keep test images small, and use `-smp 4 -m 2G` by default.

---

## 2A. Build, CI and test infrastructure (staged)

### 2A.1 Stage 1 — Claude Code cloud environment + GitHub Actions (now)
- **Your own session (Claude Code cloud):** assume **no KVM**. Run QEMU with TCG (`-accel tcg,thread=multi`),
  keep test images small, and run only the tests for what you just changed (`make check-quick`
  plus the suite for the touched subsystem). At the start of every session, check for KVM
  (`test -w /dev/kvm`) and use `-accel kvm` if it happens to be there.
- **GitHub Actions** is the source of truth for the full suite. Workflows in `.github/workflows/`:
  - `ci.yml` (every push and PR): host build + unit tests with sanitizers, the SDL desktop screenshot suite
    (under `xvfb-run`), `lumen-linux.iso` and `lumen-core.iso` builds, and the QEMU boot suites. On `ubuntu-latest`, try to
    enable KVM (add a udev rule giving the runner user access to `/dev/kvm` with
    `KERNEL=="kvm", GROUP="kvm", MODE="0666"`, then reload udev); fall back to TCG automatically
    if it fails. GitHub says nested virtualization on its runners works but **isn't officially supported**,
    so the suite must pass on TCG too, just with longer timeouts.
  - Matrix: `{edition: core, linux} × {firmware: ovmf, seabios} × {cpu: Nehalem (v2 only), Haswell (AVX2), max} × {smp: 1, 4}`.
    Use the full matrix nightly and a reduced one on pushes.
  - **Caching:** the Linux kernel build, the musl sysroot, FFmpeg, Mesa and the Flatpak stack are cached by
    hashes of their config files (`actions/cache`). Split the kernel build into its own job.
  - **Artifacts:** both ISOs, serial logs, QEMU screenshots (PNG), and a test report (JUnit XML plus a Markdown
    summary posted in the job summary). Keep failure screenshots for 14 days.
  - `nightly.yml`: the full matrix, the 30-minute `sysfuzz` + desktop stress run, and the browser compatibility suite.
  - `release.yml` (on tag `v*`): builds and signs everything and publishes it (§2A.4).
- **Reading CI from your session:** use `gh run list`, `gh run view --log-failed` and `gh run download` to fetch
  logs and screenshots, and look at screenshots with your image tool. Push a branch, wait for CI, then fix and repeat.
  Never merge red.
- The runner jobs have time limits, so split long QEMU suites into shards (`tools/qemu-test.py --shard i/n`).

### 2A.2 Stage 2 — Proxmox (when Ben gives access)
- A **self-hosted GitHub Actions runner** in an LXC container or VM on the Proxmox host, label `proxmox`.
  Workflows that need it use `runs-on: [self-hosted, proxmox]` and are skipped while no runner with that label is online.
- `tools/proxmox/`: scripts that use the Proxmox API (an API token kept as a repo secret, never in code) to
  upload the ISO to storage, create a VM from a template per test configuration (VirtIO SCSI single,
  VirtIO Block, SATA (AHCI), VirtIO net, e1000, VirtIO GPU and std VGA displays, OVMF and SeaBIOS,
  q35 and i440fx, 1–8 vCPUs), boot, read the serial console (a `serial0` socket), take screenshots through
  the API or VNC, and destroy the VM.
- Acceptance for Stage 2: every Gate B and Gate A scenario passes on real Proxmox VMs, including
  **Proxmox integration**: the guest agent (§9.2 A8b) reports the IP and OS info in the Proxmox UI,
  the Shutdown and Reboot buttons work, and the console works through noVNC.

### 2A.3 Stage 3 — Real hardware (later)
Phase A16. The same harness, with a USB or PXE boot path and logs read back from the ESP. Machines get listed in
`docs/hardware.md` when Ben adds them.

### 2A.4 Release and package hosting (GitHub)
- `.lpk` packages and both ISOs (plus `SHA256SUMS`) are uploaded to a **GitHub Release** for each version.
- The repo index (`INDEX.gz`, signed with Ed25519) and package metadata are published to **GitHub Pages**
  (`https://<owner>.github.io/lumen-repo/<edition>/<channel>/`). Package entries point at the Release asset URLs.
- Channels: `stable`, `testing`, `nightly`. The signing key is a GitHub Actions secret, used only in `release.yml`.
  Its public key is built into lpkg; a key-rotation procedure is written down in `docs/release.md`.

---

## 3. Third-party code policy

**Allowed (vendored under `deps/`, pinned, with licenses listed in `THIRD_PARTY.md`):**

| Dependency | Used by | Why it isn't ours |
|---|---|---|
| Limine | both | Bootloader (BIOS+UEFI, Limine and Linux boot protocols) |
| LVGL 9.5.x | shared | Required graphics library |
| uACPI | Core | ACPI AML interpreter (needed for shutdown, battery, lid, IRQ routing); writing AML is a project of its own |
| mbedTLS (LTS) | shared | TLS 1.2/1.3. **Never write our own TLS.** |
| Monocypher | shared | Ed25519 (package signatures), Argon2i (password hashing), BLAKE2b, ChaCha20 |
| miniz | shared | DEFLATE/zlib/gzip (HTTP, PNG, packages) |
| stb_image, stb_truetype, stb_vorbis | shared | Image decoding, TTF rasterizing (or LVGL's built-in tiny_ttf), OGG |
| minimp3, dr_flac, dr_wav | shared | Audio decoding |
| QuickJS | shared | JavaScript engine for the browser (Phase C only) |
| musl `src/math` (MIT) | Core | libm for our libc |
| Mozilla CA bundle | shared | TLS root certificates |
| Fonts: Inter, Noto Sans, JetBrains Mono (OFL) | shared | UI and monospace fonts |
| Linux kernel, linux-firmware (subset) | Linux | Kernel for the Linux edition |
| musl libc | Linux | libc for the Linux edition (dynamic, Alpine-style, because Flatpak, Wayland and FFmpeg need shared libraries; Lumen's own tools may stay static) |
| wpa_supplicant | Linux | WPA2/WPA3 Wi-Fi authentication |
| Mesa (EGL/GBM/GLES) | Linux (B9, now required) | GPU compositing, and `linux-dmabuf` import for Wayland clients; a software fallback is kept |
| libwayland, wayland-protocols | Linux (B10) | Wayland wire protocol library and the protocol XML; the compositor logic is ours |
| Xwayland (+ pixman, libxcb, libX11 and friends) | Linux (B10) | Running X11 apps (Steam, older apps) |
| Flatpak, bubblewrap, ostree, xdg-dbus-proxy, GLib, libarchive, curl, gpgme, AppStream | Linux (B11) | Flatpak and Flathub support |
| dbus-broker (or dbus-daemon) | Linux (B11) | The D-Bus session and system buses that Flatpak, portals and Linux apps expect; bridged to lbus |
| xdg-desktop-portal (frontend) | Linux (B11) | The portal frontend; the **Lumen portal backend is ours** |
| PipeWire + WirePlumber | Linux (B11) | Audio and screen-cast streams for Linux apps; audiod's Linux backend sits on top of it |
| FFmpeg (**LGPL-only build**: no `--enable-gpl`, no `--enable-nonfree`) + dav1d, libvpx, Opus, SVT-AV1 | both (§5.10) | Video and audio codecs for the video player, recorder and browser media |
| brotli (MIT) | shared | WOFF2 web fonts and `br` HTTP encoding in the browser |
| ThorVG (bundled with LVGL) | shared | SVG for icons and the browser |
| libfuse (host only) | tools | `lumenfs-fuse` for testing LumenFS on the dev machine and in CI |
| stb_image_write | shared | Saving PNG/JPEG/BMP in the screenshot tool and image viewer |

**Written by us:** the Core kernel, every Core driver, the Core libc, the Core TCP/IP stack, **LumenFS**
(the library, the Core driver, the Linux kernel driver, mkfs, fsck and the FUSE tool), the FAT32 driver and formatter,
the Wayland compositor logic, the Lumen portal backend, the lbus↔D-Bus bridge, init and service managers (both editions), the compositor and window
protocol, the shell, coreutils, every app, the browser engine (HTML/CSS/layout/rendering/HTTP), the
package manager, the installer, the login and auth stack, and the audio server.

### 3.1 Licensing (MIT, the same for both editions)
- **All Lumen code is MIT**, in both editions, the LumenFS Linux driver included. Every source file begins with
  `// SPDX-License-Identifier: MIT` plus a copyright line; `LICENSE` at the root holds the MIT text.
  MIT is the most compatible choice: MIT code can be combined with GPLv2, GPLv3, LGPL, AGPL, Apache 2.0 and
  BSD code without any change to Lumen's own license.
- **The LumenFS Linux driver** (`linux/fs/lumenfs/`) is MIT source and declares
  `MODULE_LICENSE("Dual MIT/GPL")`, one of the license strings the Linux kernel accepts. So it can use
  GPL-only kernel symbols and won't taint the kernel, while staying MIT for every other use. (Once it is built
  into the Linux kernel binary, that combined binary is under the GPLv2, like the rest of the kernel.)
- **LGPL dependencies (FFmpeg, GLib, Flatpak and friends)** are always **dynamically linked** as shared
  libraries, so users can replace them. That makes the dynamic linker (A7b) **required** on Lumen Core.
  Never enable FFmpeg's `--enable-gpl` or `--enable-nonfree`. CI checks this by asserting `ffmpeg -L` reports LGPL.
- **GPL programs** (the Linux kernel, bubblewrap and others) run as separate programs or as the kernel, which keeps
  them apart from Lumen's MIT code. Because the Lumen Linux ISO contains GPL binaries, every Release also publishes
  the matching **source tarballs** (`release.yml` gathers them), as the GPL requires.
- `tools/license-check.py` (in CI) checks for the SPDX header in our files, makes sure no copyleft code is copied
  into `shared/`, `core/` or our `linux/` sources, and creates `THIRD_PARTY.md` with every dependency's license text.

---

## 4. Repository layout

```
lumen/
├── PLAN.md  CLAUDE.md  THIRD_PARTY.md  Makefile
├── mk/                     # shared make fragments: toolchain.mk, rules.mk, iso.mk
├── deps/                   # vendored third-party code (see §3) + VERSIONS
├── shared/                 # EVERYTHING that runs on both editions
│   ├── include/lumen/      # public headers: pal.h, lwp.h (window protocol), ui.h, pkg.h ...
│   ├── lib/
│   │   ├── liblwp/         # window protocol client+server library
│   │   ├── libui/          # LVGL bootstrap for apps: window display driver, input, theme, widgets
│   │   ├── liblumenfs/     # LumenFS format logic: read/write, journal, mkfs, fsck (host-testable; §5.8)
│   │   ├── libmedia/       # FFmpeg wrapper: playback, A/V sync, recording (§5.10)
│   │   ├── libfat/         # FAT32 read/write + mkfs (ESP)
│   │   ├── libgpt/         # GPT read/write
│   │   ├── libhttp/        # HTTP/1.1 client, cookies, redirects, chunked, gzip, TLS via mbedTLS
│   │   ├── libhtml/        # HTML tokenizer/tree builder, DOM
│   │   ├── libcss/         # CSS parser, selectors, cascade, computed style
│   │   ├── liblayout/      # block/inline/flex layout, text shaping (simple), painting to LVGL canvas
│   │   ├── libpkg/         # package format, index, deps solver, transactions
│   │   ├── libauth/        # passwd/shadow/group parsing, Argon2 verify, sessions
│   │   └── libconf/        # INI-style config parser used by all services
│   ├── services/
│   │   ├── compositor/     # lumen-compositor: display owner, window manager, input routing
│   │   ├── shell-ui/       # desktop shell: taskbar, launcher, tray, notifications, lock screen
│   │   ├── greeter/        # graphical login manager
│   │   ├── audiod/         # audio server: mixing, per-app volume, device selection
│   │   ├── netd/           # network manager front-end (talks to edition-specific backend via PAL)
│   │   └── notifyd/        # notification daemon
│   ├── apps/               # terminal, files, editor, settings, sysmon, browser, images, music,
│   │                       # calculator, clock, store (pkg GUI), installer, screenshot, help, mines
│   ├── cli/                # lsh (shell), coreutils, lpkg CLI, useradd/passwd/su/login, netctl ...
│   └── pal/
│       ├── host-sdl/       # PAL backend for dev machine (SDL2) — for fast tests
│       ├── linux/          # PAL backend for Lumen Linux (DRM/KMS, evdev, ALSA, netlink)
│       └── core/           # PAL backend for Lumen Core (our syscalls)
├── core/                   # LUMEN CORE edition only
│   ├── kernel/             # arch/x86_64, mm, sched, fs, net, drivers, ipc, security, acpi glue
│   ├── libc/               # our POSIX libc (+ crt0, ld.so later)
│   ├── init/               # core-init (PID 1)
│   └── iso/                # limine.conf, ISO tree template
├── linux/                  # LUMEN LINUX edition only
│   ├── kernel-config/      # lumen_defconfig fragments
│   ├── init/               # lumen-init (PID 1), ueventd (device manager), firmware loader
│   ├── fs/lumenfs/         # LumenFS Linux kernel driver (MIT, MODULE_LICENSE "Dual MIT/GPL")
│   ├── wayland/            # Wayland server glue, Xwayland WM, xdg-desktop-portal-lumen, lbus-dbus-bridge, polkit shim
│   ├── backends/           # netd-linux (netlink, DHCP, wpa_supplicant control), power, sysinfo
│   └── iso/
├── tests/                  # host unit tests, QEMU harness, QMP input scripts, reference screens
├── .github/workflows/      # ci.yml, nightly.yml, release.yml (§2A)
├── tools/                  # setup-host.sh, qemu-run.sh, qemu-test.py, mkinitrd.py, mkpkg.py, repo tools
└── docs/                   # PROGRESS, DECISIONS, BLOCKERS, ARCHITECTURE, one file per subsystem
```

**Top-level make targets:** `make host` (SDL desktop), `make linux-iso`, `make core-iso`, `make all`,
`make check` (all tests runnable at the current stage), `make run-linux`, `make run-core`,
`make run-core-hw` (writes a USB image), `make clean`.

---

## 5. Cross-cutting architecture

### 5.1 Process model and the window system
- **Multi-process desktop.** `lumen-compositor` owns the display and input devices. Every app is a
  separate process with its own LVGL instance.
- An app creates a window through **LWP (Lumen Window Protocol)** over a Unix domain socket at
  `$XDG_RUNTIME_DIR/lumen/compositor.sock`. The app allocates **sealed shared-memory buffers** (`memfd`)
  and passes the fds to the compositor with `SCM_RIGHTS` (spec: docs/lwp.md).
- The app's LVGL display driver renders into that buffer (ARGB8888, double-buffered). In `flush_cb` it
  sends `COMMIT{damage rects}`. The compositor composites damaged regions with decorations, shadows
  (LVGL 9.5 drop-shadow/blur where cheap), the cursor, and the shell layers, then flushes to the PAL display.
- Input: the compositor routes pointer, keyboard and scroll events to the focused or hovered window as
  LWP events. `libui` turns them into LVGL `indev` reads.
- **LWP messages** (little-endian, length-prefixed, version-negotiated in `HELLO`):
  `HELLO, CREATE_WINDOW(w,h,title,flags:normal|dialog|popup|panel|fullscreen), WINDOW_BUFFER(fd,stride),
  COMMIT(rects), CONFIGURE(w,h,state) / ACK_CONFIGURE, SET_TITLE, SET_ICON, SET_MIN_SIZE, CLOSE_REQUEST,
  DESTROY, POINTER_{ENTER,LEAVE,MOTION,BUTTON,AXIS}, KEY(keycode,keysym,utf8,mods,pressed), FOCUS_{IN,OUT},
  CLIPBOARD_{OFFER,REQUEST,DATA}, DRAG_{START,DROP}, CURSOR_SET, NOTIFY, SCALE(factor), PING/PONG`,
  plus the shell-only extensions (allowed only for the session's shell-ui and system apps, checked by
  peer uid and binary path): `LAYER_SURFACE(layer,anchor,exclusive_zone,output)` for panels, OSDs, the
  lock screen and the desktop; `EMBED_SURFACE` for out-of-process widgets; `WINDOW_LIST/WINDOW_EVENT`
  (the task manager feed with app id, title, icon, state, desktop and output); `WINDOW_ACTION` (activate,
  minimize, close, move to desktop); `THUMBNAIL_SUBSCRIBE(window, max_size)` (scaled live previews);
  `CAPTURE(output|window|region)` (screenshots through the portal); `OUTPUT_LIST/OUTPUT_CONFIGURE`
  (displays); `INPUT_CONFIGURE` (keyboard, touchpad and pointer settings); `IDLE_INHIBIT`; `GLOBAL_SHORTCUT_GRAB`.
  The full window-manager spec is in §7.0.2.
- The window manager handles move, resize from edges, maximize, minimize, snap left/right/top, Alt+Tab,
  Super for the launcher, keyboard shortcuts, multiple workspaces, HiDPI scale (1×, 1.25×, 1.5×, 2×), and
  marking unresponsive windows (PING timeout) with a "force quit" dialog.
- Layers: background (wallpaper) → normal windows → panels (taskbar) → notifications → lock screen.

### 5.2 PAL — Platform Abstraction Layer (`shared/include/lumen/pal.h`)
Shared code uses **POSIX** for files, sockets, poll, threads, mmap, time and processes. The PAL covers
only what POSIX doesn't:
```c
/* display (compositor only) */  pal_display_open/info/flip/set_mode/close
/* input (compositor only) */    pal_input_open/poll_fd/read_event      (kbd, mouse, touchpad, tablet)
/* audio (audiod only) */        pal_audio_open(dev,fmt)/write/latency/list_devices/set_hw_volume
/* power */                      pal_power_shutdown/reboot/suspend/battery_info/lid_state
/* sysinfo */                    pal_sys_cpu_usage/mem/proc_list/uptime/hostname/os_release
/* net config (netd only) */     pal_net_list_ifaces/set_up/dhcp_start/set_static/wifi_scan/wifi_connect
/* storage (installer) */        pal_disk_list/open_raw/rescan_partitions
/* time */                       pal_rtc_get/set, pal_timezone_set
```
Backends: `pal/host-sdl` (SDL2 window, fake power and net), `pal/linux`, `pal/core`. Each backend gets a
conformance test (`tests/pal_conformance.c`) that runs on all three.

### 5.3 Filesystem hierarchy (both editions)
`/bin /sbin /lib /etc /home /root /tmp /var /run /dev /proc /sys(Linux only) /boot /usr/share/{fonts,icons,wallpapers,lumen} /apps/<pkg>`
- Config: `/etc/lumen/*.conf` (libconf INI). User config: `~/.config/lumen/`.
- Users: `/etc/passwd`, `/etc/group`, `/etc/shadow` (mode 0600, Argon2id hashes in PHC string format).

### 5.4 Services and boot flow (both editions)
PID 1 (`core-init` / `lumen-init`) mounts filesystems, starts the device manager (Linux) or enumerates
devices (Core), then reads `/etc/lumen/services/*.conf` and supervises services with dependencies,
restart policies and logs to `/var/log/<svc>.log`. Order: `logd → netd → audiod → notifyd →
compositor → greeter`. After login the greeter starts the user session (`shell-ui` plus autostart apps)
with the user's uid/gid. A text-mode fallback is `Ctrl+Alt+F2` or the kernel argument `lumen.text=1`,
which gives `login` on a framebuffer/serial console.

### 5.5 Package system (`lpkg`)
- Package file `name-version-arch.lpk`: a tar archive (our own tar writer/reader) compressed with gzip,
  containing `MANIFEST` (name, version, arch=`core-x86_64|linux-x86_64|any`, depends, conflicts,
  provides, files with BLAKE2b hashes), `payload/`, optional `scripts/{pre,post}-{install,remove}`, and
  `SIGNATURE` (Ed25519 over the manifest).
- Repos: `/etc/lumen/repos.conf`. The index is `INDEX.gz`, signed. Transport is HTTPS through libhttp.
- Database `/var/lib/lpkg/`: installed manifests plus a journal. **Transactions are atomic**: stage →
  verify → apply → commit, with rollback on failure and `lpkg rollback` to the previous generation.
- Dependency solver: version constraints (`>=,<=,=,<,>`), a topological install order, and conflict
  detection with clear errors.
- CLI: `lpkg update|install|remove|upgrade|search|info|list|files|owner|verify|rollback|build`.
- `tools/mkpkg.py` and `make repo` build a local repo of every app and component. A tiny HTTP server
  (`tools/repo-serve.py`) serves it for QEMU tests (user-mode networking reaches the host at 10.0.2.2).
- The base system is itself packages, so updates use the same path.

### 5.6 Security model (both editions)
- Users and groups (`root`, `wheel`, `audio`, `video`, `input`, `netdev`). Device node permissions are
  enforced by group. `su` and `sudo-lite` (`lsudo`) for wheel members, with password re-prompt and a
  5-minute timestamp.
- Login: Argon2id verify (Monocypher), constant-time compare, 3-try delay, and `faillog`.
- The compositor checks the peer uid (`SO_PEERCRED`); one session per user. The lock screen re-authenticates.
- Core kernel hardening: NX, SMEP, SMAP, UMIP, W^X for all mappings, user ASLR (stack, heap, mmap,
  PIE base), KASLR via Limine, stack canaries (`-fstack-protector-strong`), guard pages on kernel stacks,
  and copy_from/to_user with fault fixups. Syscall arguments are validated everywhere.
- Linux edition: hardened kernel config (lockdown=integrity, init_on_alloc, stack protector, no `/dev/mem`).

### 5.7 Coding standards
C17, `clang` everywhere (`--target=x86_64-elf` for Core, musl sysroot for Linux, native for host).
Kernel: `-ffreestanding -fno-pic -mno-red-zone -mcmodel=kernel -mgeneral-regs-only` (save SIMD state for
user threads only). Naming: `subsys_verb_noun()`. Errors are negative errno values. Every lock has a
documented order in `docs/locking.md`. No VLAs. No recursion in the kernel.

### 5.8 LumenFS — our journaling filesystem (root filesystem on both editions)
- **On-disk format** (versioned spec in `docs/lumenfs-format.md`, written **before** any code, with a
  hexdump-annotated example image): 4 KiB blocks, 64-bit block numbers, a superblock with a backup copy and
  feature flags (compat, ro-compat, incompat), block groups with allocation bitmaps, 256-byte inodes
  (mode, uid, gid, size, nanosecond a/m/c/btime, link count, flags, generation, inline data for small files
  and symlinks), **extent trees** for file data, **B+tree directories** with hashed names (fast with 100k+
  entries), extended attributes (inline plus an xattr block) for ACLs, security labels and OSTree/Flatpak
  metadata, hard links, sparse files, `fallocate`, and a 128-bit volume UUID and label.
- **Journaling:** a write-ahead physical journal with transactions; **metadata journaling** by default,
  `data=journal` optional. A journal commit block with a CRC32C checksum, replay at mount, ordered mode (data blocks written
  before the metadata that points at them). **CRC32C checksums on every metadata block** (superblock,
  group descriptors, inodes, extent nodes, directory nodes, the journal).
- **Shared implementation:** `shared/lib/liblumenfs/` holds the format logic (no OS calls, accessed through a
  block-device ops table), used by mkfs, fsck, the FUSE tool, the Core kernel driver and the installer.
  The Linux driver (`linux/fs/lumenfs/`) is a native Linux VFS filesystem (it uses the page cache and the Linux
  jbd2-style patterns but **our own journal code**), and shares format headers with liblumenfs.
- **Tools:** `mkfs.lumenfs`, `fsck.lumenfs` (checks and repairs, journal replay), `lumenfs-tune` (label, features),
  `lumenfs-debug` (inspect inodes and blocks), `lumenfs-fuse` (host only).
- **Testing (required before either kernel uses it):** a host unit-test suite; a **crash-consistency test**
  that records every block write, then replays it to a random cut-off point thousands of times and checks that
  fsck finds no corruption after journal replay; a fuzzer over corrupted images (fsck must never crash); a
  POSIX semantics suite (rename atomicity, hard links, sparse files, xattrs, `O_APPEND`, fsync) run against
  `lumenfs-fuse`, the Core driver and the Linux driver; and `fsstress`/`xfstests`-style workloads on Lumen Linux.
- Snapshots are **not** in 1.0; reserve an incompat feature bit so copy-on-write snapshots can come later.

### 5.9 Linux application compatibility (Lumen Linux only)
- **Wayland:** `lumen-compositor` on Lumen Linux is **also a Wayland compositor**. The window manager,
  decorations, effects and shell integration are shared with LWP windows, so a Wayland window
  behaves exactly like a native Lumen window (Overview, Alt+Tab, tiling, rules, thumbnails).
  Protocols to implement: `wl_compositor`, `wl_subcompositor`, `wl_shm`, `wl_seat` (pointer, keyboard
  with xkb keymaps generated from our keymap tables, touch), `wl_output`, `wl_data_device` (clipboard and DnD,
  bridged to the Lumen clipboard), `xdg_wm_base`/xdg-shell, `xdg-decoration` (server-side by default),
  `linux-dmabuf` (GL import through Mesa; CPU fallback for linear buffers), `wp_viewporter`,
  `wp_fractional_scale_v1`, `wp_cursor_shape`, `xdg_activation_v1`, `idle_inhibit`,
  `primary_selection`, `pointer_constraints` + `relative_pointer` (games), `text_input_v3` (stretch),
  `xdg-output`, `presentation_time`, `tearing_control` (games), `wlr-layer-shell` (for third-party panels, stretch).
- **Xwayland:** started on demand when an X11 client connects. Our own minimal X window manager (in the
  compositor, through XCB) handles X11 window placement, titles, decorations and focus. Steam must start, log in
  and run a Proton game in a test with an emulated GPU (`virtio-gpu-gl`); log the result.
- **Flatpak:** installed and configured with the **Flathub** remote. **Per-user installs by default**
  (`flatpak --user`), so no polkit is needed. A system-wide install goes through Lumen's auth agent, which the
  Lumen polkit-compatible shim supports (a small D-Bus service of ours implementing `org.freedesktop.PolicyKit1.Authority`
  and backed by our auth rules).
- **D-Bus bridge:** dbus-broker runs the system and session buses. `lbus-dbus-bridge` (ours) exposes Lumen services
  under the standard freedesktop names Linux apps expect: `org.freedesktop.Notifications`,
  `org.kde.StatusNotifierWatcher` + `StatusNotifierItem` (tray icons), `org.mpris.MediaPlayer2.*` (media controls),
  `org.freedesktop.ScreenSaver` (inhibit), `org.freedesktop.secrets` (the Secret Service API backed by
  lumen-keyring), and `org.freedesktop.FileManager1`.
- **Portals:** `xdg-desktop-portal-lumen` (ours) implements FileChooser (our dialog), OpenURI,
  Screenshot, ScreenCast (PipeWire streams from the compositor's capture path), Notification, Settings
  (color scheme, accent color and fonts from the Lumen theme), Inhibit, Account, Email, AppChooser, Access and Background.
- **Audio:** PipeWire + WirePlumber run per session on Lumen Linux. The Lumen audiod Linux backend uses PipeWire,
  so per-app volume in the tray covers Linux apps too.
- **Look of Linux apps:** ship Lumen-matched GTK 3/4 (CSS) and Qt (a Kvantum-style theme or a QStyle plugin,
  stretch) themes, icon theme exported in freedesktop format, and cursor theme exported as Xcursor. The
  Settings portal provides the dark or light preference.
- **Store integration:** the Store app lists Lumen packages **and** Flathub apps (through libflatpak and
  AppStream data), with a source label on each.
- `.desktop` files from Flatpak exports (`~/.local/share/flatpak/exports/share/applications`) are read by the
  app registry, so Linux apps appear in the launcher, search, task manager and default-app settings.

### 5.10 Media (FFmpeg, LGPL build)
- `libmedia` (ours) wraps FFmpeg: demuxing, decoding (software; VA-API on Lumen Linux is a stretch),
  audio resampling to audiod's format, video frames converted to ARGB8888 with libswscale (SIMD), and an
  A/V sync clock using audio as the master clock, frame dropping and seeking. Encoding for the recorder: **AV1 (SVT-AV1) or
  VP9 (libvpx) + Opus in WebM/MKV**. H.264/HEVC **decoding** uses FFmpeg's own LGPL decoders.
- Used by the Video app, the screen recorder, the browser's `<video>`/`<audio>`, the Music app (more formats), and
  the Files thumbnailer (video frame thumbnails).
- On Lumen Core: port FFmpeg and its codec libraries to our libc (pthreads, mmap, SIMD through NASM/yasm),
  built as shared libraries.
- Note in `docs/media.md` that some codecs are covered by patents in some countries; the build is LGPL-only and
  has no GPL encoders.

### 5.11 Visual identity (ours, not Breeze)
Before S3, write `docs/design-system.md` and render a **style sheet image** (a single host-SDL screenshot
showing the palette, type scale, every widget state, a window, the panel and a dialog). Look at it, iterate, then lock it in.
Requirements: a distinct identity that doesn't resemble Breeze, Windows, macOS or GNOME; light and dark
schemes with a signature accent color (the user can change it); a type scale, spacing grid, corner radii,
elevation and shadow levels, motion curves and durations, an icon style guide (stroke width, grid,
corner treatment, color usage) that the icon generator follows, and a wallpaper set generated in code
(`tools/wallgen/`) matching the palette. The layout and features still follow Plasma (§7.0).
The theme names stay Lumen Light, Lumen Dark and Lumen Twilight.

---

## 6. Phase 0 — Foundations (both tracks)

**0.1 Host setup.** `tools/setup-host.sh` detects apt/dnf/pacman and installs clang, lld, llvm,
nasm, make, python3, xorriso, mtools, qemu-system-x86, ovmf, libsdl2-dev, flex, bison, bc, libelf-dev,
libssl-dev, cpio, libfuse3-dev, meson, ninja, pkg-config, xvfb, gh (GitHub CLI), git and musl-tools. *Accept:* `tools/doctor.sh` prints all OK.

**0.2 Vendoring.** Fetch every §3 dependency at its pinned tag into `deps/` and record it in
`deps/VERSIONS` and `THIRD_PARTY.md`. Create `deps/lv_conf.h` (§10). *Accept:* `make deps-check` verifies hashes.

**0.3 Build system.** Top-level Makefile, `mk/*.mk`, three toolchain profiles (host, linux-musl,
core-elf), out-of-tree build into `build/<profile>/`. *Accept:* `make host` builds an empty LVGL demo window.

**0.4 Test harness.** `tools/qemu-test.py`: boots an ISO headless with
`-serial stdio -display none -device isa-debug-exit`, plus a QMP socket. It parses `[TEST] name PASS|FAIL`
lines from serial, enforces timeouts, sends keystrokes and mouse events through QMP, and takes
`screendump` screenshots and converts them to PNG. Host unit test runner: `tests/unit/*.c`, built with
sanitizers. *Accept:* the harness self-test passes against a trivial Limine "hello" kernel.

**0.5 CI.** Create the GitHub repository (public, MIT), add `ci.yml` per §2A.1 with the KVM-or-TCG
detection, caching and artifact upload, `tools/license-check.py`, and branch protection that requires CI to pass.
*Accept:* a push runs the pipeline green, and `gh run view` from your session shows the job summary.

---

## 7. Track S — Shared desktop on host (SDL)

Build the full desktop in `shared/` against `pal/host-sdl`, so it is mature before either kernel needs it.

### 7.0 Desktop Environment Specification — KDE Plasma 6 is the baseline

**The bar:** someone who uses KDE Plasma every day should find every feature they rely on here, in the
same places and with the same shortcuts. If a Plasma feature isn't on this list and you notice it,
treat it as in scope unless it appears in §7.0.12 (explicit exclusions). Match Plasma's layout and
features, but use **Lumen's own visual identity** (§5.11). Don't copy KDE artwork, themes or code.
All of this runs on both editions; it is all LVGL plus our compositor.

#### 7.0.1 The Lumen Bus (`lbus`) — desktop IPC (the D-Bus equivalent)
Plasma-class integration needs a message bus, so build one before the shell:
- `lbusd` runs one system bus (`/run/lumen/system.bus`) and one bus per session. It works over Unix sockets with `SO_PEERCRED`.
- Features: named services, object paths, method calls with replies, signals with subscriptions,
  properties with change notifications, activation on demand (starting a service on first call, from
  `/usr/share/lumen/bus-services/*.conf`), and a type system (int, uint, double, bool, string, bytes, array,
  dict, fd). It uses a compact binary encoding in `liblbus`, with a CLI `lbusctl call|monitor|list|introspect`.
- Standard interfaces (headers in `shared/include/lumen/ifaces/`): `Notifications`, `MediaPlayer`
  (MPRIS-like: play/pause/next/metadata/art/position), `StatusItem` (tray icons and menus from apps),
  `Jobs` (progress of long tasks), `Settings` (change signals for theme/fonts/scale/locale),
  `Clipboard`, `GlobalShortcuts`, `PowerManagement` (inhibit sleep/lock, profiles), `Devices`
  (removable media), `Auth` (the admin prompt agent), `Keyring`, `Portal` (file chooser, screenshot,
  open-URI), `Search` (search providers), `Session` (logout/restart/save state).

#### 7.0.2 Compositor and window manager (KWin-class) — `lumen-compositor`
- **Window management:** move/resize (edges, Alt+drag, Alt+right-drag resize, Alt+middle-drag),
  maximize (also vertical/horizontal only), minimize, fullscreen, keep above/below, shade, show on all
  desktops, move to desktop or screen, title bar double-click/middle-click/wheel actions (configurable),
  a window menu (Alt+F3) with every action, a close-confirm path for unresponsive apps (a kill dialog
  after a PING timeout), and focus policies (click to focus, focus follows mouse, focus stealing
  prevention levels).
- **Placement:** smart, centered, under mouse, cascade; per-app remembered geometry.
- **Tiling (Plasma-style):** quick tiling to halves and quarters (Super+arrows, drag to edges and corners),
  plus the **custom tiling editor** (Super+T): user-defined zones per screen, Shift-drag a window into a
  zone, and resizing a shared edge resizes its neighbours.
- **Window rules:** match by app id, title (regex), or window type → force position, size, desktop, screen,
  above/below, no border, opacity, minimized, fullscreen, skip taskbar/switcher, shortcut. Edited in Settings.
- **Virtual desktops:** any count in a grid of rows × columns, named. Switch with Ctrl+F1..F4, Ctrl+Super+arrows,
  a 3/4-finger swipe, or the pager; optional wrap-around; desktop-switch OSD.
- **Activities (milestone S12b, stretch):** separate sets of desktops, wallpapers, widgets and recent files.
- **Task switcher (Alt+Tab):** layouts thumbnail grid, large icons, compact list, cover/flip-lite. Alt+` cycles
  windows of the same app. Options: current desktop only, minimized windows last, group by app.
- **Overview (Super+W, 4-finger swipe up):** every window scaled into a grid with a desktop strip at the top,
  drag windows between desktops, type to search (the same providers as the launcher search, §7.0.4).
  **Desktop grid** (all desktops tiled), **Present windows** (current app's windows: Ctrl+F7), and
  **Peek at desktop** (Super+D).
- **Effects** (all toggleable in Settings, each with a speed slider and a global animation-speed slider):
  window open/close (scale+fade), minimize (magic lamp-lite or squash toward the task button), maximize
  morph, desktop switch slide, drop shadows with a configurable size, **background blur** behind
  translucent panels, menus, the launcher and terminals, dim inactive windows, dim behind admin
  prompts, **wobbly windows** (an optional fun effect), mouse click animation, a "find the mouse" shake
  zoom, **zoom/magnifier** (Super+= / Super+-), desktop cube (stretch), window thumbnails on hover,
  screen edge glow.
- **Screen edges and hot corners:** configurable actions per corner and edge (Overview, Peek at desktop,
  Lock, Launcher, Grid…), plus edge-drag to tile.
- **Touchpad and touch gestures:** 3-finger left/right switch desktops, 4-finger up for Overview, 4-finger
  down for Desktop grid, pinch to zoom in apps that opt in; touchscreen edge swipes.
- **Rendering budget:** a damage-region compositor with per-window cached textures. Blur is computed at
  ¼ resolution (dual-Kawase/box), cached, and recomputed only when the content behind it changes.
  A frame-time monitor drops expensive effects automatically (blur first, then animations) when frames
  exceed 16.6 ms for one second, and restores them when there's headroom. A setting for "animations
  speed: instant…slow" and a "reduce motion" accessibility toggle.
- **GPU path (Linux edition, milestone B9, optional):** an OpenGL ES 2/3 compositor backend through Mesa
  (EGL+GBM on DRM) using LVGL 9.5's OpenGL support, giving cheap blur and scaling. Mesa is added to the
  §3 allowed list **for the Linux edition only**. The software path stays default on Core and as a fallback.
- **Multi-monitor:** arrange displays by dragging in Settings, per-monitor resolution, refresh rate,
  rotation, **per-monitor fractional scale** (100–300% in 25% steps), primary display, mirror/extend,
  per-monitor panels and wallpapers, remembering layouts per set of connected monitors, hotplug.
  (On Core real hardware the GOP gives a single display; QEMU virtio-gpu can expose several.)
- **Night Light:** a scheduled or manual color temperature, applied as a final compositor pass.
- **Screen capture interface:** a privileged LWP extension for screenshots and window or region capture,
  used by the screenshot app and Overview thumbnails; permission enforced (only signed-in session
  apps going through the Portal, with a user prompt for non-system apps).
- **Window decorations:** a server-side decoration in Lumen's own style (§5.11) with configurable title bar button
  layout (drag-and-drop editor like Plasma), button size, border size (none/thin/normal/large), title
  alignment, and an "app menu" button. Apps may request client-side decorations (e.g. browser tabs in the
  title bar) through an LWP flag.

#### 7.0.3 Plasma Shell equivalent — `shell-ui`
- **Panels:** any number, on any screen edge of any monitor. Configurable thickness, length,
  alignment, floating style (Plasma 6 floating panel with margins), visibility (always visible, auto-hide,
  dodge windows, windows go below), opacity (adaptive/opaque/translucent with blur). Edit mode: drag
  widgets to reorder, add widgets from a widget explorer, spacers (fixed/flexible), panel templates
  ("Default panel", "Empty panel", "Dock").
- **Widgets (plasmoid-equivalent) framework:** a widget API (`shared/include/lumen/widget.h`) with
  metadata, a config schema that auto-generates a config dialog, size hints for panel vs desktop form
  factors, and access to lbus. 1.0 ships widgets compiled into shell-ui through a static registry; milestone
  S12c adds out-of-process widgets that render through an LWP embedded-surface role, so installable
  third-party widgets can come as packages.
- **Widgets to ship (all panel + desktop capable where sensible):** Application Launcher (Kickoff-style:
  favorites, all apps by category, places, recent files and apps, power/session actions,
  search-as-you-type), Application Menu (cascading, alternative), Application Dashboard (fullscreen
  grid), **Icons-only Task Manager** (default) and **Task Manager** (with labels): pinned launchers,
  grouping by app, hover window thumbnails with media controls and close buttons, progress
  bars on the task button from the `Jobs` interface, badges (unread counts), attention highlight, middle-click new
  instance, drag files onto a task to raise it, jump-list-style right-click actions defined in app
  entries, recent documents in the context menu. **Pager**, **System Tray** (below), **Digital Clock**
  (calendar popup with month view, week numbers, multiple time zones, events from the Clock app's
  agenda), **Show Desktop / Peek**, **Trash**, **Folder View** (a folder on the desktop or a panel popup),
  **Notes** (sticky notes), **Weather** (Open-Meteo HTTP API, no key), **System Monitor sensors** (CPU,
  RAM, network, disk, temperature as graph, pie or text, with a configurable sensor picker), **Media
  Player** widget, **Quick Launch**, **Window List**, **Comic/Picture frame** (image slideshow),
  **Keyboard Layout indicator**, **Margins separator**, **Global Menu** (stretch).
- **System Tray** (each one also usable standalone): Notifications (bell with a count, do-not-disturb
  toggle and schedule), Audio Volume (per-device and **per-application volume**, mute, choose
  output/input, microphone indicator), Network (connection list, Wi-Fi with signal and lock icons,
  connect with password, hotspot (Linux), wired details, airplane mode, connection speed graph),
  Battery and Brightness (percentage, time remaining, **power profiles** Power Save/Balanced/Performance
  where supported, a sleep/lock inhibit toggle, keyboard backlight where supported, display brightness),
  Clipboard (Klipper-equivalent: history of 30 items, pin, edit, sync selection and clipboard option,
  QR code of an entry, actions on URLs), Disks & Devices (removable media: mount, unmount, eject, open
  in Files, auto-mount options), Media Player controls, Night Light toggle, Keyboard Layout, Updates
  available (from lpkg), Screenshot quick action, StatusItem icons from apps, an expandable "hidden items"
  arrow and per-item "always show / auto / hidden" settings.
- **Desktop (containment):** wallpaper plugins — a single image (fill modes), a slideshow folder with an
  interval, a solid color or gradient, picture-of-the-day (stretch), and a separate lock-screen wallpaper. A desktop
  layout of **Folder View** (desktop icons for `~/Desktop`, a grid with drag-and-drop, rename, a context
  menu, icon sizes, sorting, previews) or **Desktop** (free widget placement). Desktop context menu: New file/folder, Paste,
  Configure Desktop and Wallpaper, Enter Edit Mode, Open Terminal Here, Lock, Logout.
- **On-screen displays:** volume, brightness, keyboard layout switch, display configuration (Super+P
  switcher: this screen only / extend / mirror / other only), microphone mute, caps lock (optional).
- **Notifications (notifyd):** popups with app icon, title, body (basic markup), image, action
  buttons, inline reply, urgency levels, grouping by app, history in the tray with "clear all", per-app
  settings (show popups, play sound, show in history, badge), do-not-disturb (auto when fullscreen or
  screen sharing), and job progress notifications (file copies with pause/cancel).
- **Session:** login → splash → restore the previous session (reopen apps that support state saving
  through the `Session` interface), autostart entries (apps and scripts), a logout screen
  (Logout/Restart/Shutdown/Sleep/Switch user, 30 s countdown), switch user (several sessions with VT
  switching on Linux, multiple compositor instances on Core), lock screen (clock, media controls,
  notifications count, password and Enter, idle timeout, lock on suspend, "lock on resume").

#### 7.0.4 Launcher search (KRunner-equivalent) — Alt+Space or Alt+F2, and start typing on the desktop
A centered search bar, or a top-anchored one (configurable), with providers in a priority order the
user can rearrange in Settings: Applications, Settings panels, Files (instant, from the indexer),
Recent documents, Calculator (expression parser with functions and constants), **Unit converter**
(length, mass, temperature, data, speed, area, volume, time; currency is a stretch through an HTTP API),
Shell command (`> cmd` runs in the terminal), Web shortcuts (`gg:` / `ddg:` / `wp:` keyword search in the browser), Windows (switch
to an open window), Bookmarks and history from the browser, Dictionary (stretch), Power actions
(shutdown, lock, logout), Date/time ("time in Tokyo"), Spell check (stretch), and package search ("install
foo" → Store). Keyboard navigation, provider headers, a pinned history of past queries.

#### 7.0.5 File indexing — `lumen-indexer`
A per-user background indexer for file names and metadata (size, type, dates, image dimensions,
audio tags), plus full-text search of plain-text and Markdown files (an inverted index in
`~/.local/share/lumen/index/`), driven by inotify-style change notifications (implement `inotify`
in the Core kernel at A6). Throttled when on battery or under high load; exclusion folders in Settings.
Exposed through the `Search` lbus interface to the launcher search, Files and file dialogs.

#### 7.0.6 Platform services
- **Applications registry:** `.app` entry files (INI) in `/usr/share/lumen/apps` and `~/.local/share/lumen/apps`: name,
  translated names, icon, exec with `%f %u` placeholders, categories (Freedesktop list), MIME types,
  actions (jump lists), keywords, `NoDisplay`, `StartupNotify`. A **MIME database** (extension and
  magic-byte sniffing, a shared DB generated at build time) plus **default applications** per MIME
  type and "Open with…" for any app. `lopen <file|url>` (the xdg-open equivalent).
- **Startup feedback:** a bouncing cursor icon and a task-manager placeholder until the first window maps.
- **Global shortcuts service:** every shortcut in Plasma's default scheme (Super opens the launcher, Super+E Files,
  Ctrl+Alt+T Terminal, Print screenshots, Super+L lock, Ctrl+Alt+Del logout screen, Super+V clipboard,
  Super+1..9 task manager entries, Meta+Tab activities (stretch), media keys, brightness keys,
  volume keys, the Super+P display switcher, and so on). Users can rebind any shortcut, add custom
  commands, and import or export shortcut schemes.
- **Authentication agent (polkit-equivalent):** system services declare privileged actions
  (`/usr/share/lumen/auth/*.conf`: e.g. `pkg.install`, `users.manage`, `time.set`, `net.configure`,
  `disk.format`) with rules (allow active wheel users after an admin password, cached for 5 min). Apps ask
  through the `Auth` interface; shell-ui shows a dimmed-background password dialog. **No GUI app ever
  runs as root.**
- **Keyring (KWallet-equivalent):** `lumen-keyring` stores secrets per user (Wi-Fi passwords, browser
  passwords, app tokens), encrypted with ChaCha20-Poly1305 under a key derived with Argon2id from the login
  password, unlocked automatically at login, with a manager UI in Settings.
- **Device manager / automount (udisks-equivalent):** detects removable USB drives and partitions,
  mounts LumenFS and FAT32 (and exFAT read-only as a stretch, written by us), under `/media/<user>/<label>`,
  safely removes them, and sends a notification with "Open in Files".
- **Media control:** the `MediaPlayer` interface is implemented by the Music app and the browser
  (HTML5 audio, stretch); media keys and the lock screen control the active player.
- **Portal service:** a shared **file chooser dialog** (all apps get the same Plasma-like open/save
  dialog: places sidebar, breadcrumbs, preview pane, filters, new folder, recent), plus screenshot,
  open-URI and save-location prompts.
- **Thumbnailer service:** generates and caches thumbnails (`~/.cache/lumen/thumbnails`, freedesktop-like
  hashing) for images, audio cover art, text files and fonts.
- **Trash:** freedesktop-style `~/.local/share/Trash` with restore-to-original-location.
- **Recent files:** `RecentFiles` lbus service used by the launcher, Files and the task manager.
- **Power management (PowerDevil-equivalent):** profiles for on AC / on battery / low battery — dim
  the screen after N min, screen off, sleep, lid-close action, power button action, critical battery
  action, and the brightness level per profile; apps can inhibit (video, presentations). The idle timer lives in the compositor.

#### 7.0.7 System Settings (Plasma System Settings parity) — one app with a searchable sidebar
Every page has **Defaults / Reset / Apply**, a "highlight changed settings" toggle, and search across
every option keyword. Pages:
- **Appearance & Style:** Global Theme (Lumen Light, Lumen Dark, Lumen Twilight — dark panels with light apps), Colors (schemes plus
  an accent color picker or "from wallpaper"), App Style (widget density, corner radius), Window Decorations (theme,
  borders, the button layout editor), Fonts (UI, fixed, small, toolbar, menu, window title; size; anti-aliasing,
  hinting, subpixel; force DPI), Icons (themes, size per context), Cursors (theme, size, launch feedback),
  Splash Screen, Login Screen (greeter theme, background, auto-login user), Wallpaper.
- **Workspace:** General Behavior (single vs double click to open, animation speed, scroll bar click
  behavior), Search (launcher providers and order, file index on/off, exclusions), Notifications,
  Shortcuts, Startup & Shutdown (autostart, session restore, desktop session defaults, splash), Window
  Management (Window Behavior: focus/titlebar actions/moving/snapping; Task Switcher; Window Rules;
  Desktop Effects list with configuration; Virtual Desktops; Screen Edges; Touch Screen), Activities (stretch).
- **Personalization:** Users (avatar, name, password, admin, auto-login, fingerprint stretch), Regional Settings
  (language, formats for numbers, time, currency and measurement, spell check), Accessibility (bell,
  modifier keys: sticky, slow, bounce keys; keyboard filters; mouse navigation via numpad; shake cursor;
  color blindness correction filter; high contrast; screen reader is out of scope, see §7.0.12),
  Default Applications, File Associations, Keyring (KWallet manager), Online Accounts (out of scope).
- **Network:** Connections (Ethernet, Wi-Fi, static/DHCP IPv4, IPv6, DNS, proxy, MTU, hotspot), Firewall
  (milestone C8: a simple stateful packet filter — Core implements it in our netstack, Linux uses
  nftables through netlink — with an allow/deny UI by port and app), Proxy.
- **Hardware:** Input Devices (Keyboard: layouts, layout switching shortcut, NumLock at login, repeat
  delay and rate, a typing test field; Mouse; Touchpad: tap to click, tap-and-drag, two-finger/edge
  scroll, natural scroll, disable while typing, pointer acceleration profile; Game controller, stretch;
  Graphics tablet, stretch), Display & Monitor (arrangement, resolution, refresh, scale, orientation, Night Light,
  primary display), Audio (devices, profiles, per-app volumes, test speakers per channel, volume
  feedback sound, raise max volume to 150%), Power Management (§7.0.6 profiles plus Advanced, battery
  charge limit where the hardware exposes it on Linux), Removable Storage (automount rules),
  Bluetooth (out of scope, §7.0.12), Printers (out of scope), Thunderbolt (out of scope).
- **System:** About this System (logo, edition, version, kernel, CPU, memory, GPU, "copy info"),
  Software Update (from lpkg: auto-check frequency, notify, apply on restart), Session (logout
  behavior), Date & Time (NTP, timezone map picker), Storage (disk usage and a SMART summary through NVMe/ATA
  where available), Info Center pages (PCI devices, USB devices, memory, interrupts, network
  interfaces, firmware security).

#### 7.0.8 Application suite parity (each app is a full product; ship all on both editions)
- **Files (Dolphin-class):** places panel (home, desktop, documents, downloads, trash, removable
  devices, network, stretch), breadcrumb or editable path bar, **split view** (F3), **tabs**, icon/compact/
  details views with sortable columns and column chooser, a preview/information panel, thumbnail
  previews, a folder size calculation, a filter bar (Ctrl+I), search (indexer-backed plus a live
  fallback) with filters by type and date, select by pattern, **batch rename**, a file operations queue with
  progress, undo of file operations (Ctrl+Z), drag and drop between panes and windows (copy/move/link
  menu), "Open terminal here" plus an **embedded terminal panel** (F4), properties dialog (permissions,
  owner, checksums, "open with"), hidden files toggle, bookmarks, **archive handling** (open and extract
  `.tar .tar.gz .zip .lpk`, create `.tar.gz` and `.zip` — our own zip reader/writer on top of miniz),
  service menu actions (extensible right-click actions from `.app` actions), and admin mode through the
  auth agent for root-owned files.
- **Terminal (Konsole-class):** tabs, **split panes** (horizontal/vertical, focus navigation),
  profiles (font, color schemes including Lumen Light/Dark and Solarized, cursor shape, scrollback size or
  unlimited, starting directory, command), xterm-256color and truecolor, Unicode with wide characters,
  bracketed paste, mouse reporting, URL detection with click-to-open, search in scrollback, copy on
  select, drag-and-drop files to paste paths, background transparency with blur, bookmarks of
  directories and SSH hosts (ssh client is a stretch), "monitor for activity/silence" notifications, a
  quick-commands panel.
- **Text Editor (Kate-class):** tabs, split view, a file tree / project sidebar (opens a folder), syntax
  highlighting (a definition format of our own covering C, C++, Python, JS, HTML, CSS, JSON, shell, Markdown,
  INI, Makefile, Rust, Go), code folding, multiple cursors, search and replace with regex across the
  project, a minimap, auto-indent, bracket matching, line numbers, word wrap, encoding and line-ending selection,
  an embedded terminal, session save/restore, a "quick open" fuzzy file finder (Ctrl+Alt+O), and a
  command palette (Ctrl+Alt+I).
- **Store (Discover-class):** home with featured and categories, app pages (screenshots, description,
  version, size, changelog), install/remove/update with progress, an update page with "update all",
  repository management, and a "restart to finish updates" offline-update flow.
- **System Monitor (Plasma System Monitor-class):** overview page, processes (tree view, columns: CPU,
  memory, I/O, user, priority; kill/terminate/renice; search), applications view (group processes by
  app), history page with graphs, a page editor for custom sensor pages, and a sensor framework shared with the widget.
- **Screenshot (Spectacle-class):** capture full screen, current monitor, active window, window under
  cursor, rectangular region (with magnifier and dimensions), delay timer, include/exclude cursor and
  decorations, **annotation** (arrows, boxes, text, highlighter, blur/pixelate, numbered markers, crop),
  copy to clipboard, save with a filename template, "open with". **Screen recording** (full screen, a window
  or a region; with or without the cursor; system audio and/or the microphone) to WebM (AV1 or VP9 + Opus)
  through libmedia (§5.10), with a recording indicator in the tray and a stop shortcut (Meta+Shift+R).
- **Image viewer (Gwenview-class):** browse mode (thumbnail grid of the folder) and view mode, zoom/fit,
  rotate, flip, crop, resize, save-as format conversion (PNG/JPEG/BMP via stb_image_write — add it to the §3 list),
  fullscreen slideshow, EXIF information panel, set as wallpaper.
- **Music (Elisa-class):** library indexed by artist, album, genre and track with cover art, playlists,
  a queue, shuffle and repeat, gapless playback, ReplayGain (stretch), `MediaPlayer` interface integration,
  and file associations.
- **Video player (Haruna/Dragon-class, milestone C9):** plays anything FFmpeg's LGPL build decodes
  (MP4/MKV/WebM/MOV/AVI; AV1, VP8/9, H.264, HEVC; AAC, Opus, MP3, FLAC). Playlist, seek with thumbnail
  previews, speed control (0.25–4×), subtitles (SRT, ASS (basic styling), embedded tracks), audio and subtitle
  track selection, chapters, A-B repeat, screenshot of the current frame, fullscreen with auto-hiding
  controls, resume position memory, `MediaPlayer` interface integration, and an idle inhibit while playing.
- **Archive manager (Ark-class):** browse, extract, create, and add or remove files for tar/tar.gz/zip.
- **Calculator (KCalc-class), Clock (world clocks, alarms that fire through notifications even when the
  app is closed — via a `clockd` service — timers, stopwatch), Calendar/agenda (local events, reminders,
  iCal `.ics` import/export), Character Map (Unicode browser for the bundled fonts), Font Viewer and installer,
  Disk Utility (Partition Manager-class: view partitions, create/delete/format LumenFS and FAT32, label,
  check through our fsck tools — through the auth agent), Help Center, Mines, Patience (solitaire), Notes.**
- **Browser:** per §11 C1, plus desktop integration: downloads in the `Jobs` interface, passwords in
  the keyring, the shared file dialog, media controls, default-browser registration.
- **Info Center:** a standalone app that reuses the Settings "Info" pages.

#### 7.0.9 Greeter (SDDM-class) — `greeter`
A user list with avatars (or a typed username), password with show toggle, caps lock warning,
session choice (Lumen Desktop / text console), keyboard layout switcher, power actions, the clock,
virtual keyboard (accessibility), themes matching the global theme, auto-login, and multi-monitor-aware layout.

#### 7.0.10 Theming system
- A theme is a package containing: color scheme (INI with every LVGL style role and the compositor
  colors), window decoration parameters, icon theme (freedesktop-style directories: `apps`, `places`,
  `mimetypes`, `actions`, `status`, `devices` at 16/22/32/48/64/128 px plus scalable SVG), cursor theme
  (our own format: PNG frames plus hotspots, with animated cursors), wallpapers (light and dark variants
  switch automatically with the color scheme), sounds, a splash, and fonts.
- **Ship:** Lumen Light, Lumen Dark, and Lumen Twilight; a complete original icon set (≥ 400 icons: every
  app, every place, the common MIME types, and every action used by the apps). Generate the icons as clean
  geometric SVGs in code (`tools/icongen/`, a Python script that emits SVGs from a spec) for consistency.
- Changing the theme is **live**: the `Settings` lbus signal makes every running app restyle without restarting.
- Users can install Global Themes, icon themes and widgets through the Store ("Get New…" buttons in Settings).

#### 7.0.11 Desktop-level acceptance (Gate S additions, each a scripted QMP/SDL test plus screenshots)
1. Fresh login shows the default layout: a floating bottom panel (Launcher, pinned Files/Browser/
   Terminal/Store/Settings, icons-only task manager, system tray, digital clock, peek-at-desktop),
   a wallpaper, desktop Folder View.
2. Panel edit mode: add a second panel at the top, add the Pager and Weather widgets, auto-hide, save, re-login → persisted.
3. Open 6 windows → Overview (Super+W) shows all; type "term" → focus terminal; Desktop Grid drag a window to desktop 2.
4. Quick-tile four windows into quarters with Super+arrows; custom tiling layout with 3 zones; window rule forces Calculator to always stay on top.
5. Launcher search: "=5*sqrt(16)" → 20; "10 km in mi" → 6.21 mi; "settings fonts" → opens the Fonts page; a file name → opens it in its default app.
6. Alt+Tab thumbnail switcher cycles correctly; effects are visible in screenshots (blur behind the panel, shadows).
7. Notification from `lbusctl` with an action button → click → the app receives the action; DND suppresses popups but history keeps them.
8. Clipboard history: copy 3 items in different apps → Super+V shows them; pin one; restore an older one.
9. Change the global theme to Dark → all open apps restyle live; change the scale to 150% → all relayout.
10. Plug in a USB stick (QMP `device_add usb-storage`) → notification → open in Files → copy a file → eject.
11. Privileged action (install a package from the Store as a wheel user) → the auth dialog → success; as a non-wheel user → denied.
12. Multi-monitor (QEMU with two virtio-gpu heads on the Linux edition; Core with virtio-gpu multi-scanout): arrange, per-monitor scale, panel per monitor.
13. Frame-time test: drag a window for 5 s at 1080p in the SDL host build at ≥ 55 fps average with blur enabled; the compositor's effect auto-degrade kicks in when artificially throttled.

#### 7.0.12 Explicit exclusions for 1.0 (logged in DECISIONS.md; everything else in Plasma is in scope)
Bluetooth, printing (CUPS), screen reader/TTS, KDE Connect-style phone integration, online accounts,
Wayland/X11/Flatpak apps **on Lumen Core** (Lumen Linux has them, §5.9), Activities (stretch S12b),
Global Menu (stretch), a fingerprint reader, Thunderbolt security UI, HDR/ICC color management (stretch), and
hardware video decoding (VA-API stretch on Lumen Linux).

- **S0 Lumen Bus.** `lbusd`, `liblbus`, `lbusctl`, activation, and the interface headers from §7.0.1.
  *Accept:* unit tests for encoding, routing, signals, activation and peer-credential checks; a fuzz test of the decoder.
- **S1 libui + LWP.** liblwp server and client, shm buffers, an app-side LVGL display driver, input
  bridging. A test app opens two windows. *Accept:* a protocol fuzz test plus an LWP round-trip unit test pass.
- **S2 Compositor + WM, part 1.** Damage tracking, Lumen-style decorations, move/resize, focus
  policies, z-order, placement, quick tiling, virtual desktops, the window menu, HiDPI and fractional scale,
  multi-output model. *Accept:* a scripted test moves, resizes and closes windows, and the screenshots
  match the references.
- **S2b Compositor part 2 — effects and overview.** The effects framework with auto-degrade, every
  effect in §7.0.2, the Alt+Tab switcher layouts, Overview, Desktop Grid, Present Windows, Peek, screen
  edges, gestures, custom tiling editor, window rules, Night Light, the capture interface.
  *Accept:* §7.0.11 items 3, 4, 6, 13.
- **S3 Theme and design system.** The Lumen theme in `libui/theme.c`: light and dark palettes, accent
  color, 8-px spacing grid, Inter at 14/16/20/28 px, rounded corners (8 px), subtle shadows, smooth
  animations (150–250 ms ease-out), icon set (SVG via LVGL's ThorVG, or pre-rendered PNG at 1×/2×).
  Reusable widgets: list rows, toggles, sidebars, toolbars, dialogs, toasts, tabs, menus, context
  menus, file chooser dialog. *Accept:* a widget gallery app screenshot in light and dark.
- **S4 Shell UI (§7.0.3).** The widget framework, panels with edit mode, every widget and tray item listed,
  desktop containment with Folder View, OSDs, notifyd, session management, logout screen, lock screen.
  *Accept:* §7.0.11 items 1, 2, 7, 8.
- **S4b Launcher search and indexer (§7.0.4, §7.0.5).** *Accept:* §7.0.11 item 5.
- **S4c Platform services (§7.0.6).** App registry plus MIME types and defaults, startup feedback,
  global shortcuts, auth agent, keyring, device manager/automount, media control, portal file chooser,
  thumbnailer, trash, recent files, power management. *Accept:* §7.0.11 items 10, 11.
- **S5 Core apps (first pass; the second pass in S10 brings each up to the full §7.0.8 spec):** Terminal (VT100/xterm-256color, scrollback, selection, copy/paste,
  tabs, over a pty), Files (browse, copy/move/delete with progress, rename, properties, permissions,
  trash, thumbnails), Text Editor (multi-tab, undo/redo, find/replace, line numbers, syntax highlighting
  for C, Python, JSON, shell, Markdown), Calculator (basic + scientific), Clock (world clocks, timer,
  stopwatch, alarm), Image Viewer (PNG, JPEG, BMP, GIF; zoom, pan, rotate, slideshow), Music Player
  (WAV, MP3, FLAC, OGG; playlist, seek, volume, library scan), System Monitor (processes with kill and
  priority, CPU per core graph, memory, disk, network), Screenshot, Help, Mines.
  *Accept:* each app has a scripted smoke test plus a reference screenshot.
- **S6 System Settings.** Every page in §7.0.7, with search, Defaults/Reset/Apply, and live apply through the
  `Settings` lbus interface. Keyboard layouts: us, uk, de, fr, es, it, nordic, dvorak, colemak at minimum.
  *Accept:* §7.0.11 item 9, plus a scripted test that visits every page and screenshots it.
- **S7 Libraries with host unit tests:** **liblumenfs** with the full §5.8 test program (unit tests, crash consistency,
  fsck fuzzing, POSIX semantics through `lumenfs-fuse`), libfat (verify with `fsck.fat`), libgpt, libconf, libauth, libpkg (solver test matrix),
  libhttp (against a local test server, including TLS and a local CA).
- **S8 Browser — first pass** (see §9.2 for the full spec): HTTP(S), HTML parser, CSS, block/inline
  layout, images, links, tabs, history, bookmarks.

- **S9 Theming system and the icon set (§7.0.10).** Three global themes, ≥ 400 generated icons, cursor themes,
  live theme switching.
- **S10 App suite — second pass to full parity (§7.0.8).** Files, Terminal, Editor, Store, System
  Monitor, Screenshot, Image viewer, Music, Archive manager, Calendar, Character Map, Font Viewer, Disk
  Utility, Patience, Notes, Info Center. *Accept:* a scripted feature checklist per app (one test per
  bullet in §7.0.8), each with a reference screenshot.
- **S11 Greeter (§7.0.9).**
- **S12 Desktop polish:** keyboard-only operation of the whole shell, RTL-safe layouts, consistent
  spacing audit, an animation timing audit. **S12b** Activities (stretch). **S12c** out-of-process widgets.

**Gate S:** `make host` runs the full Plasma-class desktop; every §7.0.11 acceptance test passes; `make check`
passes all host tests and screenshot tests.

---

## 8. Track B — Lumen Linux

- **B1 Toolchain + kernel.** A musl cross sysroot (clang `--target=x86_64-linux-musl`; shared libraries for the Flatpak, Wayland,
  Mesa and FFmpeg stacks, built with meson/ninja inside the sysroot; Lumen's own early-boot tools static). Build Linux 6.18.y LTS from `linux/kernel-config/lumen_defconfig`, assembled from
  fragments: `base.cfg` (x86_64, SMP, PREEMPT, cgroups, namespaces off unless needed, devtmpfs,
  tmpfs, **LumenFS (our driver, built in, B12)**, ext4 (for foreign disks), vfat, iso9660, squashfs, overlayfs, unix sockets, memfd,
  inotify, epoll), `hardening.cfg`, `qemu.cfg` (virtio-*, bochs/virtio-gpu DRM, e1000, intel-hda),
  `hw.cfg` (nvme, ahci, xhci, usbhid, hid-multitouch, i2c-hid, simpledrm, i915, amdgpu, nouveau off,
  r8169, e1000e, igc, iwlwifi, mt7921e, rtw88/89, ath11k, snd-hda-intel, snd-sof (best effort),
  acpi battery, AC, lid, backlight, thermal, cpufreq). Build drivers in (`=y`) where practical and put
  needed firmware in the initramfs `/lib/firmware`. *Accept:* the kernel boots in QEMU to a panic about
  missing init.
- **B2 lumen-init (PID 1).** Mount `/proc /sys /dev /run /tmp`, start `ueventd`, find the root (live
  ISO: squashfs plus overlay tmpfs; installed: LumenFS by UUID), `switch_root`, run the §5.4
  service supervisor, reap zombies, handle shutdown/reboot. *Accept:* serial `[TEST] init PASS`.
- **B3 ueventd.** Netlink uevents, device node creation with group permissions, coldplug by walking
  `/sys`, firmware loading, input and DRM hotplug notifications. *Accept:* plugging a virtio-input
  device through QMP shows up.
- **B4 PAL linux.** DRM/KMS (dumb buffers, page flip, atomic modeset when available, multi-monitor
  enumeration — mirror or extend in Settings), evdev input with keymaps (our own keymap tables,
  touchpad gestures: two-finger scroll, tap), ALSA through raw `/dev/snd` PCM ioctls (our own small
  wrapper), power through `/sys/class/power_supply`, backlight, and `reboot(2)`.
- **B5 Userland.** `lsh` (a POSIX-ish shell: pipes, redirects, job control, globbing, variables, `if/for/while`,
  functions, history, tab completion), coreutils (ls cat cp mv rm mkdir rmdir ln chmod chown touch
  echo head tail wc grep sed-lite find ps kill top df du mount umount free uname date sleep env which
  clear less hexdump tar gzip sha256sum), `login`, `su`, `lsudo`, `passwd`, `useradd`, `userdel`,
  `netctl`, `lpkg`.
- **B6 Networking backend.** `netd-linux`: rtnetlink for link and address management, our own DHCPv4
  client (raw sockets), a DNS resolver config, Wi-Fi through a vendored `wpa_supplicant` control socket
  (scan, connect, saved networks, WPA2/WPA3), and NTP through our own SNTP client.
- **B7 ISO.** Limine hybrid ISO: kernel + initramfs (init plus early tools) + `rootfs.squashfs` (built
  by our own Python script or `mksquashfs` on the host) containing the full shared desktop. *Accept:*
  `make run-linux` boots to the greeter in QEMU; screenshot verified.
- **B8 Installer (Linux edition).** GPT (libgpt), ESP FAT32 (libfat) with Limine's EFI files plus
  BIOS install, root **LumenFS** (`mkfs.lumenfs`; the kernel mounts it with our built-in driver), copy the system,
  generate fstab and limine.conf with the root UUID, create the first user. *Accept:* install to a
  virtual disk in QEMU, reboot from the disk, and log in — fully scripted.

- **B9 GPU compositor backend (required for Lumen Linux, with a software fallback).** Mesa (EGL, GBM, GLES)
  built as shared libraries in the rootfs (virgl, llvmpipe, iris, radeonsi drivers), an LVGL OpenGL draw path for the compositor, fallback to software if EGL init fails. *Accept:*
  §7.0.11 item 13 on QEMU `virtio-gpu-gl` with frame-time numbers in the log.

- **B10 Wayland server + Xwayland (§5.9).** *Accept:* the official Wayland test clients and
  `weston-simple-shm`/`weston-simple-egl` run; a GTK 4 app and a Qt 6 app (from Flatpak) open, resize, tile,
  appear in Overview and Alt+Tab; `xterm` and `xeyes` run through Xwayland; clipboard copy/paste works across
  LVGL ↔ Wayland ↔ X11 apps; per-monitor fractional scale works for Wayland clients.
- **B11 Flatpak, D-Bus bridge, portals, PipeWire (§5.9).** *Accept:* in CI (with network), `flatpak
  install --user flathub` a small app (e.g. a calculator), launch it from the launcher, its notification shows in
  Lumen's notification center, its tray icon appears, the file chooser portal opens the Lumen dialog, audio plays
  through PipeWire with per-app volume, and a screencast portal session records the screen. Firefox from Flathub
  loads an HTTPS page. Steam from Flathub installs and starts (game launch with Proton logged as best effort in VMs).
- **B12 LumenFS Linux kernel driver (§5.8).** `linux/fs/lumenfs/`, built in (`CONFIG_LUMENFS=y`) via a
  kernel patch series applied at build time. *Accept:* the POSIX semantics suite, `fsstress` for 30 minutes, the
  crash-consistency test via QEMU hard resets, and images created on Lumen Linux pass Core's fsck and vice versa.

**Gate B:** `lumen-linux.iso` boots in QEMU (UEFI and BIOS) **and on Proxmox once Stage 2 exists** to a
working desktop: login, network (DHCP), browser loading an HTTPS page, audio playback (`-device intel-hda
-device hda-duplex` with a wav audiodev capture), package install from the local repo, a Flatpak app installed
and running, video playback with A/V sync, a screen recording, install to disk on LumenFS and reboot.

---

## 9. Track A — Lumen Core (custom kernel)

### 9.1 Kernel design summary
- Monolithic, preemptive, SMP kernel. Higher-half at `0xffffffff80000000`; Limine HHDM maps
  physical memory. The kernel is an ELF loaded by the **Limine boot protocol** (requests: framebuffer,
  memmap, HHDM, RSDP, MP, modules, kernel address, boot time, TSC frequency).
- **Syscall ABI:** the `syscall` instruction; number in `rax`; arguments in `rdi, rsi, rdx, r10, r8, r9`;
  return in `rax` (negative errno on error). Our own numbering in `core/kernel/include/uapi/syscalls.h`.
  The semantics follow POSIX so that `shared/` compiles unchanged:
  `exit, exit_group, fork, vfork, execve, spawn(fast path), wait4, getpid, getppid, gettid, kill, tkill,
  sigaction, sigprocmask, sigreturn, sigaltstack, nanosleep, clock_gettime, clock_nanosleep,
  open(at), close, read, write, pread, pwrite, readv, writev, lseek, fstat(at), stat, lstat, getdents,
  mkdir(at), rmdir, unlink(at), rename(at), link, symlink, readlink, chmod, fchmod, chown, fchown,
  umask, truncate, ftruncate, fsync, dup, dup2, dup3, pipe2, fcntl, ioctl, poll, ppoll, select, epoll_*,
  mmap, munmap, mprotect, brk, madvise, memfd_create, shm_open-via-tmpfs, futex, clone(thread),
  arch_prctl(FS base), set_tid_address, socket, bind, listen, accept4, connect, sendto, recvfrom,
  sendmsg(SCM_RIGHTS), recvmsg, getsockopt, setsockopt(SO_PEERCRED etc.), shutdown, getsockname,
  getpeername, socketpair, getuid/geteuid/getgid/getegid, setuid/setgid/setresuid/setresgid,
  getgroups/setgroups, setsid, setpgid, getpgid, chdir, fchdir, getcwd, uname, sysinfo, getrandom,
  mount, umount, reboot, sched_yield, sched_setaffinity, getpriority/setpriority, getrusage, times,
  openpty-via-/dev/ptmx, lumen_sysinfo (process list, CPU stats), lumen_dev (PAL device access)`.

### 9.2 Phases (each needs in-kernel tests `ktest_*` printing `[TEST]` lines, plus harness tests)

- **A1 Boot + diagnostics.** Limine request structures, COM1 serial logger with levels, framebuffer
  text console (PSF font), GDT plus TSS (IST stacks for #DF, NMI, #MC), IDT with all exception
  handlers, panic screen with register dump and a symbolized stack trace (embed the symbol table
  generated after linking), `isa-debug-exit` for tests. *Accept:* boots in QEMU UEFI and BIOS and
  prints `[TEST] boot PASS`.
- **A2 Memory.** PMM: a buddy allocator over the Limine memmap (orders 0–10), page refcounts. VMM:
  4-level paging, kernel and user address spaces, a per-process VMA tree (red-black), demand paging,
  copy-on-write fork, mmap file/anon/shared, guard pages. Kernel heap: slab caches plus kmalloc
  size classes plus a vmalloc region. Enable NX, SMEP, SMAP, UMIP. *Accept:* allocator stress tests,
  COW tests, a fault-injection test.
- **A3 ACPI + interrupts + time.** Integrate uACPI (our OS-layer glue: mapping, locks, PCI config,
  IRQs), parse MADT, MCFG, HPET and FADT. LAPIC, IOAPIC (with ISA overrides), MSI/MSI-X allocation.
  Timers: HPET → calibrate TSC (or use the Limine TSC frequency), invariant TSC clocksource, LAPIC
  timer one-shot ticks (tickless idle), RTC read for wall time. *Accept:* timer accuracy test (sleep 1 s
  within ±2%); ACPI shutdown through `isa-debug-exit`-free power-off in QEMU.
- **A4 SMP + scheduler.** Bring up APs through the Limine MP request; per-CPU data through GS base.
  Spinlocks (ticket, IRQ-saving), mutexes, rwlocks, semaphores, wait queues, completion; lockdep-lite
  in debug builds. Scheduler: per-CPU run queues, 40 priority levels plus a real-time class,
  time-slice round robin with priority boost for interactive threads, work-stealing load balancer,
  CPU affinity, idle with `hlt`/`mwait`. Kernel threads, TLB shootdown via IPI, futex (hash table).
  *Accept:* a 4-CPU stress test of 1,000 threads with mutex contention and no deadlock; scheduler
  fairness test.
- **A5 User mode + processes.** `syscall`/`sysret` MSRs, swapgs, FPU/SSE/AVX state save (XSAVE,
  sized from CPUID), an ELF64 loader (static, then PIE), the initial stack (argv, envp, auxv), fork,
  execve, wait4, exit, process groups, sessions, controlling TTYs, signals with full delivery on
  return to user, signal frames, default actions, and core-dump-to-log. Thread clone with TLS
  (FS base). ASLR. *Accept:* user-space test suite `tests/core/user/*` (static binaries in initrd).
- **A6 VFS + filesystems.** Vnode/dentry cache, mount table, path walk with symlinks, permission
  checks (uid/gid/mode, sticky bit, setuid on exec), file descriptors with CLOEXEC. Filesystems:
  initramfs (USTAR → tmpfs), tmpfs (also backs memfd and shm), devfs (`null zero random urandom tty*
  ptmx pts/* fb0 input/* snd/* disk*`), **inotify** (needed by the indexer, Files and Folder View), procfs (`/proc/<pid>/{stat,status,cmdline,maps,fd}`,
  `/proc/{meminfo,cpuinfo,uptime,mounts}`), **LumenFS read/write** (kernel driver built on shared liblumenfs
  behind a block-device shim; page cache, journal commit thread, write-back with a sync thread, journal replay at mount), **FAT32** read/write, iso9660 (read,
  live boot). Pipes, FIFOs, PTYs (with line discipline: canonical mode, echo, signals from ^C/^Z), and
  epoll. *Accept:* VFS test suite; a LumenFS image written in the kernel passes host `fsck.lumenfs -n`,
  and the crash-consistency test (hard power-off in QEMU during writes, 100 iterations) leaves no corruption.
- **A7 Core libc + userland bring-up.** `core/libc`: crt0, syscall wrappers, errno, string, ctype,
  stdlib (malloc: our own size-class allocator with mmap'd arenas and thread caches), stdio (buffered
  FILE), printf family (full: `%f %e %g`, widths, positional args), time and strftime with timezones
  (tzdata compiled into a compact table), locale "C"/UTF-8, pthreads (threads, mutex, cond, rwlock,
  once, TLS keys, barriers — futex-based), dirent, termios, sockets, poll/epoll, getopt, regex
  (our own backtracking NFA, enough for grep/sed-lite), libm (musl math), setjmp/longjmp, atexit,
  signal, `posix_spawn`, `pwd.h`/`grp.h`. Then build `shared/cli` (lsh, coreutils, login...) for Core.
  *Accept:* boot to `lsh` on serial and the framebuffer console; run coreutils smoke tests.
  **Required milestone A7b:** a dynamic linker (`ld-lumen.so`: ELF relocations, `DT_NEEDED`, lazy and
  immediate binding, TLS for shared objects, `dlopen`/`dlsym`), shared libc, libui and the FFmpeg libraries (§3.1).
- **A8 PCI + storage drivers.** PCIe enumeration through ECAM, BARs, capabilities, MSI-X. A
  block-device layer (request queues, partitions through libgpt plus MBR, a block cache). Drivers:
  **virtio-blk**, **virtio-scsi** (Proxmox's default disk controller), **AHCI** (NCQ, multiple ports), **NVMe** (admin plus I/O queues per CPU, MSI-X per
  queue), **USB mass storage** (after A9). *Accept:* read and write tests on every QEMU controller type
  (`-device ahci`, `-device nvme`, virtio).
- **A8b VM integration (Proxmox/QEMU).** A **QEMU guest agent** (`lumen-ga`, shared code for both editions, our
  own implementation of the QGA JSON protocol over virtio-serial): `guest-ping`, `guest-info`,
  `guest-get-osinfo`, `guest-network-get-interfaces`, `guest-shutdown`, `guest-fsfreeze-*` (through LumenFS),
  `guest-get-time`/`guest-set-time`, `guest-get-fsinfo`, `guest-get-users`. Also on Core: a **virtio-balloon** driver,
  a **virtio-rng** driver, ACPI power-button shutdown, and a serial console on ttyS0 for Proxmox's xterm.js console.
  *Accept:* in QEMU with `-device virtio-serial -chardev socket` the harness sends QGA commands and checks
  the replies; on Proxmox (Stage 2) the VM summary shows the guest IPs and OS.
- **A9 Input + USB.** PS/2 (8042) keyboard and mouse, **virtio-input**, **xHCI** (rings, events,
  port reset, enumeration, hubs, control/bulk/interrupt transfers), **USB HID** (boot protocol, then a
  report-descriptor parser: keyboard, mouse, tablet, multitouch touchpad where HID-compliant), I2C-HID
  touchpads is a stretch item (needs ACPI-described I2C controllers — Intel LPSS/AMD), USB
  hub, and USB mass storage (BOT/SCSI). Keymaps shared with the Linux PAL. *Accept:* QEMU
  `-device qemu-xhci -device usb-kbd -device usb-tablet` input through the QMP harness.
- **A10 Display.** Limine framebuffer (GOP/VBE) as the universal path; **Bochs/QEMU-std VGA**
  (mode setting through the DISPI registers) and **virtio-gpu 2D** (resource create, transfer, flush,
  resolution change, cursor plane) for QEMU. A write-combining (PAT) framebuffer mapping, a
  double-buffered back buffer in RAM, SSE2/AVX2 blits. The `/dev/fb0`-style interface goes to `pal/core`.
  Real hardware uses the GOP mode chosen at boot (pick the native resolution through limine.conf).
- **A11 Networking stack (ours).** Drivers: **virtio-net**, **Intel e1000/e1000e** (82540EM, I219
  family), **igc** (I225/I226) as a stretch, **Realtek RTL8169/8111/8168**, **USB CDC-ECM/NCM** and
  **RTL8152/8153/8156 USB Ethernet** (common in USB-C adapters). Stack: netbuf pools, Ethernet, ARP
  (cache plus timeouts), IPv4 (fragment reassembly, routing table), ICMP (ping), UDP, **TCP**
  (full RFC 9293 state machine, sliding window, window scaling, SACK, MSS, Nagle, delayed ACK, RTO
  estimation per RFC 6298, fast retransmit and recovery, NewReno and CUBIC congestion control, keepalive,
  TIME_WAIT), loopback, BSD sockets in the kernel (AF_INET, AF_UNIX stream/dgram with SCM_RIGHTS and
  SO_PEERCRED, AF_INET6 later), DHCPv4 client (userspace netd-core), DNS stub resolver in libc
  (`getaddrinfo`, `/etc/hosts`, `/etc/resolv.conf`), SNTP. **IPv6** (NDP, SLAAC, ICMPv6, TCP/UDP
  over v6) is milestone A11b. *Accept:* ping 10.0.2.2, TCP throughput test against a host server,
  wget of an HTTPS page using libhttp plus mbedTLS, a packet-loss test (QEMU netdev filter) that still
  completes transfers.
- **A12 Audio.** **Intel HDA** (CORB/RIRB, codec graph walk, output path discovery, stream DMA with
  BDL, volume through amp widgets, headphone jack detect), **AC'97** (QEMU fallback),
  **virtio-sound**. A `/dev/snd/pcm*` interface for `pal/core`; audiod does the mixing in userspace.
  *Accept:* QEMU wav capture of a test tone, frequency verified by FFT in the harness.
- **A13 Power + platform.** uACPI: shutdown (S5), reboot (ACPI reset register → 8042 → triple fault),
  power button event → graceful shutdown dialog, lid, AC, battery (_BST/_BIF), thermal zones (read
  only), backlight (ACPI _BCM, best effort), CPU frequency left to firmware. **S3 suspend** is milestone
  A13b (stretch; complex on real hardware). HPET/RTC alarms for the clock app.
- **A14 Security hardening pass.** Audit every syscall for user-pointer validation, integer overflow
  and TOCTOU. Add a syscall fuzzer (`tests/core/fuzz/sysfuzz.c`, random syscalls with random args for
  N minutes with no kernel panic allowed). KASLR on, kernel stack canaries, read-only after init
  (`__ro_after_init`), `kptr` hiding in /proc for non-root, uid separation of services (audiod runs as
  `audio`, netd as `netdev`).
- **A15 Core integration.** `core-init`, the services from §5.4, `pal/core`, the whole shared desktop.
  Core ISO: limine.conf → kernel plus an initramfs (init, drivers' firmware if any, base tools) → mount the
  ISO's `rootfs.lumenfs` read-only image with a tmpfs overlay (implement a simple union mount in the VFS) for the live
  session. Installer support through PAL storage. *Accept:* `make run-core` boots to the greeter in QEMU
  (UEFI and BIOS, 1–8 CPUs), log in, all Gate-B scenarios pass on Core.
- **A16 Real hardware bring-up.** `make usb-core` writes a hybrid image. Add a **boot log to the ESP**
  (`/boot/lumen-boot.log`, written with the FAT32 driver once storage is up, so failures on real hardware
  can be read back on the dev machine), a `lumen.debug=1` verbose mode, and a hardware report tool
  (`lshw-lite`: PCI IDs, ACPI tables, drivers bound). Document supported hardware in
  `docs/hardware.md`. **This phase starts only after Stage 2 (Proxmox) is green and Ben adds machines to
  `docs/hardware.md`;** until then, keep the real-hardware drivers built and tested in QEMU only.
- **A17 (final stretch) Wi-Fi on Core.** A cfg80211/mac80211-equivalent layer of ours (scanning, authentication,
  association, WPA2/WPA3-Personal using SAE, through our own supplicant code with mbedTLS crypto), plus a first driver for
  **Intel Wi-Fi** (iwlwifi-class: firmware loading from `linux-firmware` blobs, which are redistributable,
  command queues, RX/TX rings). Development needs real hardware (or PCI passthrough on Proxmox).
  Wi-Fi in Settings and the tray already works on Lumen Linux, so the same UI goes through the PAL.

**Gate A:** every Gate-B scenario passes on `lumen-core.iso` in QEMU; the kernel survives 30 minutes
of `sysfuzz` plus a desktop stress script (open and close 200 windows, a browser session, music playback,
a package install) with no panics or leaks (check the PMM free count before and after).

---

## 10. LVGL configuration (`deps/lv_conf.h`, shared by both editions)

- `LV_COLOR_DEPTH 32`, `LV_USE_OS LV_OS_PTHREAD` (both editions provide pthreads), `LV_USE_STDLIB_MALLOC LV_STDLIB_CLIB`
  (our libc on Core, musl on Linux), `LV_USE_DRAW_SW 1` with `LV_DRAW_SW_ASM` set to `LV_DRAW_SW_ASM_CUSTOM` pointing at our
  runtime-dispatched SSE4.2 / AVX2 / AVX-512 blend and fill routines (`shared/lib/libsimd/`, chosen via CPUID at
  startup; x86-64-v2 is the minimum); `LV_DRAW_THREAD_CNT` = min(4, CPUs) for parallel rendering in the compositor.
- Enable: `LV_USE_FS_POSIX`, `LV_USE_LODEPNG` or our stb_image decoder bridge, `LV_USE_TJPGD`,
  `LV_USE_GIF`, `LV_USE_TINY_TTF` (or FreeType disabled), `LV_USE_VECTOR_GRAPHIC` plus ThorVG for SVG
  icons if the binary size is OK, `LV_USE_SNAPSHOT`, `LV_USE_OBSERVER`, all standard widgets, and
  `LV_USE_FONT_COMPRESSED`.
- On the Linux edition we use **our own** DRM PAL rather than LVGL's built-in Linux DRM driver, because
  only the compositor touches the display. Apps always use the LWP display driver from libui.
- Font pipeline: TTF files in `/usr/share/fonts`, loaded at runtime with tiny_ttf, with a glyph cache sized
  per scale factor.

---

## 11. Track C — Convergence and completeness

- **C1 Browser — full spec (both editions).**
  - Networking: libhttp (HTTP/1.1 keep-alive, chunked, gzip/deflate, redirects, cookies with
    domain/path/secure/expiry, a cache in `~/.cache/lumen/browser`), TLS with certificate verification
    against the CA bundle, and SNI. Downloads manager.
  - HTML: a WHATWG-style tokenizer and tree builder (insertion modes for common documents, implicit
    tags, entities, error recovery), a DOM.
  - CSS: tokenizer and parser, selectors (type, class, id, attribute, descendant, child, sibling,
    `:hover :focus :first-child :nth-child`), specificity and cascade, inheritance, the UA stylesheet,
    units (px, em, rem, %, vw, vh), colors, fonts (map families to bundled fonts), backgrounds,
    borders and radius, margin/padding, `display: block|inline|inline-block|flex|none`, positioning
    (static, relative, absolute, fixed), overflow scroll, basic media queries (width,
    prefers-color-scheme).
  - Layout: block formatting, an inline formatting context with line breaking (UAX-14-lite), flexbox
    (direction, wrap, justify, align, grow, shrink), tables (basic auto layout), images with intrinsic
    sizing. Painting into an LVGL canvas through display lists with incremental repaint on scroll.
  - Forms: input text/password/checkbox/radio/submit, textarea, select; GET/POST submission.
  - UI: tabs, address bar with search fallback, back/forward/reload, bookmarks, history, find in page,
    zoom, view source, private window, a downloads panel.
  - **Pushed scope (modern web):** HTTP/2 (our own, with HPACK) and WebSocket; **CSS Grid**, `calc()`, custom
    properties (`var()`), transforms (2D), transitions and keyframe animations, `position: sticky`, `z-index`
    stacking contexts, opacity, box-shadow, gradients, `object-fit`, `@font-face` with WOFF/WOFF2 (brotli),
    `:is :where :not :has`, pseudo-elements, media queries level 4, `aspect-ratio`, `gap`, logical properties,
    multi-column (basic); `<svg>` inline and as images (ThorVG), `<canvas>` 2D, `<video>`/`<audio>` through libmedia,
    `<picture>`/`srcset`, lazy loading, iframes (same and cross origin, with isolation).
  - **JavaScript:** QuickJS-NG (ES2023+) with a real DOM binding layer generated from WebIDL files
    (`tools/webidl-gen/`): Node, Element, Document, events with bubbling and capture, MutationObserver,
    IntersectionObserver, ResizeObserver, timers and `requestAnimationFrame`, `fetch`, XHR, Promises/microtasks
    tied to the event loop, `localStorage`/`sessionStorage`, IndexedDB-lite, History API, URL, TextEncoder/Decoder,
    Web Crypto (subset through mbedTLS), WebSocket, `matchMedia`, Clipboard API, console. A same-origin policy, CORS,
    CSP (basic), a sandboxed renderer process per tab (crash isolation), and a content blocker (EasyList-format filters).
  - Rendering performance: style invalidation, incremental layout, layer compositing for transforms and opacity,
    tiled rasterization on worker threads, image decode off the main thread.
  - *Accept:* a local corpus `tests/browser/` (layout reference screenshots), a curated **WPT subset**
    (tracked pass rate in CI; set a goal per release, ≥ 60% of the chosen directories for 1.0), the Acid3-style
    sanity page, and live smoke tests on a list of 25 popular sites (`tests/browser/sites.txt`: Wikipedia,
    GitHub repo pages, MDN, Hacker News, Reddit (old and new), YouTube page load, a news site, a docs site...). For
    each, record "renders readable / usable / broken" plus a screenshot; the goal for 1.0 is ≥ 80% usable.
    On Lumen Linux, Firefox through Flatpak covers what's left.
- **C2 Store app.** A GUI over libpkg: browse categories, search, install, remove, update all, progress
  and logs, changelogs.
- **C3 Installer app (both editions).** A wizard: language and keyboard → disk selection (whole disk or
  free space) → user account → timezone → summary → install with a progress bar → reboot. Uses
  libgpt, libfat, liblumenfs, and the Limine install routine (ours: write the BIOS stage files and the EFI
  binary into the ESP following Limine's documented layout).
- **C4 Accessibility and i18n.** UTF-8 everywhere, keyboard navigation for every app (LVGL groups),
  high-contrast theme, large-text scale, translations through gettext-like `.po` → compiled tables (ship
  **English and Spanish**; every user-visible string goes through the translation system, and CI fails on
  untranslated Spanish strings in release builds).
- **C5 Polish.** Boot splash (Limine wallpaper plus an LVGL splash during service start), sounds (login,
  notification), smooth window animations, consistent icons, an About dialog with the edition and version.
- **C6 Performance.** Target boot to greeter in under 10 s on QEMU/KVM, under 150 MB RAM at an idle
  desktop, and 60 fps window drags at 1080p on real hardware with SIMD blits. Profile with an in-kernel
  sampling profiler (Core) and `perf` (Linux).
- **C9 Video player + recorder (§5.10, §7.0.8).** libmedia, the Video app and screen recording in the Screenshot app on
  both editions. *Accept:* play test clips of each listed codec with A/V drift under 40 ms over 5 minutes; record
  30 s of the desktop and play it back.
- **C10 Secure Boot (late phase).** Generate Lumen signing keys (kept as CI secrets), sign Limine's EFI binary and
  have Limine verify kernel/initramfs/module hashes through its config checksums (BLAKE2B hashes
  of each file in `limine.conf`, plus a checked config); on Lumen Linux also sign the kernel and enable
  lockdown. A key-enrollment guide (MOK or custom PK/KEK/db through the firmware UI), plus
  an OVMF test with Secure Boot enabled and our keys enrolled. Microsoft-signed shim is out of scope.
- **C7 Documentation.** `docs/USER_GUIDE.md`, `docs/DEVELOPER_GUIDE.md` (building, adding an app,
  writing a PAL backend), `docs/hardware.md`, and a man-page-style `--help` for every CLI tool.

---

## 12. Definition of Done (whole project)

- [ ] `make all` produces `build/lumen-core.iso` and `build/lumen-linux.iso` from a clean checkout
      after `tools/setup-host.sh`.
- [ ] Both ISOs boot in QEMU with OVMF and SeaBIOS, on 1 to 8 CPUs, on a v2-only CPU model (`-cpu Nehalem`)
      and an AVX2/AVX-512 model, to a graphical login.
- [ ] On both editions, every desktop acceptance test in §7.0.11 passes in QEMU (multi-monitor where the
      edition supports it), and every §7.0.8 app checklist passes.
- [ ] On both editions: create a user, log in and out, lock and unlock; terminal, files, editor,
      settings, monitor, browser (HTTPS), image viewer, music (audible), calculator, clock, store and
      installer all work; the network comes up via DHCP; package install, upgrade and rollback work;
      install to disk and boot from it; shutdown and reboot are clean.
- [ ] Both editions pass the full suite on **Proxmox VE** (Stage 2): VirtIO SCSI/Block and SATA disks, VirtIO and
      e1000 networking, VirtIO-GPU and std VGA, OVMF and SeaBIOS, with the guest agent working in the Proxmox UI.
- [ ] Lumen Linux: Flatpak apps from Flathub (a GTK app, a Qt app, Firefox) install and run; X11 apps run through
      Xwayland; per-app volume and portals work.
- [ ] LumenFS: the crash-consistency, fuzzing and POSIX suites pass on all three implementations; disks move
      between editions.
- [ ] Video playback and screen recording work on both editions; the browser hits its §11 C1 goals.
- [ ] English and Spanish are complete; `tools/license-check.py` passes; every release has signed packages on
      GitHub Releases/Pages and GPL source tarballs.
- [ ] (After 1.0, once Ben adds machines) real hardware per A16; Core Wi-Fi per A17; Secure Boot per C10.
- [ ] `make check` is green: host unit tests, both QEMU suites, screenshot tests, the 30-minute fuzz
      and stress run on Core.
- [ ] Every blocker in `docs/BLOCKERS.md` is resolved or explicitly deferred with a reason.

---

## 13. Suggested milestone order (follow it unless a blocker forces a reorder)

`0.1–0.4 (incl. ci.yml) → S0 → S1 → S2 → S3 (design system first, §5.11) → S7(libconf, libauth, liblumenfs) →
S4 → S4c → S5 → S6 → S2b → S4b → S9 → S11 → B1 → B2 → B3 → B4 → B5 → B6 → B12 → B7 → S7(rest) → B8 → B9 →
B10 → B11 → S10 → S12 → C9(Linux) → [Gate S] → [Gate B] → A1 → A2 → A3 → A4 → A5 → A6 → A7 → A7b → A8 → A8b →
A9 → A10 → A11 → A12 → A13 → A15 → C9(Core) → A14 → [Gate A] → S8/C1 → C2 → C3 → C4 → C5 → C6 → C7 →
[Stage 2: Proxmox, when available] → [Definition of Done] → C10 → A16 → A17`

**Infrastructure milestones:** `release.yml` and GitHub Pages publishing are set up at B7 (the first ISO);
the Proxmox runner (§2A.2) is added whenever Ben provides access. Don't wait for it; keep going on Stage 1.

---

## 14. Kickoff prompt (paste this to Sonnet in Claude Code)

> Read PLAN.md in this repository completely. It is the full specification for Lumen OS, and you are
> the implementer. Follow §1 (Kickoff) now, then execute the milestones in the order given in §13. Obey
> the Autonomy Rules in §2: never stop to ask questions, decide and log in docs/DECISIONS.md, test-gate
> every milestone, commit after each green milestone, and keep docs/PROGRESS.md current so any future
> session can resume. Keep going until the Definition of Done in §12 is met or you run out of context;
> before running out, make sure PROGRESS.md and the subsystem docs say exactly where to resume.
