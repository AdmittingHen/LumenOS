# Third-party components

Lumen's own code is MIT (see [LICENSE](LICENSE)). The components below are fetched at pinned
commits by `tools/fetch-deps.sh` (see `deps/VERSIONS`) and keep their own licenses. This file
grows as dependencies from PLAN.md §3 are added.

| Component | Version | License | Used for |
|---|---|---|---|
| [LVGL](https://github.com/lvgl/lvgl) | v9.5.0 | MIT | All graphics and UI |
| [Limine](https://github.com/limine-bootloader/limine) | v12.12.0 | BSD-2-Clause | Bootloader (BIOS + UEFI) |
| Limine boot protocol header (`limine.h`) | bundled with Limine 12.12.0 | 0BSD | Kernel ↔ bootloader interface |

| [Inter](https://github.com/rsms/inter) | 4.1 | SIL OFL 1.1 | UI typeface (Regular, Medium, SemiBold, Display SemiBold) |
| [JetBrains Mono](https://github.com/JetBrains/JetBrainsMono) | 2.304 | SIL OFL 1.1 | Monospace typeface (terminal, editor, code) |

LVGL's bundled Montserrat fonts are under the SIL Open Font License 1.1; they are fallbacks for builds without the
TTF fonts (and the source of the symbol glyphs until the Lumen icon set lands in S9).
| Monocypher | 4.0.2 | BSD-2-Clause OR CC0-1.0 (we use BSD-2-Clause) | https://github.com/LoupVaillant/Monocypher | Argon2id password hashing (libauth); later Ed25519, BLAKE2b, ChaCha20 |

Host-only tools (never part of an OS image): `lumenfs-fuse` links the system's libfuse3 (LGPL-2.1, dynamic).
