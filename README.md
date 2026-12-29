# Lumen OS

A graphical, multi-user, networked x86-64 operating system written in C, with every pixel drawn by
[LVGL](https://lvgl.io). It ships as two editions built from this one repository:

| Edition | Kernel | Output |
|---|---|---|
| **Lumen Core** | Our own kernel, written from scratch | `build/lumen-core.iso` |
| **Lumen Linux** | Linux 6.18 LTS (kernel only) + our own userland, plus Wayland/X11/Flatpak app support | `build/lumen-linux.iso` |

Both editions run the same desktop (feature parity with KDE Plasma 6 is the bar), the same apps and
the same package manager. The full specification is in [PLAN.md](PLAN.md); current status is in
[docs/PROGRESS.md](docs/PROGRESS.md).

> **Status:** early development (Phase 0). Nothing here is usable as a daily OS yet.

## Building

```sh
tools/setup-host.sh      # install host packages (Ubuntu/Debian, Fedora, Arch)
tools/fetch-deps.sh      # fetch pinned dependencies into deps/src and build Limine
make host                # LVGL host preview (SDL)
make compositor          # the compositor; run build/host/bin/lumen-compositor --exec <app>
make core-iso            # build/lumen-core.iso
make run-core            # boot it in QEMU (UEFI)
make check               # all tests available at the current stage
```

## License

MIT — see [LICENSE](LICENSE). Third-party components keep their own licenses; see
[THIRD_PARTY.md](THIRD_PARTY.md).
