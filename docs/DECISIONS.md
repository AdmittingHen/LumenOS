# Decisions log

Format: date — decision — alternatives — reason. Newest at the bottom.

- 2026-12-29 — Project-level decisions are locked in PLAN.md §0.1 (MIT license, VMs only for 1.0,
  staged CI, x86-64-v2 baseline, LumenFS, Wayland/Flatpak on Lumen Linux, FFmpeg LGPL, own visual identity,
  English + Spanish). — n/a — Chosen by the project owner.
- 2026-12-29 — Third-party sources are **fetched at pinned commits** into `deps/src/` (gitignored) by
  `tools/fetch-deps.sh` and verified by commit hash, instead of being committed into the repo. —
  Committing vendored trees; git submodules. — Keeps the repo small, the pins are exact and verified, and
  CI caches `deps/src`. Small config files we own (e.g. `deps/lv_conf.h`) are committed.
- 2026-12-29 — **Limine 12.12.0 is built from source.** — Prebuilt `-binary` tags. — The binary
  branches on GitHub stop at v11.4.1 and Codeberg is not reachable from the build environment; Limine's
  `./bootstrap` only fetches from GitHub, so a source build works everywhere.
- 2026-12-29 — The project owner asked Claude (Opus) to implement the plan directly instead of
  handing it to Sonnet. PLAN.md still describes the work for any implementer.
- 2026-12-29 — CI step order for KVM: the udev rule is applied, but `/dev/kvm` only became writable by the time
  the tests ran, so the harness detects KVM itself at run time (it did use KVM on `ubuntu-24.04`). — Failing the job
  when KVM is missing. — GitHub does not officially support nested virtualization, so TCG must stay a working fallback.
- 2026-12-29 — **Lumen Bus has its own wire format** (self-describing tagged values) instead of the D-Bus wire
  protocol. — Reusing D-Bus (sd-bus/libdbus). — D-Bus libraries are GPL/LGPL or systemd-bound and too large to
  port to Lumen Core; a tagged format is simpler to validate and fuzz. Linux apps still get D-Bus on Lumen Linux
  through `lbus-dbus-bridge` (§5.9).
- 2026-12-29 — **Maps capped at 4096 entries** (arrays stay at 1,000,000). — Hashing map keys. — Duplicate-key
  checks are linear; the cap keeps a hostile message from costing quadratic time. Large collections use arrays.
- 2026-12-29 — **lbusd cleans up dead connections only from the main loop** (`conn_kill` just marks them). —
  Immediate cleanup. — Cleanup can be triggered from inside a delivery while names or queues are being walked;
  the integration test caught a use-after-free from exactly that.
- 2026-12-29 — **Fuzzers run in `make check`** (10 s each) and get longer runs in the nightly job. — Nightly only.
  — The text fuzzer found a round-trip bug (`+inf`) within seconds, so short runs on every push pay off.
- 2026-12-29 — **LWP buffers are allocated by the client** (sealed memfds), not by the compositor as PLAN §5.1
  first said. — Compositor-allocated buffers. — Resizing is simpler when the client creates buffers at the size it
  acknowledges (the Wayland model). The compositor requires `F_SEAL_SHRINK`, so a client cannot shrink a mapped buffer
  and crash the compositor with SIGBUS. PLAN §5.1 updated.
- 2026-12-29 — **Commits match the most recently acknowledged CONFIGURE**, not the most recently sent one. — Strict
  "current size". — Frames already in flight when a resize is sent are legitimate; the end-to-end test hit exactly
  that race.
- 2026-12-29 — **libui renders each window as its own lv_display in DIRECT mode with two shared buffers**, holding
  `lv_display_flush_ready` until the compositor releases the next buffer. — PARTIAL mode with a copy into shared
  memory. — No extra copy; LVGL's own buffer sync keeps both buffers current.
- 2026-12-29 — **HiDPI scaling is deferred to S2/S3** (the scale is already carried in WELCOME/CONFIGURE). — Doing it
  in S1. — It needs the compositor and the theme's size tokens to be meaningful.
- 2026-12-29 — **Keyboard focus groups follow the "current" window**: widgets join the group of the window most
  recently created or made current. — A group per widget tree, found by walking parents. — LVGL adds new widgets to
  the default group; switching the default per window is simple and predictable.
- 2026-12-29 — **The compositor's scene graph is LVGL** (one lv_display per output, windows as image objects
  inside frame objects). — A hand-written compositor with its own blitter. — LVGL already does damage tracking,
  clipping, stacking, shadows and rounded corners, and the S2b effects (opacity, transforms, blur) are LVGL styles.
  Our own SIMD blits can replace hot paths later (C6).
- 2026-12-29 — **Resizes apply on the first commit at the new size**, not on ACK_CONFIGURE. — Apply on ack. — The
  screenshots showed an empty frame between ack and the next commit; keeping the old content avoids the flash.
- 2026-12-29 — **Keyboard layouts live in the compositor** (`libkeymap`); PAL backends only report evdev keycodes. —
  Backends translating keys. — One layout implementation for every backend (SDL, evdev, Core), as libxkbcommon does
  on Linux desktops.
- 2026-12-29 — **A window belongs to one output** (by its centre) in S2. — Drawing windows across outputs. — Simpler;
  spanning comes with the multi-monitor work in S2b/B4 if needed.
- 2026-12-29 — **Tests drive the compositor through a control socket** that only exists with `--control`. — Driving
  it over the Lumen Bus. — No daemon needed for compositor tests; the bus interface for the shell comes in S4.
- 2026-12-29 — **Design system v0.1 "ink and paper, lit by amber"** (docs/design-system.md): warm paper / deep ink
  neutrals, amber as the single accent, the wick, glow focus, integrated title bars, the lantern launcher; Inter +
  JetBrains Mono. — A blue accent; neutral grey light theme. — Every other major desktop uses blue; amber ties to the
  boot glow and the name. Contrast measured to WCAG AA. Sent to Ben for review before the theme is applied.
- 2026-12-29 — **Fonts are fetched as release archives pinned by SHA-256** (`tools/fetch-deps.sh`). — Git clones. —
  The font repositories are very large; the release zips are small and stable.
- 2026-12-29 — **Design review (Ben): Amber default accent with more options; Dark, Light and Warm themes; keep the
  wick.** Six accents (Amber, Sky, Jade, Violet, Rose, Graphite). Warm is the default theme (the signature look);
  Light is a neutral cool grey. Twilight deferred. Brand surfaces (lantern, boot glow) stay amber.
- 2026-12-29 — **Palettes are base theme + accent, composed at runtime** (`lumen_palette_make`). — 18 hand-written
  palettes. — Fewer values to keep consistent; a unit test checks contrast for every combination, and it caught
  hover states on white-text accents that were too light (fixed: those hovers go darker).
- 2026-12-29 — **libtheme is shared by libui and the compositor; the compositor styles its chrome explicitly** from
  the palette instead of installing the LVGL theme on outputs. — Theme everything. — Window frames are plain objects
  whose padding and size are geometry; theme padding would break layout.
- 2026-12-29 — **Default LVGL buttons are the primary (accent) button**; `lumen_button_variant()` gives secondary,
  ghost and destructive. — Default secondary. — Matches LVGL's convention, so third-party LVGL code looks right.
- 2026-12-29 — **Appearance lives in `$XDG_CONFIG_HOME/lumen/appearance.conf`, with env overrides**; live switching
  through `lumen_theme_set` (compositor: `appearance` control command). Bus broadcast of changes comes with S4.
- 2026-12-29 — **libauth parses account files strictly and never rewrites a file it could not parse.** — Tolerant
  parsing that skips bad lines. — Skipping lines silently drops accounts on the next save; a hard error with a line
  number is recoverable, data loss is not.
- 2026-12-29 — **Argon2id defaults m=64 MiB, t=3, p=1** (RFC 9106 second recommendation; Monocypher computes lanes
  sequentially, so p>1 only costs time). Stored-hash parameters are bounded (m ≤ 1 GiB, t ≤ 64, p ≤ 16).
- 2026-12-29 — **Locked accounts report LOCKED only to the correct password; unknown users cost a dummy hash.** —
  Report locked/unknown immediately. — Neither state leaks to someone guessing.
- 2026-12-29 — **Faillog records existing users only.** — Record every name tried. — Unbounded growth from guesses;
  documented the smaller leak in docs/auth.md.
- 2026-12-29 — **lsudo timestamps use CLOCK_BOOTTIME + boot id**, not wall-clock time. — mtime. — Changing the clock
  must not extend a timestamp, and a reboot must invalidate it.
- 2026-12-29 — **Monocypher is built with its own flags (`-w`)**, outside our warning set, as third-party code.
- 2026-12-29 — **LumenFS checkpoints every commit synchronously; transactions always start at log offset 1.** —
  An asynchronous circular log. — Far simpler replay and space accounting; the format keeps `tail` so an async
  writer can come later without a format change. Cost: three flushes per commit (group commit amortises).
- 2026-12-29 — **No revoke records: blocks freed in a transaction are quarantined until it is checkpointed.** —
  ext4-style revoke records. — With synchronous checkpoints the quarantine is one bitmap copy per touched group.
- 2026-12-29 — **Directory hashing is SipHash-2-4 with a per-volume secret seed.** — An unkeyed hash. — Keyed
  hashing makes collision attacks on large directories impractical; collisions are still handled (equal hashes stay
  in one leaf).
- 2026-12-29 — **Deletion reserve of 1/1024 of the volume (32–8192 blocks).** — ext4's 5% root reserve. — Only
  deletion paths may use it; it guarantees space can always be freed. A root reserve is policy for later.
- 2026-12-29 — **fsck repairs through the journal and rescans between phases; damaged trees are dropped, not
  salvaged.** — Salvaging partial extent/directory trees. — Correct and simple first; files from a dropped directory
  are reattached to /lost+found, so only the damaged node's own content is lost.
- 2026-12-29 — **lumenfs-fuse pins every inode the kernel has looked up until FUSE forgets it.** — Only open files.
  — The POSIX suite showed open() racing rename could find the old target freed; the Core and Linux drivers must
  follow the same rule with their inode references.
- 2026-12-29 — **Inode tables are zeroed at mkfs (no lazy init in 1.0).** — Lazy initialisation. — Every inode read
  can verify a checksum or all-zeros; lazy init needs a high-water mark and is planned with the installer work.
