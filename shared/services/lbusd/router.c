// SPDX-License-Identifier: MIT
// lbusd connections, delivery queues and message routing (docs/lbus.md §3–§6).
#include "lbusd.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

void log_msg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "lbusd[%s]: ", g_bus.system ? "system" : "session");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

bconn *conn_by_id(uint64_t id)
{
    for (bconn *c = g_bus.conns; c; c = c->next)
        if (c->id == id && !c->dead)
            return c;
    return NULL;
}

bconn *conn_by_unique(const char *unique)
{
    for (bconn *c = g_bus.conns; c; c = c->next)
        if (!c->dead && c->hello && strcmp(c->unique, unique) == 0)
            return c;
    return NULL;
}

void conn_accept(int listen_fd)
{
    for (;;) {
        int fd = accept4(listen_fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (fd < 0)
            return;
        struct ucred cred;
        socklen_t len = sizeof(cred);
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0) {
            close(fd);
            continue;
        }
        // The session bus belongs to one user: everybody else (except root) is turned away.
        if (!g_bus.system && cred.uid != g_bus.owner_uid && cred.uid != 0) {
            log_msg("rejected connection from uid %u", (unsigned)cred.uid);
            close(fd);
            continue;
        }
        if (g_bus.system && cred.uid != 0) {
            int same = 0;
            for (bconn *x = g_bus.conns; x; x = x->next)
                same += !x->dead && x->uid == cred.uid;
            if (same >= MAX_CONNS_PER_UID) {
                log_msg("uid %u has too many connections", (unsigned)cred.uid);
                close(fd);
                continue;
            }
        }
        if (g_bus.nconns >= MAX_CONNS) {
            log_msg("connection limit reached");
            close(fd);
            continue;
        }
        bconn *c = calloc(1, sizeof(*c));
        if (!c) {
            close(fd);
            continue;
        }
        c->fd = fd;
        c->id = ++g_bus.next_conn_id;
        c->uid = cred.uid;
        c->gid = cred.gid;
        c->pid = cred.pid;
        snprintf(c->unique, sizeof(c->unique), ":1.%llu", (unsigned long long)c->id);
#ifdef SO_PEERGROUPS
        socklen_t glen = sizeof(c->groups);
        if (getsockopt(fd, SOL_SOCKET, SO_PEERGROUPS, c->groups, &glen) == 0)
            c->ngroups = (int)(glen / sizeof(gid_t));
#endif
        c->next = g_bus.conns;
        g_bus.conns = c;
        g_bus.nconns++;
    }
}

static void out_free(out_item *o)
{
    lbus_buf_free(&o->data);
    for (int i = 0; i < o->nfds; i++)
        close(o->fds[i]);
    free(o);
}

/* Marks a connection dead. Its cleanup (names, pending replies, signals) runs later from the main
 * loop in conn_reap_dead(), never re-entrantly: conn_kill can be reached from inside delivery while
 * the caller is still walking names or queues. */
void conn_kill(bconn *c, const char *why)
{
    if (c->dead)
        return;
    if (g_bus.verbose || (why && strcmp(why, "disconnected") != 0))
        log_msg("%s (uid %u): %s", c->unique, (unsigned)c->uid, why ? why : "closed");
    c->dead = true;
}

static void conn_finalize(bconn *c)
{
    c->finalized = true;
    // Fail calls this connection was supposed to answer, and forget calls it was waiting on.
    for (expected_reply **pp = &g_bus.expected; *pp;) {
        expected_reply *e = *pp;
        if (e->callee_id == c->id || e->caller_id == c->id) {
            *pp = e->next;
            if (e->callee_id == c->id && e->caller_id != c->id) {
                bconn *caller = conn_by_id(e->caller_id);
                if (caller)
                    caller->npending--;
                send_error(e->caller_id, e->serial, LBUS_ERR_NO_REPLY, "%s disconnected before replying",
                           c->unique);
            }
            free(e);
            continue;
        }
        pp = &e->next;
    }
    if (c->hello) {
        names_drop_conn(c);
        bus_signal(NULL, "NameOwnerChanged", lbus_pack("sss", c->unique, c->unique, ""));
    }
}

void conn_reap_dead(void)
{
    // Finalizing can kill more connections (a failed delivery), so repeat until nothing is left.
    for (bool again = true; again;) {
        again = false;
        for (bconn *c = g_bus.conns; c; c = c->next) {
            if (c->dead && !c->finalized) {
                conn_finalize(c);
                again = true;
            }
        }
    }
    for (bconn **pp = &g_bus.conns; *pp;) {
        bconn *c = *pp;
        if (!c->dead) {
            pp = &c->next;
            continue;
        }
        *pp = c->next;
        close(c->fd);
        lbus_inbuf_free(&c->in);
        while (c->out_head) {
            out_item *o = c->out_head;
            c->out_head = o->next;
            out_free(o);
        }
        for (int i = 0; i < c->nmatches; i++)
            lbus_val_free(c->matches[i]);
        free(c->matches);
        free(c);
        g_bus.nconns--;
    }
}

int deliver(bconn *to, const lbus_msg *m)
{
    if (!to || to->dead)
        return -ENOENT;
    out_item *o = calloc(1, sizeof(*o));
    if (!o)
        return -ENOMEM;
    int fds[LBUS_MAX_FDS], nfds = 0;
    int rc = lbus_msg_encode(m, &o->data, fds, &nfds);
    if (rc < 0) {
        free(o);
        return rc;
    }
    // The message may go to several receivers, so each queued copy owns duplicates of the fds.
    for (int i = 0; i < nfds; i++) {
        o->fds[i] = fcntl_dupfd_cloexec(fds[i]);
        if (o->fds[i] < 0) {
            o->nfds = i;
            out_free(o);
            return -EMFILE;
        }
        o->nfds = i + 1;
    }
    if (to->out_bytes + o->data.len > MAX_OUT_BYTES) {
        out_free(o);
        conn_kill(to, "too much unread data (slow reader)");
        return -ENOBUFS;
    }
    to->out_bytes += o->data.len;
    if (to->out_tail)
        to->out_tail->next = o;
    else
        to->out_head = o;
    to->out_tail = o;
    conn_flush(to);
    return 0;
}

void conn_flush(bconn *c)
{
    while (c->out_head && !c->dead) {
        out_item *o = c->out_head;
        struct iovec iov = { o->data.data + o->off, o->data.len - o->off };
        struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1 };
        union {
            char buf[CMSG_SPACE(sizeof(int) * LBUS_MAX_FDS)];
            struct cmsghdr align;
        } ctl;
        if (o->off == 0 && o->nfds > 0) {
            memset(&ctl, 0, sizeof(ctl));
            mh.msg_control = ctl.buf;
            mh.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)o->nfds);
            struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
            cm->cmsg_level = SOL_SOCKET;
            cm->cmsg_type = SCM_RIGHTS;
            cm->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)o->nfds);
            memcpy(CMSG_DATA(cm), o->fds, sizeof(int) * (size_t)o->nfds);
        }
        ssize_t n = sendmsg(c->fd, &mh, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK)
                conn_kill(c, "disconnected");
            return;
        }
        if (o->off == 0) { // fds went out with the first byte
            for (int i = 0; i < o->nfds; i++)
                close(o->fds[i]);
            o->nfds = 0;
        }
        o->off += (size_t)n;
        if (o->off < o->data.len)
            return;
        c->out_bytes -= o->data.len;
        c->out_head = o->next;
        if (!c->out_head)
            c->out_tail = NULL;
        out_free(o);
    }
}

static lbus_msg *bus_msg(uint8_t type)
{
    lbus_msg *m = lbus_msg_new(type);
    if (!m)
        return NULL;
    m->serial = g_bus.next_serial++;
    if (g_bus.next_serial == 0)
        g_bus.next_serial = 1;
    lbus_msg_set(&m->sender, LBUS_BUS_NAME);
    return m;
}

static void copy_to_monitors(const lbus_msg *m, const bconn *except)
{
    for (bconn *c = g_bus.conns; c; c = c->next)
        if (c->monitor && !c->dead && c != except)
            deliver(c, m);
}

void send_error(uint64_t to_id, uint32_t reply_serial, const char *name, const char *fmt, ...)
{
    bconn *to = conn_by_id(to_id);
    if (!to)
        return;
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    lbus_msg *m = bus_msg(LBUS_MSG_ERROR);
    if (!m)
        return;
    m->reply_serial = reply_serial;
    lbus_msg_set(&m->error, name);
    lbus_msg_set(&m->dest, to->unique);
    lbus_array_append(m->body, lbus_string(text));
    copy_to_monitors(m, to);
    deliver(to, m);
    lbus_msg_free(m);
}

void send_reply(bconn *to, uint32_t reply_serial, lbus_val *body)
{
    lbus_msg *m = bus_msg(LBUS_MSG_REPLY);
    if (!m) {
        lbus_val_free(body);
        return;
    }
    m->reply_serial = reply_serial;
    lbus_msg_set(&m->dest, to->unique);
    if (body) {
        lbus_val_free(m->body);
        m->body = body;
    }
    copy_to_monitors(m, to);
    deliver(to, m);
    lbus_msg_free(m);
}

static void broadcast_signal(const lbus_msg *m, const bconn *from, const bconn *skip)
{
    for (bconn *c = g_bus.conns; c; c = c->next) {
        if (c->dead || !c->hello || c->monitor || c == skip)
            continue;
        for (int i = 0; i < c->nmatches; i++) {
            if (rule_matches(c->matches[i], m, from)) {
                deliver(c, m);
                break;
            }
        }
    }
}

void bus_signal(const char *dest, const char *member, lbus_val *body)
{
    lbus_msg *m = bus_msg(LBUS_MSG_SIGNAL);
    if (!m) {
        lbus_val_free(body);
        return;
    }
    lbus_msg_set(&m->path, LBUS_BUS_PATH);
    lbus_msg_set(&m->iface, LBUS_BUS_IFACE);
    lbus_msg_set(&m->member, member);
    lbus_val_free(m->body);
    m->body = body ? body : lbus_array();
    copy_to_monitors(m, NULL);
    if (dest) {
        lbus_msg_set(&m->dest, dest);
        deliver(conn_by_unique(dest), m);
    } else {
        broadcast_signal(m, NULL, NULL);
    }
    lbus_msg_free(m);
}

void expire_expected(void)
{
    uint64_t now = lbus_now_ms();
    for (expected_reply **pp = &g_bus.expected; *pp;) {
        expected_reply *e = *pp;
        if (e->expires_ms > now) {
            pp = &e->next;
            continue;
        }
        *pp = e->next;
        bconn *caller = conn_by_id(e->caller_id);
        if (caller)
            caller->npending--;
        free(e);
    }
}

static void forward_call(bconn *from, bconn *to, lbus_msg *m)
{
    bool want_reply = !(m->flags & LBUS_FLAG_NO_REPLY);
    if (want_reply) {
        if (from->npending >= MAX_PENDING_PER_CONN) {
            send_error(from->id, m->serial, LBUS_ERR_LIMITS_EXCEEDED, "too many pending calls");
            return;
        }
        expected_reply *e = calloc(1, sizeof(*e));
        if (!e) {
            send_error(from->id, m->serial, LBUS_ERR_FAILED, "out of memory");
            return;
        }
        e->caller_id = from->id;
        e->callee_id = to->id;
        e->serial = m->serial;
        e->expires_ms = lbus_now_ms() + EXPECTED_REPLY_TTL_MS;
        e->next = g_bus.expected;
        g_bus.expected = e;
        from->npending++;
    }
    copy_to_monitors(m, to);
    if (deliver(to, m) < 0 && want_reply)
        send_error(from->id, m->serial, LBUS_ERR_NO_REPLY, "could not deliver the call");
}

static void route_call(bconn *from, lbus_msg *m)
{
    if (!m->dest || strcmp(m->dest, LBUS_BUS_NAME) == 0) {
        copy_to_monitors(m, from);
        bus_method(from, m);
        return;
    }
    bconn *to = resolve_dest(m->dest);
    if (to) {
        forward_call(from, to, m);
        lbus_msg_free(m);
        return;
    }
    if (lbus_valid_well_known_name(m->dest) && !(m->flags & LBUS_FLAG_NO_AUTO_START) && service_find(m->dest)) {
        if (activation_start(m->dest, m, from->id))
            return; // queued until the service owns its name
    }
    if (!(m->flags & LBUS_FLAG_NO_REPLY))
        send_error(from->id, m->serial, LBUS_ERR_SERVICE_UNKNOWN, "the name %s is not provided by anyone",
                   m->dest);
    lbus_msg_free(m);
}

void route_queued(lbus_msg *m, uint64_t caller_id)
{
    bconn *from = conn_by_id(caller_id);
    if (!from) {
        lbus_msg_free(m);
        return;
    }
    m->flags |= LBUS_FLAG_NO_AUTO_START; // never loop back into activation
    route_call(from, m);
}

void route(bconn *from, lbus_msg *m)
{
    if (!from->hello) {
        bool is_hello = m->type == LBUS_MSG_CALL && m->member && strcmp(m->member, "Hello") == 0 &&
                        (!m->dest || strcmp(m->dest, LBUS_BUS_NAME) == 0);
        if (!is_hello) {
            lbus_msg_free(m);
            conn_kill(from, "first message was not Hello");
            return;
        }
    }
    if (lbus_msg_validate(m) < 0) {
        if (m->type == LBUS_MSG_CALL && m->serial && !(m->flags & LBUS_FLAG_NO_REPLY))
            send_error(from->id, m->serial, LBUS_ERR_INVALID_ARGS, "malformed message");
        lbus_msg_free(m);
        return;
    }
    if (from->monitor) { // monitors only listen
        lbus_msg_free(m);
        conn_kill(from, "monitor connections may not send");
        return;
    }
    // The daemon is the only source of truth for who sent a message.
    lbus_msg_set(&m->sender, from->unique);
    m->uid = from->uid;

    switch (m->type) {
    case LBUS_MSG_CALL:
        route_call(from, m);
        return;
    case LBUS_MSG_REPLY:
    case LBUS_MSG_ERROR: {
        bconn *to = m->dest ? conn_by_unique(m->dest) : NULL;
        for (expected_reply **pp = &g_bus.expected; to && *pp; pp = &(*pp)->next) {
            expected_reply *e = *pp;
            if (e->callee_id == from->id && e->caller_id == to->id && e->serial == m->reply_serial) {
                *pp = e->next;
                free(e);
                to->npending--;
                copy_to_monitors(m, to);
                deliver(to, m);
                break;
            }
        }
        lbus_msg_free(m); // unexpected replies are dropped silently
        return;
    }
    case LBUS_MSG_SIGNAL: {
        copy_to_monitors(m, NULL);
        bconn *to = m->dest ? resolve_dest(m->dest) : NULL;
        if (m->dest) {
            if (to)
                deliver(to, m);
        } else {
            broadcast_signal(m, from, NULL);
        }
        lbus_msg_free(m);
        return;
    }
    }
    lbus_msg_free(m);
}

void conn_read(bconn *c)
{
    for (int round = 0; round < 16 && !c->dead; round++) {
        int rc = lbus_inbuf_fill(&c->in, c->fd);
        lbus_msg *m;
        int t = 0;
        while (!c->dead && (t = lbus_inbuf_take(&c->in, &m)) == 1)
            route(c, m);
        if (t < 0 && !c->dead) {
            conn_kill(c, "protocol error");
            return;
        }
        if (rc == -EAGAIN)
            return;
        if (rc < 0) {
            conn_kill(c, "disconnected");
            return;
        }
    }
}
