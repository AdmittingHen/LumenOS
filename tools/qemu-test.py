#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Lumen OS QEMU test harness (PLAN.md §6 0.4, §2A).

Subcommands:
  run              boot an ISO in QEMU for a human (serial on stdio)
  suite            run a JSON test suite headless; writes JUnit XML, a Markdown summary and screenshots
  host-screenshot  run the SDL host build headless, save a screenshot and sanity-check it

Protocol with the guest: the kernel prints "[TEST] <name> PASS|FAIL" lines on COM1, then
"[TEST] done PASS|FAIL" and exits through isa-debug-exit (exit status 33 = pass, 35 = fail), or
"[TEST] hold" when the harness should take a screenshot and stop QEMU itself.
Extra kernel arguments go through fw_cfg (opt/lumen/cmdline), so one ISO serves every test.

KVM is used when /dev/kvm is writable; otherwise TCG (slower, with longer timeouts).
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from dataclasses import dataclass, field
from pathlib import Path
from xml.sax.saxutils import escape

OVMF_CODE_CANDIDATES = [
    "/usr/share/OVMF/OVMF_CODE_4M.fd",
    "/usr/share/OVMF/OVMF_CODE.fd",
    "/usr/share/edk2/ovmf/OVMF_CODE.fd",
    "/usr/share/edk2/x64/OVMF_CODE.4m.fd",
]
OVMF_VARS_CANDIDATES = [
    "/usr/share/OVMF/OVMF_VARS_4M.fd",
    "/usr/share/OVMF/OVMF_VARS.fd",
    "/usr/share/edk2/ovmf/OVMF_VARS.fd",
    "/usr/share/edk2/x64/OVMF_VARS.4m.fd",
]
EXIT_PASS, EXIT_FAIL = 33, 35


def kvm_available() -> bool:
    return os.access("/dev/kvm", os.R_OK | os.W_OK)


def first_existing(paths: list[str]) -> str | None:
    return next((p for p in paths if os.path.exists(p)), None)


# ----------------------------------------------------------------------------------------------
# PNG reading (for screenshot assertions). Supports 8-bit RGB/RGBA, non-interlaced, all filters.
# ----------------------------------------------------------------------------------------------
def read_png(path: Path) -> tuple[int, int, int, bytes]:
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: not a PNG")
    pos, idat, width = 8, b"", 0
    height = color_type = 0
    while pos < len(data):
        (length,) = struct.unpack(">I", data[pos:pos + 4])
        ctype = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            width, height, depth, color_type, _, _, interlace = struct.unpack(">IIBBBBB", chunk)
            if depth != 8 or interlace != 0 or color_type not in (2, 6):
                raise ValueError(f"{path}: unsupported PNG format")
        elif ctype == b"IDAT":
            idat += chunk
        elif ctype == b"IEND":
            break
    bpp = 3 if color_type == 2 else 4
    raw = zlib.decompress(idat)
    stride = width * bpp
    out = bytearray(height * stride)
    prev = bytearray(stride)
    i = 0
    for y in range(height):
        ftype = raw[i]
        i += 1
        line = bytearray(raw[i:i + stride])
        i += stride
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0
            b = prev[x]
            c = prev[x - bpp] if x >= bpp else 0
            if ftype == 1:
                line[x] = (line[x] + a) & 0xFF
            elif ftype == 2:
                line[x] = (line[x] + b) & 0xFF
            elif ftype == 3:
                line[x] = (line[x] + ((a + b) >> 1)) & 0xFF
            elif ftype == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                line[x] = (line[x] + pred) & 0xFF
        out[y * stride:(y + 1) * stride] = line
        prev = line
    return width, height, bpp, bytes(out)


def pixel(img: tuple[int, int, int, bytes], x: int, y: int) -> tuple[int, int, int]:
    w, _, bpp, buf = img
    o = (y * w + x) * bpp
    return buf[o], buf[o + 1], buf[o + 2]


def close_rgb(a: tuple[int, int, int], b: tuple[int, int, int], tol: int = 24) -> bool:
    return all(abs(x - y) <= tol for x, y in zip(a, b))


def distinct_colors(img: tuple[int, int, int, bytes], samples: int = 400) -> int:
    w, h, _, _ = img
    seen = set()
    for i in range(samples):
        seen.add(pixel(img, (i * 7919) % w, (i * 104729) % h))
    return len(seen)


# ----------------------------------------------------------------------------------------------
# QEMU
# ----------------------------------------------------------------------------------------------
@dataclass
class Case:
    name: str
    firmware: str = "uefi"            # uefi | bios
    smp: int = 1
    cpu: str = "max"
    memory: str = "512M"
    cmdline: str = "lumen.test"
    timeout: int = 60                 # seconds under KVM; scaled up under TCG
    expect: list[str] = field(default_factory=list)   # test names that must PASS
    screenshot: dict | None = None    # {"checks": [{"at": [fx, fy], "rgb": [r,g,b], "tol": n}]}


@dataclass
class Result:
    case: Case
    passed: bool
    duration: float
    message: str
    serial: str
    tests: dict[str, bool]
    screenshot: Path | None = None


class Qmp:
    def __init__(self, path: str, timeout: float = 10):
        deadline = time.time() + timeout
        while True:
            try:
                self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                self.sock.connect(path)
                break
            except OSError:
                if time.time() > deadline:
                    raise
                time.sleep(0.1)
        self.f = self.sock.makefile("rwb")
        self._read()  # greeting
        self.cmd("qmp_capabilities")

    def _read(self) -> dict:
        while True:
            line = self.f.readline()
            if not line:
                raise ConnectionError("QMP closed")
            msg = json.loads(line)
            if "event" not in msg:
                return msg

    def cmd(self, name: str, **args) -> dict:
        self.f.write(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
        self.f.flush()
        reply = self._read()
        if "error" in reply:
            raise RuntimeError(f"QMP {name}: {reply['error']}")
        return reply.get("return", {})

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


def qemu_command(iso: Path, case: Case, workdir: Path, serial_path: Path | None, qmp_path: str | None,
                 headless: bool = True) -> list[str]:
    cmd = ["qemu-system-x86_64", "-machine", "q35", "-m", case.memory, "-smp", str(case.smp),
           "-cdrom", str(iso), "-boot", "d", "-no-reboot",
           "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04"]
    if kvm_available():
        cmd += ["-accel", "kvm", "-cpu", "host" if case.cpu == "max" else case.cpu]
    else:
        cmd += ["-accel", "tcg,thread=multi", "-cpu", case.cpu]
    if case.firmware == "uefi":
        code, vars_src = first_existing(OVMF_CODE_CANDIDATES), first_existing(OVMF_VARS_CANDIDATES)
        if not code or not vars_src:
            raise FileNotFoundError("OVMF firmware not found; install the 'ovmf' package")
        vars_copy = workdir / "OVMF_VARS.fd"
        shutil.copy(vars_src, vars_copy)
        cmd += ["-drive", f"if=pflash,format=raw,readonly=on,file={code}",
                "-drive", f"if=pflash,format=raw,file={vars_copy}"]
    if case.cmdline:
        cmd += ["-fw_cfg", f"name=opt/lumen/cmdline,string={case.cmdline}"]
    if headless:
        cmd += ["-display", "none"]
    cmd += ["-serial", f"file:{serial_path}" if serial_path else "stdio"]
    if qmp_path:
        cmd += ["-qmp", f"unix:{qmp_path},server=on,wait=off"]
    return cmd


def run_case(iso: Path, case: Case, out: Path) -> Result:
    timeout = case.timeout * (1 if kvm_available() else 4)
    with tempfile.TemporaryDirectory(prefix="lumen-qemu-") as td:
        work = Path(td)
        serial = work / "serial.log"
        qmp_path = str(work / "qmp.sock")
        cmd = qemu_command(iso, case, work, serial, qmp_path)
        start = time.time()
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        shot_path = None
        message = ""
        held = False
        try:
            while time.time() - start < timeout:
                text = serial.read_text(errors="replace") if serial.exists() else ""
                if "[TEST] hold" in text:
                    held = True
                    break
                if proc.poll() is not None:
                    break
                time.sleep(0.2)
            else:
                message = f"timeout after {timeout}s"
            if held and case.screenshot is not None:
                qmp = Qmp(qmp_path)
                shot_path = out / f"{case.name}.png"
                qmp.cmd("screendump", filename=str(shot_path), format="png")
                time.sleep(0.5)
                qmp.cmd("quit")
                qmp.close()
        finally:
            if proc.poll() is None:
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
            qemu_out = proc.stdout.read().decode(errors="replace") if proc.stdout else ""
        duration = time.time() - start
        text = serial.read_text(errors="replace") if serial.exists() else ""

    tests: dict[str, bool] = {}
    for line in text.splitlines():
        parts = line.strip().split()
        if len(parts) == 3 and parts[0] == "[TEST]" and parts[2] in ("PASS", "FAIL"):
            tests[parts[1]] = parts[2] == "PASS"

    passed = not message
    if passed and not held:
        if proc.returncode != EXIT_PASS:
            passed = False
            message = f"QEMU exit status {proc.returncode} (expected {EXIT_PASS})"
    for name in case.expect:
        if not tests.get(name):
            passed = False
            message = message or f"test '{name}' {'failed' if name in tests else 'missing'}"
    if any(v is False for v in tests.values()):
        passed = False
        message = message or "failed: " + ", ".join(k for k, v in tests.items() if not v)

    if passed and case.screenshot is not None:
        if not shot_path or not shot_path.exists():
            passed, message = False, "no screenshot taken"
        else:
            try:
                img = read_png(shot_path)
                if distinct_colors(img) < 8:
                    passed, message = False, "screenshot is (nearly) uniform"
                for chk in case.screenshot.get("checks", []):
                    fx, fy = chk["at"]
                    x, y = int(fx * (img[0] - 1)), int(fy * (img[1] - 1))
                    got = pixel(img, x, y)
                    if not close_rgb(got, tuple(chk["rgb"]), chk.get("tol", 24)):
                        passed = False
                        message = f"pixel at {chk['at']} is {got}, expected ~{tuple(chk['rgb'])}"
                        break
            except (ValueError, zlib.error) as e:
                passed, message = False, f"bad screenshot: {e}"

    if not passed and qemu_out.strip():
        text += "\n--- qemu output ---\n" + qemu_out
    return Result(case, passed, duration, message or "ok", text, tests, shot_path)


def write_reports(results: list[Result], out: Path, suite_name: str) -> None:
    out.mkdir(parents=True, exist_ok=True)
    failures = sum(not r.passed for r in results)
    xml = [f'<?xml version="1.0" encoding="UTF-8"?>',
           f'<testsuite name="{escape(suite_name)}" tests="{len(results)}" failures="{failures}">']
    for r in results:
        xml.append(f'  <testcase classname="{escape(suite_name)}" name="{escape(r.case.name)}" time="{r.duration:.2f}">')
        if not r.passed:
            xml.append(f'    <failure message="{escape(r.message)}"/>')
        xml.append(f"    <system-out>{escape(r.serial)}</system-out>")
        xml.append("  </testcase>")
    xml.append("</testsuite>")
    (out / f"{suite_name}.junit.xml").write_text("\n".join(xml) + "\n")

    accel = "KVM" if kvm_available() else "TCG (no KVM)"
    md = [f"### {suite_name} — {len(results) - failures}/{len(results)} passed ({accel})", "",
          "| Case | Result | Time | Detail |", "|---|---|---|---|"]
    for r in results:
        md.append(f"| {r.case.name} | {'✅' if r.passed else '❌'} | {r.duration:.1f}s | {r.message} |")
    (out / f"{suite_name}.summary.md").write_text("\n".join(md) + "\n")
    for r in results:
        (out / f"{r.case.name}.serial.log").write_text(r.serial)


def cmd_suite(args) -> int:
    spec = json.loads(Path(args.suite).read_text())
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    cases = [Case(**c) for c in spec["cases"]]
    if args.quick:
        cases = cases[:1]
    if args.shard:
        i, n = (int(x) for x in args.shard.split("/"))
        cases = [c for k, c in enumerate(cases) if k % n == i - 1]
    suite_name = spec.get("name", Path(args.suite).stem)
    print(f"[harness] {suite_name}: {len(cases)} case(s), accel={'kvm' if kvm_available() else 'tcg'}")
    results = []
    for c in cases:
        r = run_case(Path(args.iso), c, out)
        results.append(r)
        print(f"[harness] {'PASS' if r.passed else 'FAIL'} {c.name} ({r.duration:.1f}s) {r.message}")
        if not r.passed:
            tail = "\n".join(r.serial.splitlines()[-25:])
            print("  serial tail:\n    " + tail.replace("\n", "\n    "))
    write_reports(results, out, suite_name)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a") as f:
            f.write((out / f"{suite_name}.summary.md").read_text())
    return 0 if all(r.passed for r in results) else 1


def cmd_run(args) -> int:
    case = Case(name="interactive", firmware=args.firmware, smp=args.smp, memory=args.memory,
                cmdline=args.cmdline)
    with tempfile.TemporaryDirectory(prefix="lumen-qemu-") as td:
        cmd = qemu_command(Path(args.iso), case, Path(td), None, None, headless=args.headless)
        print("[harness]", " ".join(cmd))
        return subprocess.call(cmd)


def cmd_host_screenshot(args) -> int:
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env.setdefault("SDL_VIDEODRIVER", "dummy")
    rc = subprocess.call([args.bin, "--screenshot", str(out), "--frames", str(args.frames)], env=env)
    if rc != 0 or not out.exists():
        print(f"[harness] FAIL host-screenshot (exit {rc})")
        return 1
    img = read_png(out)
    if distinct_colors(img) < 8:
        print("[harness] FAIL host-screenshot: image is (nearly) uniform")
        return 1
    print(f"[harness] PASS host-screenshot {img[0]}x{img[1]} -> {out}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    r = sub.add_parser("run", help="boot an ISO interactively")
    r.add_argument("--iso", required=True)
    r.add_argument("--firmware", choices=["uefi", "bios"], default="uefi")
    r.add_argument("--smp", type=int, default=2)
    r.add_argument("--memory", default="1G")
    r.add_argument("--cmdline", default="")
    r.add_argument("--headless", action="store_true")
    r.set_defaults(func=cmd_run)

    s = sub.add_parser("suite", help="run a JSON test suite headless")
    s.add_argument("--iso", required=True)
    s.add_argument("--suite", required=True)
    s.add_argument("--out", required=True)
    s.add_argument("--quick", action="store_true", help="first case only")
    s.add_argument("--shard", help="i/n: run every n-th case starting at i (1-based)")
    s.set_defaults(func=cmd_suite)

    h = sub.add_parser("host-screenshot", help="screenshot the SDL host build")
    h.add_argument("--bin", required=True)
    h.add_argument("--out", required=True)
    h.add_argument("--frames", type=int, default=30)
    h.set_defaults(func=cmd_host_screenshot)

    args = ap.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
