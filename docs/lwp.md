# Lumen Window Protocol (LWP) — specification

How apps put windows on screen (PLAN.md §5.1). The compositor (`lumen-compositor`, S2) is the server;
apps are clients through `liblwp` and, for LVGL apps, `libui`. Unix domain stream socket; fds travel
with SCM_RIGHTS.

Status: **version 1**, implemented in S1 (`shared/lib/liblwp`, `shared/lib/libui`). Shell-only extensions
(layers, thumbnails, capture, outputs) arrive with the compositor in S2/S2b and get their own opcodes.

## 1. Socket

`$XDG_RUNTIME_DIR/lumen/compositor.sock`, or `LUMEN_DISPLAY` if set. The compositor checks the peer uid
(`SO_PEERCRED`): only the session's user (and root) may connect.

## 2. Framing

Every message: an 8-byte header, then a payload.

| Offset | Size | Field |
|---|---|---|
| 0 | 2 | opcode |
| 2 | 1 | number of fds sent with this message (0 or 1) |
| 3 | 1 | reserved, 0 |
| 4 | 4 | payload length (max 64 KiB) |

The payload is the opcode's fields in order, all little-endian: `u` = u32, `i` = i32,
`s` = string (u32 length + UTF-8 bytes, max 4096, no NUL), `r` = rectangle list (u32 count, max 256,
then count × {i32 x, i32 y, i32 w, i32 h}). A message carries at most one string and one rectangle list.
Unknown opcodes, wrong lengths, trailing bytes, or a missing/extra fd are protocol errors: the peer
disconnects.

## 3. Buffers

Clients allocate pixel buffers: a `memfd` **sealed** against shrinking (`F_SEAL_SHRINK`, plus `F_SEAL_SEAL`),
so the compositor can map it without risk of SIGBUS. Format 1 = ARGB8888 (straight alpha, `0xAARRGGBB`
words in native byte order), the only format in v1. `stride ≥ width × 4`, `size ≥ stride × height`,
dimensions 1–16384.

A buffer is attached once (`CREATE_BUFFER`), then committed any number of times. After a commit the
compositor reads the buffer and sends `BUFFER_RELEASE`; the client must not draw into a buffer between
committing it and getting it back. Clients keep two buffers per window and alternate.

## 4. Messages

Client → compositor:

| Op | Name | Fields | Notes |
|---|---|---|---|
| 1 | HELLO | `u` version, `s` app_id | First message. app_id like `lumen.Files` |
| 2 | CREATE_WINDOW | `u` window, `u` width, `u` height, `u` role, `u` parent, `i` x, `i` y, `s` title | Client picks window ids (non-zero). Roles: 1 normal, 2 dialog, 3 popup (x/y relative to parent) |
| 3 | DESTROY_WINDOW | `u` window | |
| 4 | SET_TITLE | `u` window, `s` title | |
| 5 | SET_SIZE_LIMITS | `u` window, `u` min_w, `u` min_h, `u` max_w, `u` max_h | 0 = no limit |
| 6 | CREATE_BUFFER | `u` buffer, `u` width, `u` height, `u` stride, `u` format, fd | Client picks buffer ids |
| 7 | DESTROY_BUFFER | `u` buffer | |
| 8 | COMMIT | `u` window, `u` buffer, `r` damage | Buffer size must match the size of the most recently **acknowledged** CONFIGURE (frames already in flight when a new CONFIGURE was sent stay valid until the client acks it) |
| 9 | ACK_CONFIGURE | `u` window, `u` serial | |
| 10 | REQUEST | `u` window, `u` action, `u` arg | Actions: 1 move (interactive, from the current pointer press), 2 resize (arg = edges bitmask L1 T2 R4 B8), 3 minimize, 4 maximize, 5 unmaximize, 6 fullscreen, 7 unfullscreen, 8 activate |
| 11 | SET_CURSOR | `u` window, `u` shape | 0 default, 1 text, 2 pointer (hand), 3 wait, 4 crosshair, 5 move, 6–13 resize n/s/e/w/ne/nw/se/sw, 14 not-allowed, 15 hidden |
| 12 | PONG | `u` serial | |
| 13 | SET_APP_STATE | `u` window, `u` flags | 1 = needs attention, 2 = modal |

Compositor → client:

| Op | Name | Fields | Notes |
|---|---|---|---|
| 100 | WELCOME | `u` version, `u` scale ×1000, `s` session | Reply to HELLO |
| 101 | CONFIGURE | `u` window, `u` serial, `u` width, `u` height, `u` states, `u` scale ×1000 | States: 1 activated, 2 maximized, 4 fullscreen, 8 resizing, 16–128 tiled left/top/right/bottom, 256 minimized. Width/height 0 = client picks. Client answers ACK_CONFIGURE, then commits a buffer of that size |
| 102 | CLOSE_REQUEST | `u` window | The user asked to close; the client decides |
| 103 | BUFFER_RELEASE | `u` buffer | The compositor no longer reads it |
| 104 | FRAME_DONE | `u` window, `u` time_ms | The last commit is on screen: a good moment to draw the next frame |
| 105 | POINTER_ENTER | `u` window, `i` x, `i` y | Coordinates in 24.8 fixed point, window-local |
| 106 | POINTER_LEAVE | `u` window | |
| 107 | POINTER_MOTION | `u` window, `u` time_ms, `i` x, `i` y | |
| 108 | POINTER_BUTTON | `u` window, `u` time_ms, `u` button, `u` pressed | Linux evdev codes: 0x110 left, 0x111 right, 0x112 middle |
| 109 | POINTER_AXIS | `u` window, `u` time_ms, `i` dx, `i` dy, `u` source | 24.8 fixed, in "lines × 10" for wheels (source 1) or pixels for touchpads (source 2) |
| 110 | KEY | `u` window, `u` time_ms, `u` keycode, `u` keysym, `u` modifiers, `u` state, `s` text | keycode: evdev; keysym: `lumen/keys.h`; state 0 released, 1 pressed, 2 repeat; text = UTF-8 produced (may be empty) |
| 111 | FOCUS | `u` window, `u` focused | |
| 112 | PING | `u` serial | Answer with PONG within 5 s or the window is marked "not responding" |
| 113 | ERROR | `u` code, `s` message | Sent before the compositor disconnects a misbehaving client |
| 114 | TOUCH | `u` window, `u` time_ms, `u` id, `u` kind, `i` x, `i` y | kind 0 down, 1 motion, 2 up, 3 cancel |

Modifiers: 1 Shift, 2 Ctrl, 4 Alt, 8 Super, 16 CapsLock, 32 NumLock, 64 AltGr.

## 5. Window lifecycle

1. `CREATE_WINDOW` (with the size the client wants), then `CREATE_BUFFER` ×2.
2. Compositor sends `CONFIGURE` (size it decided, states, scale).
3. Client `ACK_CONFIGURE`s, draws at that size, `COMMIT`s with damage.
4. On each later `CONFIGURE` with a new size, the client makes new buffers, acks, and commits at the new size.
5. `CLOSE_REQUEST` → the client usually `DESTROY_WINDOW`s (or shows "unsaved changes").

## 6. Limits

64 windows, 128 buffers and 512 MiB of buffer memory per client; 64 KiB per message; 256 damage rects per
commit (more → the compositor treats the whole window as damaged).
