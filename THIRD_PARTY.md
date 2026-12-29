# Third-party components

Lumen's own code is MIT (see [LICENSE](LICENSE)). The components below are fetched at pinned
commits by `tools/fetch-deps.sh` (see `deps/VERSIONS`) and keep their own licenses. This file
grows as dependencies from PLAN.md §3 are added.

| Component | Version | License | Used for |
|---|---|---|---|
| [LVGL](https://github.com/lvgl/lvgl) | v9.5.0 | MIT | All graphics and UI |
| [Limine](https://github.com/limine-bootloader/limine) | v12.12.0 | BSD-2-Clause | Bootloader (BIOS + UEFI) |
| Limine boot protocol header (`limine.h`) | bundled with Limine 12.12.0 | 0BSD | Kernel ↔ bootloader interface |

LVGL's bundled Montserrat fonts are under the SIL Open Font License 1.1; they are placeholders until
the Lumen type system (PLAN.md §5.11, S3) lands.
