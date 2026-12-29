// SPDX-License-Identifier: MIT
// liblbus connections: connect/Hello, sending, receiving, sync and async calls, subscriptions.
#define _GNU_SOURCE
#include "conn_internal.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define DEFAULT_TIMEOUT_MS 25000

static void handle_message(lbus_conn *c, lbus_msg *m);

int lbus_conn_fd(const lbus_conn *c) { return c->fd; }
const char *lbus_unique_name(const lbus_conn *c) { return c->unique; }
bool lbus_connected(const lbus_conn *c) { return c && !c->closed; }

void lbus_result_free(lbus_result *r)
{
    if (!r)
        return;
    lbus_msg_free(r->msg);
    memset(r, 0, sizeof(*r));
}

static void result_from_msg(lbus_result *r, lbus_msg *m)
{
    memset(r, 0, sizeof(*r));
    r->msg = m;
    r->body = m->body;
    if (m->type == LBUS_MSG_ERROR) {
        r->error = m->error;
        r->message = lbus_msg_body_str(m, 0);
        if (!r->message)
            r->message = "";
    }
}

static lbus_msg *make_error_msg(const char *name, const char *text)
{
    lbus_msg *m = lbus_msg_new(LBUS_MSG_ERROR);
    if (!m)
        return NULL;
    lbus_msg_set(&m->error, name);
    lbus_array_append(m->body, lbus_string(text));
    return m;
}

int lbus_conn_send(lbus_conn *c, lbus_msg *m)
{
    if (c->closed)
        return -ECONNRESET;
    if (m->serial == 0) {
        m->serial = c->next_serial++;
        if (c->next_serial == 0)
            c->next_serial = 1;
    }
    lbus_buf b = { 0 };
    int fds[LBUS_MAX_FDS];
    int nfds = 0;
    int rc = lbus_msg_encode(m, &b, fds, &nfds);
    if (rc == 0)
        rc = lbus_sock_send_all(c->fd, b.data, b.len, fds, nfds);
    lbus_buf_free(&b);
    if (rc == -EPIPE || rc == -ECONNRESET)
        c->closed = true;
    return rc;
}

/* Read everything available; queue complete messages (or hand them to handle when queue=false). */
static int pump(lbus_conn *c, lbus_msg **wanted, uint32_t want_serial)
{
    for (;;) {
        lbus_msg *m;
        int rc;
        while ((rc = lbus_inbuf_take(&c->in, &m)) == 1) {
            if (wanted && !*wanted && (m->type == LBUS_MSG_REPLY || m->type == LBUS_MSG_ERROR) &&
                m->reply_serial == want_serial) {
                *wanted = m;
                continue;
            }
            msg_queue_item *q = calloc(1, sizeof(*q));
            if (!q) {
                lbus_msg_free(m);
                return -ENOMEM;
            }
            q->msg = m;
            if (c->queue_tail)
                c->queue_tail->next = q;
            else
                c->queue_head = q;
            c->queue_tail = q;
        }
        if (rc < 0) {
            c->closed = true;
            return rc;
        }
        rc = lbus_inbuf_fill(&c->in, c->fd);
        if (rc == -EAGAIN)
            return 0;
        if (rc < 0) {
            c->closed = true;
            return rc;
        }
    }
}

static int wait_readable(lbus_conn *c, int timeout_ms)
{
    struct pollfd pfd = { c->fd, POLLIN, 0 };
    int rc;
    do {
        rc = poll(&pfd, 1, timeout_ms);
    } while (rc < 0 && errno == EINTR);
    return rc < 0 ? -errno : rc;
}

static lbus_msg *build_call(const char *dest, const char *path, const char *iface, const char *member,
                            lbus_val *args)
{
    lbus_msg *m = lbus_msg_new(LBUS_MSG_CALL);
    if (!m) {
        lbus_val_free(args);
        return NULL;
    }
    if (lbus_msg_set(&m->dest, dest) < 0 || lbus_msg_set(&m->path, path) < 0 ||
        lbus_msg_set(&m->iface, iface) < 0 || lbus_msg_set(&m->member, member) < 0) {
        lbus_val_free(args);
        lbus_msg_free(m);
        return NULL;
    }
    if (args) {
        if (args->type != LBUS_ARRAY) {
            lbus_val_free(args);
            lbus_msg_free(m);
            return NULL;
        }
        lbus_val_free(m->body);
        m->body = args;
    }
    return m;
}

int lbus_call(lbus_conn *c, const char *dest, const char *path, const char *iface, const char *member,
              lbus_val *args, int timeout_ms, lbus_result *r)
{
    memset(r, 0, sizeof(*r));
    lbus_msg *m = build_call(dest, path, iface, member, args);
    if (!m)
        return -EINVAL;
    int rc = lbus_conn_send(c, m);
    uint32_t serial = m->serial;
    lbus_msg_free(m);
    if (rc < 0)
        return rc;
    if (timeout_ms < 0)
        timeout_ms = DEFAULT_TIMEOUT_MS;
    uint64_t deadline = lbus_now_ms() + (uint64_t)timeout_ms;
    lbus_msg *reply = NULL;
    for (;;) {
        rc = pump(c, &reply, serial);
        if (reply) {
            result_from_msg(r, reply);
            return 0;
        }
        if (rc < 0)
            return rc;
        uint64_t now = lbus_now_ms();
        if (now >= deadline)
            return -ETIMEDOUT;
        rc = wait_readable(c, (int)(deadline - now));
        if (rc < 0)
            return rc;
    }
}

int lbus_call_async(lbus_conn *c, const char *dest, const char *path, const char *iface,
                    const char *member, lbus_val *args, int timeout_ms, lbus_reply_cb cb, void *userdata)
{
    lbus_msg *m = build_call(dest, path, iface, member, args);
    if (!m)
        return -EINVAL;
    int rc = lbus_conn_send(c, m);
    uint32_t serial = m->serial;
    lbus_msg_free(m);
    if (rc < 0)
        return rc;
    pending_call *p = calloc(1, sizeof(*p));
    if (!p)
        return -ENOMEM;
    p->serial = serial;
    p->deadline_ms = lbus_now_ms() + (uint64_t)(timeout_ms < 0 ? DEFAULT_TIMEOUT_MS : timeout_ms);
    p->cb = cb;
    p->userdata = userdata;
    p->next = c->pending;
    c->pending = p;
    return 0;
}

int lbus_call_noreply(lbus_conn *c, const char *dest, const char *path, const char *iface,
                      const char *member, lbus_val *args)
{
    lbus_msg *m = build_call(dest, path, iface, member, args);
    if (!m)
        return -EINVAL;
    m->flags |= LBUS_FLAG_NO_REPLY;
    int rc = lbus_conn_send(c, m);
    lbus_msg_free(m);
    return rc;
}

int lbus_emit(lbus_conn *c, const char *dest, const char *path, const char *iface, const char *member,
              lbus_val *args)
{
    lbus_msg *m = build_call(dest, path, iface, member, args);
    if (!m)
        return -EINVAL;
    m->type = LBUS_MSG_SIGNAL;
    int rc = lbus_msg_validate(&(lbus_msg){ .type = LBUS_MSG_SIGNAL, .serial = 1, .dest = m->dest,
                                            .path = m->path, .iface = m->iface, .member = m->member });
    if (rc == 0)
        rc = lbus_conn_send(c, m);
    lbus_msg_free(m);
    return rc;
}

/* ---------------- subscriptions ---------------- */

static bool rule_str_match(const lbus_val *rule, const char *key, const char *value)
{
    const char *want = lbus_val_str(lbus_map_get(rule, key), NULL);
    return !want || (value && strcmp(want, value) == 0);
}

static bool path_in_namespace(const char *path, const char *ns)
{
    if (!path)
        return false;
    if (strcmp(ns, "/") == 0)
        return true;
    size_t n = strlen(ns);
    return strncmp(path, ns, n) == 0 && (path[n] == '\0' || path[n] == '/');
}

static bool sub_matches(const subscription *s, const lbus_msg *m)
{
    const lbus_val *r = s->rule;
    const char *type = lbus_val_str(lbus_map_get(r, "type"), "signal");
    static const char *names[] = { NULL, "call", "reply", "error", "signal" };
    if (strcmp(type, names[m->type]) != 0)
        return false;
    if (s->sender_wk) {
        if (strcmp(s->sender_wk, LBUS_BUS_NAME) == 0) {
            if (!m->sender || strcmp(m->sender, LBUS_BUS_NAME) != 0)
                return false;
        } else if (!m->sender || !s->sender_owner || strcmp(s->sender_owner, m->sender) != 0) {
            return false;
        }
    } else if (!rule_str_match(r, "sender", m->sender)) {
        return false;
    }
    const char *ns = lbus_val_str(lbus_map_get(r, "path_namespace"), NULL);
    if (ns && !path_in_namespace(m->path, ns))
        return false;
    const char *arg0 = lbus_val_str(lbus_map_get(r, "arg0"), NULL);
    if (arg0) {
        const char *a = lbus_msg_body_str(m, 0);
        if (!a || strcmp(a, arg0) != 0)
            return false;
    }
    return rule_str_match(r, "path", m->path) && rule_str_match(r, "iface", m->iface) &&
           rule_str_match(r, "member", m->member);
}

static void track_owner_change(lbus_conn *c, const lbus_msg *m)
{
    if (m->type != LBUS_MSG_SIGNAL || !m->sender || strcmp(m->sender, LBUS_BUS_NAME) != 0 || !m->member ||
        strcmp(m->member, "NameOwnerChanged") != 0)
        return;
    const char *name = lbus_msg_body_str(m, 0), *new_owner = lbus_msg_body_str(m, 2);
    if (!name || !new_owner)
        return;
    for (subscription *s = c->subs; s; s = s->next)
        if (s->sender_wk && strcmp(s->sender_wk, name) == 0)
            lbus_msg_set(&s->sender_owner, new_owner);
}

static int add_match(lbus_conn *c, const char *method, lbus_val *rule)
{
    lbus_result r;
    int rc = lbus_call(c, LBUS_BUS_NAME, LBUS_BUS_PATH, LBUS_BUS_IFACE, method, lbus_pack("m", rule), -1, &r);
    if (rc == 0 && r.error)
        rc = strcmp(r.error, LBUS_ERR_LIMITS_EXCEEDED) == 0 ? -ENOSPC : -EINVAL;
    lbus_result_free(&r);
    return rc;
}

int lbus_subscribe(lbus_conn *c, lbus_val *rule, lbus_signal_cb cb, void *userdata)
{
    if (!rule || rule->type != LBUS_MAP || !cb) {
        lbus_val_free(rule);
        return -EINVAL;
    }
    subscription *s = calloc(1, sizeof(*s));
    lbus_val *copy = lbus_val_dup(rule);
    if (!s || !copy) {
        free(s);
        lbus_val_free(copy);
        lbus_val_free(rule);
        return -ENOMEM;
    }
    int rc = add_match(c, "AddMatch", rule);
    if (rc < 0) {
        free(s);
        lbus_val_free(copy);
        return rc;
    }
    s->rule = copy;
    s->cb = cb;
    s->userdata = userdata;
    s->id = ++c->next_sub_id;
    const char *sender = lbus_val_str(lbus_map_get(copy, "sender"), NULL);
    if (sender && lbus_valid_well_known_name(sender)) {
        s->sender_wk = strdup(sender);
        if (strcmp(sender, LBUS_BUS_NAME) != 0) {
            // Follow the owner of the well-known name so client-side matching stays correct.
            lbus_val *own = lbus_map();
            lbus_map_set(own, "sender", lbus_string(LBUS_BUS_NAME));
            lbus_map_set(own, "member", lbus_string("NameOwnerChanged"));
            lbus_map_set(own, "arg0", lbus_string(sender));
            add_match(c, "AddMatch", own);
            lbus_result r;
            if (lbus_call(c, LBUS_BUS_NAME, LBUS_BUS_PATH, LBUS_BUS_IFACE, "GetNameOwner",
                          lbus_pack("s", sender), -1, &r) == 0 && !r.error)
                s->sender_owner = strdup(lbus_val_str(lbus_array_get(r.body, 0), ""));
            lbus_result_free(&r);
        }
    }
    s->next = c->subs;
    c->subs = s;
    return s->id;
}

int lbus_subscribe_signal(lbus_conn *c, const char *sender, const char *path, const char *iface,
                          const char *member, lbus_signal_cb cb, void *userdata)
{
    lbus_val *rule = lbus_map();
    if (!rule)
        return -ENOMEM;
    lbus_map_set(rule, "type", lbus_string("signal"));
    if (sender)
        lbus_map_set(rule, "sender", lbus_string(sender));
    if (path)
        lbus_map_set(rule, "path", lbus_string(path));
    if (iface)
        lbus_map_set(rule, "iface", lbus_string(iface));
    if (member)
        lbus_map_set(rule, "member", lbus_string(member));
    return lbus_subscribe(c, rule, cb, userdata);
}

static void sub_free(subscription *s)
{
    lbus_val_free(s->rule);
    free(s->sender_wk);
    free(s->sender_owner);
    free(s);
}

int lbus_unsubscribe(lbus_conn *c, int id)
{
    for (subscription **pp = &c->subs; *pp; pp = &(*pp)->next) {
        if ((*pp)->id != id)
            continue;
        subscription *s = *pp;
        *pp = s->next;
        add_match(c, "RemoveMatch", lbus_val_dup(s->rule));
        sub_free(s);
        return 0;
    }
    return -ENOENT;
}

/* ---------------- dispatch ---------------- */

void lbus_set_raw_handler(lbus_conn *c, lbus_raw_cb cb, void *userdata)
{
    c->raw_cb = cb;
    c->raw_userdata = userdata;
}

static void handle_message(lbus_conn *c, lbus_msg *m)
{
    if (c->raw_cb) {
        c->raw_cb(c, m, c->raw_userdata);
        lbus_msg_free(m);
        return;
    }
    switch (m->type) {
    case LBUS_MSG_REPLY:
    case LBUS_MSG_ERROR:
        for (pending_call **pp = &c->pending; *pp; pp = &(*pp)->next) {
            if ((*pp)->serial != m->reply_serial)
                continue;
            pending_call *p = *pp;
            *pp = p->next;
            lbus_result r;
            result_from_msg(&r, m);
            if (p->cb)
                p->cb(c, &r, p->userdata);
            free(p);
            break;
        }
        lbus_msg_free(m);
        return;
    case LBUS_MSG_SIGNAL:
        track_owner_change(c, m);
        for (subscription *s = c->subs, *next; s; s = next) {
            next = s->next; // callbacks may unsubscribe themselves
            if (sub_matches(s, m))
                s->cb(c, m, s->userdata);
        }
        lbus_msg_free(m);
        return;
    case LBUS_MSG_CALL:
        lbus_object_handle_call(c, m);
        return;
    }
    lbus_msg_free(m);
}

static void expire_pending(lbus_conn *c, bool all)
{
    uint64_t now = lbus_now_ms();
    for (pending_call **pp = &c->pending; *pp;) {
        pending_call *p = *pp;
        if (!all && p->deadline_ms > now) {
            pp = &p->next;
            continue;
        }
        *pp = p->next;
        lbus_msg *e = make_error_msg(all ? LBUS_ERR_DISCONNECTED : LBUS_ERR_NO_REPLY,
                                     all ? "connection closed" : "no reply within the timeout");
        if (e) {
            lbus_result r;
            result_from_msg(&r, e);
            if (p->cb)
                p->cb(c, &r, p->userdata);
            lbus_msg_free(e);
        }
        free(p);
    }
}

int lbus_dispatch(lbus_conn *c, int timeout_ms)
{
    if (!c->queue_head && timeout_ms != 0 && !c->closed) {
        int t = timeout_ms;
        for (pending_call *p = c->pending; p; p = p->next) {
            uint64_t now = lbus_now_ms();
            int left = p->deadline_ms > now ? (int)(p->deadline_ms - now) : 0;
            if (t < 0 || left < t)
                t = left;
        }
        wait_readable(c, t);
    }
    int rc = c->closed ? -ECONNRESET : pump(c, NULL, 0);
    int handled = 0;
    while (c->queue_head) {
        msg_queue_item *q = c->queue_head;
        c->queue_head = q->next;
        if (!c->queue_head)
            c->queue_tail = NULL;
        lbus_msg *m = q->msg;
        free(q);
        handle_message(c, m);
        handled++;
    }
    expire_pending(c, c->closed);
    if (rc < 0 && rc != -EAGAIN)
        return handled ? handled : rc;
    return handled;
}

/* ---------------- open / close ---------------- */

lbus_conn *lbus_open(const char *socket_path)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    if (!socket_path || strlen(socket_path) >= sizeof(sa.sun_path)) {
        errno = EINVAL;
        return NULL;
    }
    strcpy(sa.sun_path, socket_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return NULL;
    int rc;
    do {
        rc = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
    } while (rc < 0 && errno == EINTR);
    if (rc < 0 && errno == EINPROGRESS) {
        struct pollfd pfd = { fd, POLLOUT, 0 };
        int err = 0;
        socklen_t len = sizeof(err);
        if (poll(&pfd, 1, 5000) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0)
            rc = 0;
        else
            errno = err ? err : ETIMEDOUT;
    }
    if (rc < 0) {
        int e = errno;
        close(fd);
        errno = e;
        return NULL;
    }
    lbus_conn *c = calloc(1, sizeof(*c));
    if (!c) {
        close(fd);
        errno = ENOMEM;
        return NULL;
    }
    c->fd = fd;
    c->next_serial = 1;
    lbus_result r;
    rc = lbus_call(c, LBUS_BUS_NAME, LBUS_BUS_PATH, LBUS_BUS_IFACE, "Hello", NULL, 5000, &r);
    const char *name = rc == 0 && !r.error ? lbus_val_str(lbus_array_get(r.body, 0), NULL) : NULL;
    if (!name || !(c->unique = strdup(name))) {
        lbus_result_free(&r);
        lbus_close(c);
        errno = rc < 0 ? -rc : EPROTO;
        return NULL;
    }
    lbus_result_free(&r);
    return c;
}

lbus_conn *lbus_open_session(void)
{
    const char *env = getenv("LUMEN_BUS_SESSION");
    if (env && *env)
        return lbus_open(env);
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) {
        errno = ENOENT;
        return NULL;
    }
    char path[256];
    snprintf(path, sizeof(path), "%s/lumen/session.bus", rt);
    return lbus_open(path);
}

lbus_conn *lbus_open_system(void)
{
    const char *env = getenv("LUMEN_BUS_SYSTEM");
    return lbus_open(env && *env ? env : "/run/lumen/system.bus");
}

lbus_conn *lbus_open_starter(void)
{
    const char *env = getenv("LUMEN_BUS_ADDRESS");
    if (!env || !*env) {
        errno = ENOENT;
        return NULL;
    }
    return lbus_open(env);
}

void lbus_close(lbus_conn *c)
{
    if (!c)
        return;
    c->closed = true;
    expire_pending(c, true);
    while (c->queue_head) {
        msg_queue_item *q = c->queue_head;
        c->queue_head = q->next;
        lbus_msg_free(q->msg);
        free(q);
    }
    while (c->subs) {
        subscription *s = c->subs;
        c->subs = s->next;
        sub_free(s);
    }
    while (c->exports) {
        export_entry *e = c->exports;
        c->exports = e->next;
        free(e->path);
        free(e);
    }
    lbus_inbuf_free(&c->in);
    if (c->fd >= 0)
        close(c->fd);
    free(c->unique);
    free(c);
}

int lbus_request_name(lbus_conn *c, const char *name, uint32_t flags)
{
    lbus_result r;
    int rc = lbus_call(c, LBUS_BUS_NAME, LBUS_BUS_PATH, LBUS_BUS_IFACE, "RequestName",
                       lbus_pack("su", name, (uint64_t)flags), -1, &r);
    if (rc == 0)
        rc = r.error ? (strcmp(r.error, LBUS_ERR_ACCESS_DENIED) == 0 ? -EACCES : -EINVAL)
                     : (int)lbus_val_uint(lbus_array_get(r.body, 0), 0);
    lbus_result_free(&r);
    return rc;
}

int lbus_release_name(lbus_conn *c, const char *name)
{
    lbus_result r;
    int rc = lbus_call(c, LBUS_BUS_NAME, LBUS_BUS_PATH, LBUS_BUS_IFACE, "ReleaseName", lbus_pack("s", name),
                       -1, &r);
    if (rc == 0)
        rc = r.error ? -EINVAL : (int)lbus_val_uint(lbus_array_get(r.body, 0), 0);
    lbus_result_free(&r);
    return rc;
}
