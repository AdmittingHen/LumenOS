# lumen-compositor

The display server and window manager (PLAN.md §5.1, §7.0.2). Status: **S2 part 1** — compositing,
decorations, window management. Effects, Overview, the switcher UI, window rules and the tiling editor are
S2b.

## Structure (`shared/services/compositor/`)

| File | Responsibility |
|---|---|
| `main.c` | arguments, sockets, the poll loop, PAL event dispatch, `--exec` |
| `output.c` | one LVGL display per PAL output, rendering straight into its framebuffer |
| `client.c` | LWP clients: peer-uid check, protocol handling, buffers (sealed memfds), pings |
| `window.c` | window scene objects (frame, title bar, buttons, content image), commits, configure/ack |
| `wm.c` | policy: focus, stacking, placement, maximize/tile/minimize/fullscreen, desktops, shortcuts, Alt+Tab |
| `input.c` | hit testing, pointer routing with implicit grabs, move with edge snapping, resize, keyboard |
| `menu.c` | the window menu |
| `cursor.c` | the software cursor (procedural shapes until cursor themes arrive in S9) |
| `control.c` | the test control socket |

Backends: `shared/pal/headless` (tests) and `shared/pal/host-sdl` (developer machine). Keyboard layouts live
in `shared/lib/libkeymap`: backends report evdev keycodes; the compositor turns them into keysyms and text.

## How a frame reaches the screen

The scene is LVGL. Each window is a frame object (decoration) containing an `lv_image` whose source is the
compositor's own copy of the client's content (`lv_draw_buf_t`). On `COMMIT` the damaged rectangles are
copied from the client's shared buffer into that copy, the buffer is released right away, and the image area
is invalidated. LVGL then redraws only what changed into the output framebuffer, and `pal_present()` shows it.

**Resizes** apply when the first frame at the new size arrives, not when the client acknowledges the
configure. Until then the old content stays on screen, so a resize never flashes an empty frame.

## Input

The compositor routes input itself. LVGL input devices exist only for the compositor's own widgets
(decoration buttons, the window menu), and get a forced read on press/release so short clicks are never lost.

| Where | Left button | Right | Middle |
|---|---|---|---|
| Content | sent to the app (implicit grab until all buttons are up) | app | app |
| Title bar | drag to move (4 px threshold), double-click to maximize/restore | window menu | lower |
| Border (6 px outside, 3 px inside) | resize from that edge/corner | | |
| Anywhere with Alt held | move | resize from the nearest corner | |

Dragging to the left/right edge snaps to a half, to a corner snaps to a quarter, to the top maximizes (a
preview shows where it will go). Dragging a tiled or maximized window restores its floating size under the
pointer.

## Shortcuts (Plasma defaults)

| Keys | Action |
|---|---|
| Alt+Tab / Alt+Shift+Tab | cycle windows in most-recently-used order (minimized included) |
| Alt+F4 | close | 
| Alt+F3 | window menu |
| Alt+F10 | maximize/restore |
| Super+Left/Right/Up/Down | quick tile; combine for quarters (Left then Up = top-left); Super+Up when floating maximizes, Super+Down restores or minimizes |
| Ctrl+F1…F4 | switch desktop |
| Ctrl+Super+Left/Right | previous/next desktop |
| Ctrl+Super+Shift+Left/Right | take the window to the previous/next desktop |

## Running it

```sh
make compositor
build/host/bin/lumen-compositor --exec build/tests/integration/lwp_demo_app     # SDL window
build/host/bin/lumen-compositor-headless --pal outputs=1280x800 --control /tmp/ctl.sock
```

`--pal outputs=1280x800,1920x1080@1500` creates two outputs side by side (the second at 150% scale).

## Control socket (tests only)

Enabled with `--control PATH`. One command per line, one answer per line (`ok`, `error …` or JSON):
`outputs`, `windows`, `state`, `pointer X Y`, `button left|right|middle down|up`, `scroll DX DY`,
`key NAME down|up`, `chord Mod+Key`, `type TEXT`, `sync`, `screenshot PATH [OUTPUT]`, `quit`.
`tests/integration/test_compositor.py` is the reference user.

## Known limits (S2 part 1)

- A window lives on one output (the one under its centre); it is not drawn across two outputs.
- HiDPI: the output scale is sent to clients, but neither decorations nor libui render scaled yet (S3).
- No work-area reservation yet: panels arrive with the shell (S4).
