/* SPDX-License-Identifier: MIT
 * liblwp — Lumen Window Protocol codec, connections and shared-memory buffers (docs/lwp.md). */
#ifndef LUMEN_LWP_H
#define LUMEN_LWP_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LWP_VERSION        1
#define LWP_HEADER_SIZE    8
#define LWP_MAX_PAYLOAD    65536u
#define LWP_MAX_STRING     4096u
#define LWP_MAX_RECTS      256u
#define LWP_MAX_DIM        16384u
#define LWP_FORMAT_ARGB8888 1u

enum lwp_op {
    /* client -> compositor */
    LWP_HELLO = 1, LWP_CREATE_WINDOW = 2, LWP_DESTROY_WINDOW = 3, LWP_SET_TITLE = 4,
    LWP_SET_SIZE_LIMITS = 5, LWP_CREATE_BUFFER = 6, LWP_DESTROY_BUFFER = 7, LWP_COMMIT = 8,
    LWP_ACK_CONFIGURE = 9, LWP_REQUEST = 10, LWP_SET_CURSOR = 11, LWP_PONG = 12, LWP_SET_APP_STATE = 13,
    /* compositor -> client */
    LWP_WELCOME = 100, LWP_CONFIGURE = 101, LWP_CLOSE_REQUEST = 102, LWP_BUFFER_RELEASE = 103,
    LWP_FRAME_DONE = 104, LWP_POINTER_ENTER = 105, LWP_POINTER_LEAVE = 106, LWP_POINTER_MOTION = 107,
    LWP_POINTER_BUTTON = 108, LWP_POINTER_AXIS = 109, LWP_KEY = 110, LWP_FOCUS = 111, LWP_PING = 112,
    LWP_ERROR = 113, LWP_TOUCH = 114,
};

enum lwp_role { LWP_ROLE_NORMAL = 1, LWP_ROLE_DIALOG = 2, LWP_ROLE_POPUP = 3 };
enum lwp_state {
    LWP_STATE_ACTIVATED = 1, LWP_STATE_MAXIMIZED = 2, LWP_STATE_FULLSCREEN = 4, LWP_STATE_RESIZING = 8,
    LWP_STATE_TILED_LEFT = 16, LWP_STATE_TILED_TOP = 32, LWP_STATE_TILED_RIGHT = 64, LWP_STATE_TILED_BOTTOM = 128,
    LWP_STATE_MINIMIZED = 256,
};
enum lwp_action {
    LWP_ACTION_MOVE = 1, LWP_ACTION_RESIZE = 2, LWP_ACTION_MINIMIZE = 3, LWP_ACTION_MAXIMIZE = 4,
    LWP_ACTION_UNMAXIMIZE = 5, LWP_ACTION_FULLSCREEN = 6, LWP_ACTION_UNFULLSCREEN = 7, LWP_ACTION_ACTIVATE = 8,
};
enum lwp_edge { LWP_EDGE_LEFT = 1, LWP_EDGE_TOP = 2, LWP_EDGE_RIGHT = 4, LWP_EDGE_BOTTOM = 8 };
enum lwp_mod {
    LWP_MOD_SHIFT = 1, LWP_MOD_CTRL = 2, LWP_MOD_ALT = 4, LWP_MOD_SUPER = 8, LWP_MOD_CAPS = 16,
    LWP_MOD_NUM = 32, LWP_MOD_ALTGR = 64,
};
enum lwp_key_state { LWP_KEY_RELEASED = 0, LWP_KEY_PRESSED = 1, LWP_KEY_REPEAT = 2 };
enum lwp_button { LWP_BTN_LEFT = 0x110, LWP_BTN_RIGHT = 0x111, LWP_BTN_MIDDLE = 0x112 };
enum lwp_axis_source { LWP_AXIS_WHEEL = 1, LWP_AXIS_FINGER = 2 };

/* 24.8 fixed point */
static inline int32_t lwp_fixed_from_int(int32_t v) { return v * 256; }
static inline int32_t lwp_fixed_to_int(int32_t f) { return f >= 0 ? f / 256 : -((-f + 255) / 256); }

typedef struct lwp_rect {
    int32_t x, y, w, h;
} lwp_rect;

/* A decoded or to-be-encoded message. Numeric fields (u and i) are stored in num[] in schema order;
 * cast i fields with (int32_t). At most one string, one rectangle list and one fd. */
typedef struct lwp_msg {
    uint16_t op;
    uint32_t num[8];
    char *str;          /* malloc'd, or NULL (encoded as "") */
    lwp_rect *rects;    /* malloc'd, or NULL */
    uint32_t nrects;
    int fd;             /* -1 if none */
} lwp_msg;

/* Schema of an opcode: a string of 'u', 'i', 's', 'r', 'h' (fd). NULL for unknown opcodes. */
const char *lwp_schema(uint16_t op);
const char *lwp_op_name(uint16_t op);

void lwp_msg_init(lwp_msg *m, uint16_t op);
void lwp_msg_free(lwp_msg *m);   /* frees str and rects and closes fd */
/* Build a message from varargs in schema order: u -> uint32_t, i -> int32_t, s -> const char*,
 * r -> (const lwp_rect*, uint32_t count), h -> int (fd, ownership taken). 0 or -errno. */
int lwp_msg_build(lwp_msg *m, unsigned op, ...);

typedef struct lwp_buf {
    uint8_t *data;
    size_t len, cap;
} lwp_buf;
void lwp_buf_free(lwp_buf *b);

/* Encode appends header + payload to out. The fd (if any) is not touched. */
int lwp_encode(const lwp_msg *m, lwp_buf *out);
/* Peek a header: payload length and fd count, or -EPROTO. */
int lwp_peek_header(const uint8_t hdr[LWP_HEADER_SIZE], uint16_t *op, uint32_t *payload_len, int *nfds);
/* Decode one complete message (header + payload); fd is the received fd or -1 (ownership taken). */
int lwp_decode(const uint8_t *data, size_t len, int fd, lwp_msg *out);

/* ---- Connections (non-blocking; writes queue when the socket is full) ---- */
typedef struct lwp_conn lwp_conn;
lwp_conn *lwp_conn_new(int fd);                    /* takes ownership of a connected socket */
lwp_conn *lwp_connect(const char *path);           /* NULL = LUMEN_DISPLAY or the default path */
void lwp_conn_free(lwp_conn *c);
int lwp_conn_fd(const lwp_conn *c);
/* Queue m for sending (its fd, if any, is duplicated; m is not consumed). 0 or -errno. */
int lwp_conn_send(lwp_conn *c, const lwp_msg *m);
int lwp_conn_flush(lwp_conn *c);                   /* 0 = all sent, 1 = more pending, -errno */
bool lwp_conn_wants_write(const lwp_conn *c);
/* Read what is available: 0 progress, -EAGAIN nothing, -ECONNRESET closed, -EPROTO bad data. */
int lwp_conn_read(lwp_conn *c);
/* Take one buffered message: 1 got one, 0 none yet, -EPROTO protocol violation. */
int lwp_conn_next(lwp_conn *c, lwp_msg *out);
/* Peer credentials of the socket (server side). */
int lwp_conn_peer(const lwp_conn *c, uint32_t *uid, uint32_t *pid);
/* Default socket path ($LUMEN_DISPLAY or $XDG_RUNTIME_DIR/lumen/compositor.sock) into buf. */
int lwp_default_path(char *buf, size_t size);

/* ---- Shared-memory pixel buffers ---- */
/* Create a sealed memfd of size bytes (F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL). Returns fd or -errno. */
int lwp_shm_create(size_t size);
/* Check that fd is a sealed memfd at least min_size long (server side). 0 or -errno. */
int lwp_shm_check(int fd, size_t min_size);

#ifdef __cplusplus
}
#endif
#endif
