# Test harness

`tools/qemu-test.py` (PLAN.md §6 0.4).

- **Guest protocol:** the kernel prints `[TEST] <name> PASS|FAIL` on COM1, then `[TEST] done PASS|FAIL`,
  and exits through `isa-debug-exit` (port 0xF4): QEMU exit status 33 = pass, 35 = fail.
  `[TEST] hold` means "take a screenshot, then stop me".
- **Test mode** is switched on through fw_cfg, not the ISO: `-fw_cfg name=opt/lumen/cmdline,string=lumen.test`.
  The harness adds it; `lumen.test=hold` also holds for a screenshot. The same works on Proxmox through `args:`.
- **Suites** are JSON files in `tests/boot/` (cases: firmware, CPU count and model, memory, expected tests,
  screenshot pixel checks). Results: `build/tests/<suite>.junit.xml`, `<suite>.summary.md` (also written to
  the GitHub job summary), per-case serial logs and PNG screenshots.
- **Acceleration:** KVM when `/dev/kvm` is writable, otherwise TCG with 4× timeouts.
- **Host screenshots:** `host-screenshot` runs the SDL build with `SDL_VIDEODRIVER=dummy`, so no X server is needed.

Commands: `make check` (everything), `make check-quick` (unit tests + first boot case),
`tools/qemu-test.py suite --shard i/n` to split long suites across CI jobs.
