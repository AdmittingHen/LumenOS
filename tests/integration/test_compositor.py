#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Scripted test of lumen-compositor (S2 acceptance): drives the real compositor (headless PAL) and the
real two-window LVGL demo app through the test control socket, checking window state and pixels.

Usage: test_compositor.py COMPOSITOR DEMO_APP SCREENSHOT_DIR
"""
import importlib.util
import json
import os
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("qemu_test", ROOT / "tools" / "qemu-test.py")
qt = importlib.util.module_from_spec(spec)
sys.modules["qemu_test"] = qt
spec.loader.exec_module(qt)

BLUE, ORANGE, GREEN, MAGENTA = (0x2E, 0x6B, 0xE6), (0xE6, 0xA1, 0x2E), (0x30, 0xA0, 0x50), (0xA0, 0x30, 0x70)
TITLE_H = 40  # replaced by the compositor's reported value at startup
OUT_W, OUT_H = 1280, 800
TILE_LEFT, TILE_RIGHT, TILE_TOP_LEFT, TILE_MAXIMIZED = 1, 2, 5, 9
STATE_ACTIVATED, STATE_MAXIMIZED = 1, 2

failures = []
current = "setup"


def check(cond, msg):
    if not cond:
        failures.append(f"{current}: {msg}")
        print(f"  FAIL {current}: {msg}", file=sys.stderr)
    return cond


class Ctl:
    def __init__(self, path):
        deadline = time.time() + 10
        while True:
            try:
                self.sock = socket.socket(socket.AF_UNIX)
                self.sock.connect(path)
                break
            except OSError:
                if time.time() > deadline:
                    raise
                time.sleep(0.05)
        self.f = self.sock.makefile("rw")

    def cmd(self, line):
        self.f.write(line + "\n")
        self.f.flush()
        r = self.f.readline().strip()
        if r.startswith("error"):
            raise RuntimeError(f"{line!r}: {r}")
        return r

    def json(self, line):
        return json.loads(self.cmd(line))

    def windows(self):
        return {w["title"]: w for w in self.json("windows")}

    def stack(self):
        return [w["title"] for w in self.json("windows")]

    def state(self):
        return self.json("state")

    def wait(self, pred, timeout=8.0, what="condition"):
        deadline = time.time() + timeout
        while time.time() < deadline:
            try:
                if pred(self.windows()):
                    return True
            except KeyError:
                pass
            time.sleep(0.05)
        return check(False, f"timed out waiting for {what}")

    def settled(self, title, timeout=8.0):
        return self.wait(lambda ws: title in ws and ws[title]["pending"] == 0 and ws[title]["mapped"],
                         timeout, f"{title} to settle")

    def pointer(self, x, y):
        self.cmd(f"pointer {int(x)} {int(y)}")

    def click(self, x, y, button="left", hold=0.05):
        self.pointer(x, y)
        self.cmd(f"button {button} down")
        time.sleep(hold)
        self.cmd(f"button {button} up")

    def drag(self, x0, y0, x1, y1, steps=12):
        self.pointer(x0, y0)
        self.cmd("button left down")
        for i in range(1, steps + 1):
            self.pointer(x0 + (x1 - x0) * i / steps, y0 + (y1 - y0) * i / steps)
            time.sleep(0.01)
        time.sleep(0.05)
        self.cmd("button left up")

    def shot(self, name):
        path = Path(SCREENS) / f"compositor-{name}.png"
        self.cmd(f"screenshot {path}")
        return qt.read_png(path)


def px(img, x, y):
    return qt.pixel(img, int(x), int(y))


def near(a, b, tol=12):
    return all(abs(p - q) <= tol for p, q in zip(a, b))


def title_point(w, dx=60):
    return w["x"] + dx, w["y"] - TITLE_H // 2


def content_point(w, fx=0.1, fy=0.1):
    return w["x"] + w["w"] * fx, w["y"] + w["h"] * fy


def main():
    global current, SCREENS, TITLE_H
    comp_bin, demo, SCREENS = sys.argv[1], sys.argv[2], sys.argv[3]
    os.makedirs(SCREENS, exist_ok=True)
    tmp = tempfile.mkdtemp(prefix="comp-test-")
    sock, ctl_path = f"{tmp}/compositor.sock", f"{tmp}/control.sock"
    log = open(f"{tmp}/compositor.log", "w")
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0",  # BLOCKER-01 (LVGL client only)
               LUMEN_THEME="warm", LUMEN_ACCENT="amber", XDG_CONFIG_HOME=tmp)  # hermetic appearance
    comp = subprocess.Popen([comp_bin, "--pal", f"outputs={OUT_W}x{OUT_H}", "--socket", sock, "--control", ctl_path,
                             "--exec", demo], stderr=log, env=env)
    try:
        c = Ctl(ctl_path)
        TITLE_H = c.state()["title_h"]
        current = "startup"
        check(c.wait(lambda ws: {"Alpha", "Beta"} <= set(ws) and all(ws[t]["mapped"] and ws[t]["pending"] == 0
                                                                      for t in ("Alpha", "Beta")), 15, "both windows"),
              "windows mapped")
        ws = c.windows()
        a, b = ws["Alpha"], ws["Beta"]
        check(a["w"] == 400 and a["h"] == 300 and b["w"] == 360 and b["h"] == 240, f"requested sizes kept: {a} {b}")
        check(a["focused"] and a["states"] & STATE_ACTIVATED, "last mapped window is focused and activated")
        img = c.shot("01-startup")

        current = "design system: wick, title bar, live theme switching"
        check(TITLE_H == 40, f"title bar height follows the design tokens ({TITLE_H})")
        wick = lambda w: (w["x"] + w["w"] // 2, w["y"] - TITLE_H + 1)
        bar = lambda w: (w["x"] + 30, w["y"] - TITLE_H // 2)
        AMBER, SKY, PAPER, INK = (0xF2, 0xA1, 0x2A), (0x7A, 0xA7, 0xFF), (0xF7, 0xF5, 0xF0), (0x10, 0x13, 0x2A)
        check(near(px(img, *wick(a)), AMBER, 20), f"the focused window carries the amber wick {px(img, *wick(a))}")
        check(near(px(img, *bar(a)), PAPER, 6), f"Warm title bar is paper {px(img, *bar(a))}")
        bx, by = wick(b)
        if not (a["x"] - 10 <= bx <= a["x"] + a["w"] + 10 and a["y"] - TITLE_H - 10 <= by <= a["y"] + a["h"]):
            check(not near(px(img, bx, by), AMBER, 40), "an inactive window has no wick")
        check(c.cmd("appearance dark sky") == "ok", "appearance command")
        img = c.shot("01b-dark-sky")
        check(near(px(img, *wick(a)), SKY, 20), f"the wick follows the accent {px(img, *wick(a))}")
        check(near(px(img, *bar(a)), INK, 6), f"Dark title bar is ink {px(img, *bar(a))}")
        check(json.loads(c.cmd("appearance")) == {"theme": "dark", "accent": "sky"}, "appearance reports the switch")
        c.cmd("appearance warm amber")
        img = c.shot("01c-warm-again")
        check(near(px(img, *wick(a)), AMBER, 20), "switching back restores the amber wick")
        check(near(px(img, *content_point(a)), BLUE), f"Alpha content is blue: {px(img, *content_point(a))}")
        check(not near(px(img, *title_point(a)), BLUE) and px(img, *title_point(a)) != px(img, 5, 5),
              "Alpha has a title bar")

        current = "move by dragging the title bar"
        x0, y0 = a["x"], a["y"]
        tx, ty = title_point(a)
        c.drag(tx, ty, tx - 330, ty + 20)
        a = c.windows()["Alpha"]
        check(a["x"] == x0 - 330 and a["y"] == y0 + 20, f"Alpha moved by (-330, +20): now {a['x']},{a['y']}")
        img = c.shot("02-moved")
        check(near(px(img, *content_point(a)), BLUE), "Alpha content drawn at its new position")

        current = "click to focus and raise"
        b = c.windows()["Beta"]
        c.click(*content_point(b, 0.8, 0.8))
        c.wait(lambda ws: ws["Beta"]["focused"], what="Beta focused")
        check(c.stack()[-1] == "Beta", f"Beta raised: stack {c.stack()}")

        current = "clicks reach the app"
        a = c.windows()["Alpha"]
        c.click(a["x"] + a["w"] / 2, a["y"] + a["h"] / 2)  # the Toggle button
        check(c.wait(lambda ws: ws["Alpha"]["focused"], what="Alpha focused"), "Alpha focused by the click")
        deadline = time.time() + 5
        while time.time() < deadline and not near(px(c.shot("03-clicked"), *content_point(a)), ORANGE):
            time.sleep(0.1)
        check(near(px(c.shot("03-clicked"), *content_point(a)), ORANGE), "Alpha turned orange (button clicked)")

        current = "keyboard goes to the focused window"
        b = c.windows()["Beta"]
        c.click(*content_point(b, 0.5, 0.9))
        c.wait(lambda ws: ws["Beta"]["focused"], what="Beta focused")
        c.cmd("type ax")
        deadline = time.time() + 5
        while time.time() < deadline and not near(px(c.shot("04-typed"), *content_point(b, 0.05, 0.95)), MAGENTA):
            time.sleep(0.1)
        check(near(px(c.shot("04-typed"), *content_point(b, 0.05, 0.95)), MAGENTA), "Beta turned magenta (typed 'x')")

        current = "resize from the bottom-right corner"
        a = c.windows()["Alpha"]
        c.click(*title_point(a))  # focus/raise Alpha
        a = c.windows()["Alpha"]
        w0, h0 = a["w"], a["h"]
        cx, cy = a["x"] + a["w"] + 2, a["y"] + a["h"] + 2
        c.drag(cx, cy, cx + 120, cy + 90)
        c.settled("Alpha")
        a = c.windows()["Alpha"]
        check(abs(a["w"] - (w0 + 120)) <= 2 and abs(a["h"] - (h0 + 90)) <= 2, f"Alpha resized to ~{w0+120}x{h0+90}: {a['w']}x{a['h']}")
        time.sleep(0.3)
        img = c.shot("05-resized")
        check(near(px(img, a["x"] + a["w"] - 30, a["y"] + a["h"] - 30), ORANGE), "content fills the new size")

        current = "maximize and restore by double-clicking the title bar"
        before = (a["x"], a["y"], a["w"], a["h"])
        tx, ty = title_point(a)
        c.click(tx, ty)
        time.sleep(0.05)
        c.click(tx, ty)
        c.wait(lambda ws: ws["Alpha"]["tile"] == TILE_MAXIMIZED and ws["Alpha"]["pending"] == 0, what="maximized")
        a = c.windows()["Alpha"]
        check((a["x"], a["y"], a["w"], a["h"]) == (0, TITLE_H, OUT_W, OUT_H - TITLE_H), f"maximized geometry: {a}")
        check(a["states"] & STATE_MAXIMIZED, "MAXIMIZED state sent")
        time.sleep(0.2)
        img = c.shot("06-maximized")
        check(near(px(img, OUT_W - 5, OUT_H - 5), ORANGE), "maximized content reaches the bottom-right corner")
        tx, ty = title_point(a, 200)
        c.click(tx, ty)
        time.sleep(0.05)
        c.click(tx, ty)
        c.wait(lambda ws: ws["Alpha"]["tile"] == 0 and ws["Alpha"]["pending"] == 0, what="restored")
        a = c.windows()["Alpha"]
        check((a["x"], a["y"], a["w"], a["h"]) == before, f"restored to {before}: {(a['x'], a['y'], a['w'], a['h'])}")

        current = "quick tiling with Super+arrows"
        c.cmd("chord Super+Left")
        c.wait(lambda ws: ws["Alpha"]["tile"] == TILE_LEFT and ws["Alpha"]["pending"] == 0, what="tiled left")
        a = c.windows()["Alpha"]
        check((a["x"], a["y"], a["w"], a["h"]) == (0, TITLE_H, OUT_W // 2, OUT_H - TITLE_H), f"left half: {a}")
        c.cmd("chord Super+Up")
        c.wait(lambda ws: ws["Alpha"]["tile"] == TILE_TOP_LEFT and ws["Alpha"]["pending"] == 0, what="top-left quarter")
        a = c.windows()["Alpha"]
        check((a["x"], a["y"], a["w"], a["h"]) == (0, TITLE_H, OUT_W // 2, OUT_H // 2 - TITLE_H), f"top-left quarter: {a}")
        img = c.shot("07-quarter")
        c.cmd("chord Super+Down")
        c.wait(lambda ws: ws["Alpha"]["tile"] == TILE_LEFT, what="back to left half")
        c.cmd("chord Super+Right")
        c.wait(lambda ws: ws["Alpha"]["tile"] == 0 and ws["Alpha"]["pending"] == 0, what="untiled")
        a = c.windows()["Alpha"]
        check((a["x"], a["y"], a["w"], a["h"]) == before, f"untiling restores the floating geometry: {a}")

        current = "drag to the right edge snaps to the right half"
        b = c.windows()["Beta"]
        c.click(*content_point(b, 0.9, 0.9))  # raise Beta above Alpha first
        c.wait(lambda ws: ws["Beta"]["focused"], what="Beta focused")
        tx, ty = b["x"] + b["w"] - 120, b["y"] - TITLE_H // 2
        c.drag(tx, ty, OUT_W - 1, ty)
        c.wait(lambda ws: ws["Beta"]["tile"] == TILE_RIGHT and ws["Beta"]["pending"] == 0, what="Beta snapped right")
        b = c.windows()["Beta"]
        check((b["x"], b["w"], b["h"]) == (OUT_W // 2, OUT_W // 2, OUT_H - TITLE_H), f"right half: {b}")
        img = c.shot("08-snapped")
        check(near(px(img, OUT_W - 10, OUT_H - 10), MAGENTA), "Beta fills the right half")

        current = "virtual desktops"
        c.cmd("chord Ctrl+F2")
        check(c.state()["desktop"] == 1, "switched to desktop 2")
        ws = c.windows()
        check(not ws["Alpha"]["visible"] and not ws["Beta"]["visible"], "windows of desktop 1 are hidden")
        img = c.shot("09-desktop2")
        check(not near(px(img, OUT_W - 10, OUT_H - 10), MAGENTA), "desktop 2 shows the wallpaper")
        c.cmd("chord Ctrl+F1")
        ws = c.windows()
        check(ws["Alpha"]["visible"] and ws["Beta"]["visible"], "back on desktop 1")

        current = "window menu: move to desktop 2"
        a = c.windows()["Alpha"]
        mx, my = title_point(a)
        c.click(mx, my, "right")
        check(c.state()["menu"], "right-click on the title bar opens the window menu")
        c.shot("10-menu")
        item = 6  # Minimize, Maximize, Fullscreen, Keep Above, All Desktops, Desktop 1, Desktop 2
        c.click(mx + 60, my + 6 + item * 32 + 15)
        c.wait(lambda ws: ws["Alpha"]["desktop"] == 1, what="Alpha on desktop 2")
        check(not c.windows()["Alpha"]["visible"], "Alpha left the current desktop")
        check(not c.state()["menu"], "menu closed after choosing")
        c.cmd("chord Ctrl+F2")
        check(c.windows()["Alpha"]["visible"], "Alpha shows on desktop 2")
        c.cmd("chord Ctrl+Super+Shift+Left")
        c.wait(lambda ws: ws["Alpha"]["desktop"] == 0, what="Alpha sent back to desktop 1")
        check(c.state()["desktop"] == 0, "followed the window to desktop 1")

        current = "minimize button and Alt+Tab"
        b = c.windows()["Beta"]
        c.click(*title_point(b))
        bx = b["x"] + b["w"] - 74
        c.click(bx, b["y"] - TITLE_H // 2)
        c.wait(lambda ws: ws["Beta"]["minimized"], what="Beta minimized")
        check(c.windows()["Alpha"]["focused"], "focus moved to Alpha")
        c.cmd("key Alt down")
        c.cmd("key Tab down")
        c.cmd("key Tab up")
        c.cmd("key Alt up")
        c.wait(lambda ws: not ws["Beta"]["minimized"] and ws["Beta"]["focused"], what="Alt+Tab restores Beta")

        current = "close button and Alt+F4"
        a = c.windows()["Alpha"]
        c.click(*title_point(a))
        a = c.windows()["Alpha"]
        c.click(a["x"] + a["w"] - 18, a["y"] - TITLE_H // 2)
        c.wait(lambda ws: "Alpha" not in ws, what="Alpha closed")
        c.wait(lambda ws: ws["Beta"]["focused"], what="Beta focused")
        c.cmd("chord Alt+F4")
        c.wait(lambda ws: not ws, what="all windows closed")
        img = c.shot("11-empty")
        check(not near(px(img, OUT_W // 2, OUT_H // 2), MAGENTA) and not near(px(img, OUT_W // 2, OUT_H // 2), ORANGE),
              "no window left on screen")
        c.cmd("quit")
    except Exception as e:  # report and fall through to cleanup
        failures.append(f"{current}: exception {e!r}")
        print(f"  FAIL {current}: {e!r}", file=sys.stderr)
    finally:
        try:
            comp.wait(timeout=10)
        except subprocess.TimeoutExpired:
            comp.kill()
            comp.wait()
            failures.append("compositor did not exit on quit")
        log.close()
        text = Path(f"{tmp}/compositor.log").read_text()
        if "ERROR: AddressSanitizer" in text or "runtime error:" in text:
            failures.append("sanitizer report in the compositor log")
            print(text[-4000:], file=sys.stderr)
        check(comp.returncode == 0, f"compositor exit status {comp.returncode}")
    print(f"[TEST] integration.compositor {'FAIL' if failures else 'PASS'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
