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
