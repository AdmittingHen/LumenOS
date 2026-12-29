#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""License checks (PLAN.md §3.1): every Lumen source file carries an SPDX MIT header, and no
copyleft license identifier appears in our own source trees."""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUR_TREES = ["core", "shared", "linux", "tools", "tests", "mk", "deps/lv_conf.h", "Makefile"]
SOURCE_EXT = {".c", ".h", ".py", ".sh", ".mk", ".S", ".asm", ".ld"}
COPYLEFT = ("GPL-", "LGPL-", "AGPL-", "MPL-", "EPL-")
# The LumenFS Linux driver is MIT but declares MODULE_LICENSE("Dual MIT/GPL") to Linux (§3.1).
COPYLEFT_ALLOWED = {"linux/fs/lumenfs"}


def files():
    for t in OUR_TREES:
        p = ROOT / t
        if p.is_file():
            yield p
        elif p.is_dir():
            for f in p.rglob("*"):
                if f.is_file() and (f.suffix in SOURCE_EXT or f.name == "Makefile"):
                    yield f


def main() -> int:
    errors = []
    for f in files():
        rel = f.relative_to(ROOT).as_posix()
        head = "\n".join(f.read_text(errors="replace").splitlines()[:5])
        if "SPDX-License-Identifier: MIT" not in head:
            errors.append(f"{rel}: missing 'SPDX-License-Identifier: MIT' in the first 5 lines")
        if not any(rel.startswith(a) for a in COPYLEFT_ALLOWED):
            for line in f.read_text(errors="replace").splitlines():
                if "SPDX-License-Identifier:" in line and any(c in line for c in COPYLEFT):
                    errors.append(f"{rel}: copyleft SPDX identifier in our tree: {line.strip()}")
    for e in errors:
        print("license-check:", e)
    print(f"license-check: {'FAIL' if errors else 'PASS'} ({len(list(files()))} files)")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
