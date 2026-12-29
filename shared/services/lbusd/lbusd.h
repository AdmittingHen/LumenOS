/* SPDX-License-Identifier: MIT
 * lbusd — Lumen Bus daemon (docs/lbus.md). Single-threaded poll() loop. */
#ifndef LUMEN_LBUSD_H
#define LUMEN_LBUSD_H
#include "../../lib/liblbus/lbus_internal.h"
#include <sys/types.h>

#define MAX_CONNS            4096
#define MAX_CONNS_PER_UID    256      /* system bus only */
#define MAX_OUT_BYTES        (64u * 1024 * 1024)
#define MAX_MATCHES          512
#define MAX_NAMES_PER_CONN   64
#define MAX_PENDING_PER_CONN 4096
#define MAX_GROUPS           64
#define ACTIVATION_TIMEOUT_MS 25000
#define EXPECTED_REPLY_TTL_MS (5u * 60 * 1000)

typedef struct out_item {
    struct out_item *next;
    lbus_buf data;
    size_t off;
    int fds[LBUS_MAX_FDS];
    int nfds;
} out_item;

typedef struct bconn {
    struct bconn *next;
    int fd;
    uint64_t id;
    char unique[32];
    uid_t uid;
    gid_t gid;
    pid_t pid;
    gid_t groups[MAX_GROUPS];
    int ngroups;
    bool hello, monitor, dead, finalized;
    lbus_inbuf in;
    out_item *out_head, *out_tail;
    size_t out_bytes;
    lbus_val **matches;
    int nmatches;
    int nnames;
    int npending;          /* calls this connection is waiting on */
} bconn;

/* A call forwarded to a connection whose reply we are waiting for (replies are only forwarded
 * when they correspond to one of these, so nobody can forge replies). */
typedef struct expected_reply {
    struct expected_reply *next;
    uint64_t caller_id, callee_id;
    uint32_t serial;
    uint64_t expires_ms;
} expected_reply;

typedef struct name_owner {
    uint64_t conn_id;
    uint32_t flags;
} name_owner;

typedef struct bname {
    struct bname *next;
    char *name;
    name_owner *queue;     /* queue[0] is the primary owner */
    int count, cap;
} bname;

typedef struct service {
    struct service *next;
    char *name, *exec, *user, *file;
} service;

typedef struct queued_call {
    struct queued_call *next;
    lbus_msg *msg;
    uint64_t caller_id;
} queued_call;

typedef struct activation {
    struct activation *next;
    char *name;
    pid_t pid;
    uint64_t deadline_ms;
    queued_call *calls;
} activation;

typedef struct policy_rule {
    struct policy_rule *next;
    char *name;
    uid_t uids[32];
    int nuids;
    gid_t gids[32];
    int ngids;
} policy_rule;

typedef struct bus {
    bool system;
    char *address;
    int listen_fd;
    uid_t owner_uid;
    uint64_t next_conn_id;
    uint32_t next_serial;
    int nconns;
    bconn *conns;
    bname *names;
    expected_reply *expected;
    service *services;
    activation *activations;
    policy_rule *policy;
    char **service_dirs;
    int nservice_dirs;
    char *policy_dir;
    bool verbose;
} bus;

extern bus g_bus;

/* router.c */
bconn *conn_by_id(uint64_t id);
bconn *conn_by_unique(const char *unique);
void conn_accept(int listen_fd);
void conn_read(bconn *c);
void conn_flush(bconn *c);
void conn_kill(bconn *c, const char *why);
void conn_reap_dead(void);
int deliver(bconn *to, const lbus_msg *m);
void route(bconn *from, lbus_msg *m);           /* takes ownership */
void route_queued(lbus_msg *m, uint64_t caller_id); /* re-route a call held during activation */
void send_error(uint64_t to_id, uint32_t reply_serial, const char *name, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));
void send_reply(bconn *to, uint32_t reply_serial, lbus_val *body);
void bus_signal(const char *dest, const char *member, lbus_val *body);  /* from lumen.Bus */
void expire_expected(void);
void log_msg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* names.c */
const char *name_owner_unique(const char *name);   /* unique name of the owner, or NULL */
bconn *resolve_dest(const char *dest);
void names_drop_conn(bconn *c);
void bus_method(bconn *c, lbus_msg *m);             /* takes ownership */
bool rule_matches(const lbus_val *rule, const lbus_msg *m, const bconn *from);

/* activation.c */
void services_load(void);
const service *service_find(const char *name);
bool activation_start(const char *name, lbus_msg *m, uint64_t caller_id);  /* queues m on success */
void activation_name_acquired(const char *name);
void activation_reap_children(void);
void activation_check_timeouts(void);
int activation_next_deadline_ms(void);
void policy_load(void);
bool policy_may_own(const bconn *c, const char *name);
#endif
