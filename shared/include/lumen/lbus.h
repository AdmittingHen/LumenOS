/* SPDX-License-Identifier: MIT
 * liblbus — Lumen Bus client library. Wire format and semantics: docs/lbus.md.
 *
 * Threading: a connection is used from one thread at a time. Integrate with an event loop by
 * polling lbus_conn_fd() for POLLIN and calling lbus_dispatch().
 */
#ifndef LUMEN_LBUS_H
#define LUMEN_LBUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------------------------ */
/* Values                                                                                      */
/* ------------------------------------------------------------------------------------------ */

typedef enum lbus_type {
    LBUS_NIL = 'n',
    LBUS_BOOL = 'b',
    LBUS_INT = 'i',
    LBUS_UINT = 'u',
    LBUS_DOUBLE = 'd',
    LBUS_STRING = 's',
    LBUS_BYTES = 'y',
    LBUS_ARRAY = 'a',
    LBUS_MAP = 'm',
    LBUS_FD = 'h',
} lbus_type;

typedef struct lbus_val lbus_val;
struct lbus_val {
    lbus_type type;
    union {
        bool b;
        int64_t i;
        uint64_t u;
        double d;
        struct { char *ptr; uint32_t len; } str;      /* NUL-terminated; len excludes NUL */
        struct { uint8_t *ptr; uint32_t len; } bytes;
        struct { lbus_val **items; uint32_t count, cap; } arr;
        struct { char **keys; lbus_val **vals; uint32_t count, cap; } map;
        int fd;                                       /* owned: closed by lbus_val_free */
    };
};

#define LBUS_MAX_DEPTH      32
#define LBUS_MAX_MSG        (16u * 1024 * 1024)
#define LBUS_MAX_FDS        16
#define LBUS_MAX_ELEMENTS   1000000u   /* per array */
#define LBUS_MAX_MAP        4096u      /* per map (keys are checked for uniqueness) */

/* Constructors return NULL only on allocation failure. */
lbus_val *lbus_nil(void);
lbus_val *lbus_bool(bool v);
lbus_val *lbus_int(int64_t v);
lbus_val *lbus_uint(uint64_t v);
lbus_val *lbus_double(double v);
lbus_val *lbus_string(const char *s);                 /* NULL s -> "" */
lbus_val *lbus_string_n(const char *s, size_t n);
lbus_val *lbus_bytes(const void *p, size_t n);
lbus_val *lbus_array(void);
lbus_val *lbus_map(void);
lbus_val *lbus_fd(int fd);                            /* takes ownership of fd */

/* Containers take ownership of the added value (also on failure, when it is freed). 0 or -errno. */
int lbus_array_append(lbus_val *arr, lbus_val *item);
int lbus_map_set(lbus_val *map, const char *key, lbus_val *val);   /* replaces an existing key */
lbus_val *lbus_map_get(const lbus_val *map, const char *key);      /* borrowed, or NULL */
lbus_val *lbus_array_get(const lbus_val *arr, uint32_t index);     /* borrowed, or NULL */

void lbus_val_free(lbus_val *v);
lbus_val *lbus_val_dup(const lbus_val *v);            /* deep copy; fds are dup()ed */
bool lbus_val_equal(const lbus_val *a, const lbus_val *b);          /* fds compare by number */

/* Typed accessors: return the default when v is NULL or of another type. */
const char *lbus_val_str(const lbus_val *v, const char *dflt);
int64_t lbus_val_int(const lbus_val *v, int64_t dflt);              /* accepts int and uint */
uint64_t lbus_val_uint(const lbus_val *v, uint64_t dflt);           /* accepts uint and int >= 0 */
bool lbus_val_bool(const lbus_val *v, bool dflt);
double lbus_val_double(const lbus_val *v, double dflt);

/* Build an argument array from a signature: b=int(bool) i=int64_t u=uint64_t d=double
 * s=const char* y=(const void*, size_t) h=int(fd, ownership taken) n=nothing
 * v/a/m=lbus_val* (ownership taken). Returns NULL on error. Example: lbus_pack("su", "x", (uint64_t)5) */
lbus_val *lbus_pack(const char *sig, ...);
/* Unpack an argument array: s -> const char** (borrowed), i -> int64_t*, u -> uint64_t*, b -> bool*,
 * d -> double*, y -> (const uint8_t**, uint32_t*), h -> int* (borrowed), v/a/m -> lbus_val** (borrowed).
 * Fails with -EINVAL unless the array matches the signature exactly. */
int lbus_unpack(const lbus_val *args, const char *sig, ...);
/* True if args (an array) matches sig (tags, 'v' = any). */
bool lbus_sig_match(const lbus_val *args, const char *sig);

/* Binary codec (docs/lbus.md §2). Encoding appends fds to fds[] (up to LBUS_MAX_FDS; the fds stay
 * owned by the value). Decoding takes ownership of the fds it references and marks them used. */
typedef struct lbus_buf {
    uint8_t *data;
    size_t len, cap;
} lbus_buf;
void lbus_buf_free(lbus_buf *b);
int lbus_encode(const lbus_val *v, lbus_buf *out, int *fds, int *nfds);
int lbus_decode(const uint8_t *data, size_t len, size_t *consumed, int *fds, int nfds, bool *fd_used,
                lbus_val **out);

/* Text form (docs/lbus.md §2). Printing returns a malloc'd string. Parsing never creates fds. */
char *lbus_val_to_text(const lbus_val *v);
int lbus_val_from_text(const char *text, lbus_val **out, const char **err_pos);

/* Name validation */
bool lbus_valid_well_known_name(const char *s);
bool lbus_valid_unique_name(const char *s);
bool lbus_valid_bus_name(const char *s);             /* either */
bool lbus_valid_path(const char *s);
bool lbus_valid_interface(const char *s);
bool lbus_valid_member(const char *s);

/* ------------------------------------------------------------------------------------------ */
/* Messages                                                                                    */
/* ------------------------------------------------------------------------------------------ */

enum lbus_msg_type { LBUS_MSG_CALL = 1, LBUS_MSG_REPLY = 2, LBUS_MSG_ERROR = 3, LBUS_MSG_SIGNAL = 4 };
enum { LBUS_FLAG_NO_REPLY = 0x1, LBUS_FLAG_NO_AUTO_START = 0x2 };

typedef struct lbus_msg {
    uint8_t type;
    uint8_t flags;
    uint32_t serial;
    uint32_t reply_serial;
    char *dest, *path, *iface, *member, *error, *sender;   /* malloc'd or NULL */
    uint64_t uid;                                          /* set by the daemon; UINT64_MAX if unknown */
    lbus_val *body;                                        /* always an array */
} lbus_msg;

#define LBUS_HEADER_SIZE 24

lbus_msg *lbus_msg_new(uint8_t type);
void lbus_msg_free(lbus_msg *m);
int lbus_msg_set(char **field, const char *value);         /* strdup helper */
/* Serialise (header + payload) into out; fds collected into fds/nfds. */
int lbus_msg_encode(const lbus_msg *m, lbus_buf *out, int *fds, int *nfds);
/* Parse the fixed header: returns payload length and number of fds, or -EBADMSG. */
int lbus_msg_peek_header(const uint8_t hdr[LBUS_HEADER_SIZE], uint32_t *payload_len, int *nfds);
/* Decode a complete message (header + payload). Takes ownership of fds[0..nfds). */
int lbus_msg_decode(const uint8_t *data, size_t len, int *fds, int nfds, lbus_msg **out);
/* Validate required fields and names for the message type (docs/lbus.md §3). */
int lbus_msg_validate(const lbus_msg *m);
const char *lbus_msg_body_str(const lbus_msg *m, uint32_t index);  /* convenience, NULL if absent */

/* ------------------------------------------------------------------------------------------ */
/* Connections                                                                                 */
/* ------------------------------------------------------------------------------------------ */

typedef struct lbus_conn lbus_conn;

#define LBUS_BUS_NAME      "lumen.Bus"
#define LBUS_BUS_PATH      "/lumen/Bus"
#define LBUS_BUS_IFACE     "lumen.Bus"

/* Standard error names */
#define LBUS_ERR_FAILED             "lumen.Error.Failed"
#define LBUS_ERR_SERVICE_UNKNOWN    "lumen.Error.ServiceUnknown"
#define LBUS_ERR_NAME_HAS_NO_OWNER  "lumen.Error.NameHasNoOwner"
#define LBUS_ERR_UNKNOWN_OBJECT     "lumen.Error.UnknownObject"
#define LBUS_ERR_UNKNOWN_INTERFACE  "lumen.Error.UnknownInterface"
#define LBUS_ERR_UNKNOWN_METHOD     "lumen.Error.UnknownMethod"
#define LBUS_ERR_UNKNOWN_PROPERTY   "lumen.Error.UnknownProperty"
#define LBUS_ERR_PROPERTY_READ_ONLY "lumen.Error.PropertyReadOnly"
#define LBUS_ERR_INVALID_ARGS       "lumen.Error.InvalidArgs"
#define LBUS_ERR_ACCESS_DENIED      "lumen.Error.AccessDenied"
#define LBUS_ERR_NO_REPLY           "lumen.Error.NoReply"
#define LBUS_ERR_LIMITS_EXCEEDED    "lumen.Error.LimitsExceeded"
#define LBUS_ERR_ACTIVATION_FAILED  "lumen.Error.ActivationFailed"
#define LBUS_ERR_DISCONNECTED       "lumen.Error.Disconnected"

/* RequestName flags and results */
enum { LBUS_NAME_ALLOW_REPLACEMENT = 1, LBUS_NAME_REPLACE_EXISTING = 2, LBUS_NAME_DO_NOT_QUEUE = 4 };
enum { LBUS_NAME_PRIMARY_OWNER = 1, LBUS_NAME_IN_QUEUE = 2, LBUS_NAME_EXISTS = 3, LBUS_NAME_ALREADY_OWNER = 4 };

/* Open a connection and perform Hello. NULL + errno on failure. */
lbus_conn *lbus_open(const char *socket_path);
lbus_conn *lbus_open_session(void);
lbus_conn *lbus_open_system(void);
lbus_conn *lbus_open_starter(void);                  /* LUMEN_BUS_ADDRESS (activated services) */
void lbus_close(lbus_conn *c);

int lbus_conn_fd(const lbus_conn *c);
const char *lbus_unique_name(const lbus_conn *c);
bool lbus_connected(const lbus_conn *c);

/* Read whatever is available and run callbacks. Returns number of messages handled, or -errno
 * (-ECONNRESET when the bus went away). With timeout_ms >= 0, waits that long for data first. */
int lbus_dispatch(lbus_conn *c, int timeout_ms);

/* Reply/error result of a call. Exactly one of reply/error is set on success. */
typedef struct lbus_result {
    lbus_msg *msg;         /* the REPLY or ERROR message (owned by the result) */
    const char *error;     /* error name, or NULL on success */
    const char *message;   /* error text ("" if none) */
    lbus_val *body;        /* reply body array (borrowed from msg) */
} lbus_result;
void lbus_result_free(lbus_result *r);

/* Synchronous call. args is an array (ownership taken; NULL = no arguments). Messages that arrive
 * while waiting are queued and handled by the next lbus_dispatch(). Returns 0 when a REPLY or ERROR
 * was received (inspect r->error), or -errno for local failures (-ETIMEDOUT, -ECONNRESET). */
int lbus_call(lbus_conn *c, const char *dest, const char *path, const char *iface, const char *member,
              lbus_val *args, int timeout_ms, lbus_result *r);

typedef void (*lbus_reply_cb)(lbus_conn *c, const lbus_result *r, void *userdata);
/* Asynchronous call; cb runs from lbus_dispatch (or with error NoReply after timeout_ms). */
int lbus_call_async(lbus_conn *c, const char *dest, const char *path, const char *iface,
                    const char *member, lbus_val *args, int timeout_ms, lbus_reply_cb cb, void *userdata);
/* Fire-and-forget call (NO_REPLY flag). */
int lbus_call_noreply(lbus_conn *c, const char *dest, const char *path, const char *iface,
                      const char *member, lbus_val *args);

/* Emit a signal (broadcast; dest NULL) from path. args ownership taken. */
int lbus_emit(lbus_conn *c, const char *dest, const char *path, const char *iface, const char *member,
              lbus_val *args);

/* Subscribe to messages matching rule (a map, see docs/lbus.md §4; ownership taken). The daemon's
 * AddMatch is called synchronously. Returns a positive subscription id or -errno. */
typedef void (*lbus_signal_cb)(lbus_conn *c, const lbus_msg *m, void *userdata);
int lbus_subscribe(lbus_conn *c, lbus_val *rule, lbus_signal_cb cb, void *userdata);
int lbus_unsubscribe(lbus_conn *c, int id);
/* Convenience: subscribe by sender/path/iface/member (NULL = any). */
int lbus_subscribe_signal(lbus_conn *c, const char *sender, const char *path, const char *iface,
                          const char *member, lbus_signal_cb cb, void *userdata);

/* Raw mode (for monitors and debugging tools): every incoming message goes to cb instead of the normal
 * dispatch (no method handling, no automatic error replies). Pass NULL to return to normal mode. */
typedef void (*lbus_raw_cb)(lbus_conn *c, const lbus_msg *m, void *userdata);
void lbus_set_raw_handler(lbus_conn *c, lbus_raw_cb cb, void *userdata);

/* Daemon helpers */
int lbus_request_name(lbus_conn *c, const char *name, uint32_t flags);  /* result code or -errno */
int lbus_release_name(lbus_conn *c, const char *name);

/* ------------------------------------------------------------------------------------------ */
/* Exporting objects                                                                           */
/* ------------------------------------------------------------------------------------------ */

typedef struct lbus_call_ctx lbus_call_ctx;   /* an incoming call awaiting its reply */

/* Method handler: reply now with lbus_reply()/lbus_reply_error(), or keep ctx and reply later.
 * args is borrowed for the duration of the handler. */
typedef void (*lbus_method_fn)(lbus_call_ctx *ctx, const lbus_val *args, void *userdata);
typedef lbus_val *(*lbus_prop_get_fn)(void *userdata);                 /* new value, or NULL */
typedef int (*lbus_prop_set_fn)(const lbus_val *value, void *userdata); /* 0 or -errno */

typedef struct lbus_method_desc {
    const char *name;
    const char *in_sig;
    const char *out_sig;
    lbus_method_fn fn;
} lbus_method_desc;

typedef struct lbus_signal_desc {
    const char *name;
    const char *sig;
} lbus_signal_desc;

typedef struct lbus_prop_desc {
    const char *name;
    const char *sig;           /* one tag */
    lbus_prop_get_fn get;
    lbus_prop_set_fn set;      /* NULL = read-only */
} lbus_prop_desc;

typedef struct lbus_iface_desc {
    const char *name;
    const lbus_method_desc *methods;  /* terminated by {NULL} */
    const lbus_signal_desc *signals;  /* terminated by {NULL}; may be NULL */
    const lbus_prop_desc *props;      /* terminated by {NULL}; may be NULL */
} lbus_iface_desc;

/* Export iface at path. The descriptor must outlive the export. Returns 0 or -errno. */
int lbus_export(lbus_conn *c, const char *path, const lbus_iface_desc *iface, void *userdata);
int lbus_unexport(lbus_conn *c, const char *path, const char *iface);

/* Replies (each consumes ctx). value ownership is taken: an array of results, or NULL for none. */
int lbus_reply(lbus_call_ctx *ctx, lbus_val *results);
int lbus_reply_error(lbus_call_ctx *ctx, const char *error_name, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
const lbus_msg *lbus_ctx_msg(const lbus_call_ctx *ctx);   /* sender, uid, ... */
lbus_conn *lbus_ctx_conn(const lbus_call_ctx *ctx);

/* Emit lumen.Properties.PropertiesChanged for iface at path with the named properties' current values. */
int lbus_properties_changed(lbus_conn *c, const char *path, const char *iface, const char *const *names);

#ifdef __cplusplus
}
#endif
#endif /* LUMEN_LBUS_H */
