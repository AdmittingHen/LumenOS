/* SPDX-License-Identifier: MIT
 * liblbus connection internals (shared by conn.c and object.c). */
#ifndef LUMEN_LBUS_CONN_INTERNAL_H
#define LUMEN_LBUS_CONN_INTERNAL_H
#include "lbus_internal.h"

typedef struct pending_call {
    struct pending_call *next;
    uint32_t serial;
    uint64_t deadline_ms;
    lbus_reply_cb cb;
    void *userdata;
} pending_call;

typedef struct subscription {
    struct subscription *next;
    int id;
    lbus_val *rule;            /* as sent to the daemon */
    char *sender_wk;           /* well-known sender in the rule, resolved below */
    char *sender_owner;        /* current unique owner of sender_wk ("" = none) */
    lbus_signal_cb cb;
    void *userdata;
} subscription;

typedef struct export_entry {
    struct export_entry *next;
    char *path;
    const lbus_iface_desc *iface;
    void *userdata;
} export_entry;

typedef struct msg_queue_item {
    struct msg_queue_item *next;
    lbus_msg *msg;
} msg_queue_item;

struct lbus_conn {
    int fd;
    bool closed;
    char *unique;
    uint32_t next_serial;
    lbus_inbuf in;
    msg_queue_item *queue_head, *queue_tail;   /* received while a sync call waited */
    pending_call *pending;
    subscription *subs;
    int next_sub_id;
    export_entry *exports;
    lbus_raw_cb raw_cb;
    void *raw_userdata;
};

struct lbus_call_ctx {
    lbus_conn *conn;
    lbus_msg *msg;
    const char *out_sig;
};

int lbus_conn_send(lbus_conn *c, lbus_msg *m);     /* assigns serial; does not free m */
void lbus_object_handle_call(lbus_conn *c, lbus_msg *m);   /* takes ownership of m */
#endif
