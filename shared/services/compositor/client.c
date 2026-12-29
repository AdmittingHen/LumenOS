// SPDX-License-Identifier: MIT
// LWP clients: connections, protocol handling, buffers, pings (docs/lwp.md).
#define _GNU_SOURCE
#include "comp.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

void client_send(comp_client *c, lwp_msg *m)
{
    if (!c->dead && lwp_conn_send(c->conn, m) < 0)
        client_kill(c, "send failed (client not reading?)");
    lwp_msg_free(m);
}

static void protocol_error(comp_client *c, uint32_t code, const char *what)
{
    if (c->dead)
        return;
    comp_log("client %s (pid %u): protocol error: %s", c->app_id, c->pid, what);
    lwp_msg m;
    if (lwp_msg_build(&m, LWP_ERROR, code, what) == 0)
        client_send(c, &m);
    lwp_conn_flush(c->conn);
    client_kill(c, what);
}

void clients_accept(int listen_fd)
{
    for (;;) {
        int fd = accept4(listen_fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (fd < 0)
            return;
        comp_client *c = calloc(1, sizeof(*c));
        if (!c) {
            close(fd);
            continue;
        }
        c->conn = lwp_conn_new(fd);
        if (!c->conn || lwp_conn_peer(c->conn, &c->uid, &c->pid) < 0 || (c->uid != C.session_uid && c->uid != 0)) {
            comp_log("rejected a client (uid %u)", c->uid);
            if (c->conn)
                lwp_conn_free(c->conn);
            else
                close(fd);
            free(c);
            continue;
        }
        c->next = C.clients;
        C.clients = c;
    }
}

static comp_buffer *buffer_find(comp_client *c, uint32_t id)
{
    for (comp_buffer *b = c->buffers; b; b = b->next)
        if (b->id == id)
            return b;
    return NULL;
}

static void buffer_free(comp_client *c, comp_buffer *b)
{
    for (comp_buffer **pp = &c->buffers; *pp; pp = &(*pp)->next) {
        if (*pp == b) {
            *pp = b->next;
            break;
        }
    }
    munmap(b->map, b->size);
    c->nbuffers--;
    c->buffer_bytes -= b->size;
    free(b);
}

static void create_buffer(comp_client *c, lwp_msg *m)
{
    uint32_t id = m->num[0], w = m->num[1], h = m->num[2], stride = m->num[3], format = m->num[4];
    if (!id || buffer_find(c, id)) {
        protocol_error(c, 2, "invalid or duplicate buffer id");
        return;
    }
    if (format != LWP_FORMAT_ARGB8888 || w == 0 || h == 0 || w > LWP_MAX_DIM || h > LWP_MAX_DIM || stride < w * 4 ||
        stride > LWP_MAX_DIM * 4 * 2) {
        protocol_error(c, 3, "invalid buffer geometry or format");
        return;
    }
    size_t size = (size_t)stride * h;
    if (c->nbuffers >= CLIENT_MAX_BUFFERS || c->buffer_bytes + size > CLIENT_MAX_BUFFER_BYTES) {
        protocol_error(c, 4, "buffer limits exceeded");
        return;
    }
    if (lwp_shm_check(m->fd, size) < 0) {
        protocol_error(c, 5, "buffer is not a sealed memfd of the stated size");
        return;
    }
    void *map = mmap(NULL, size, PROT_READ, MAP_SHARED, m->fd, 0);
    if (map == MAP_FAILED) {
        protocol_error(c, 6, "cannot map buffer");
        return;
    }
    comp_buffer *b = calloc(1, sizeof(*b));
    if (!b) {
        munmap(map, size);
        return;
    }
    *b = (comp_buffer){ .next = c->buffers, .id = id, .w = w, .h = h, .stride = stride, .map = map, .size = size };
    c->buffers = b;
    c->nbuffers++;
    c->buffer_bytes += size;
}

static void handle(comp_client *c, lwp_msg *m)
{
    if (!c->hello && m->op != LWP_HELLO) {
        protocol_error(c, 1, "first message must be HELLO");
        return;
    }
    comp_window *w = NULL;
    switch (m->op) {
    case LWP_HELLO: {
        if (c->hello) {
            protocol_error(c, 1, "HELLO sent twice");
            return;
        }
        c->hello = true;
        snprintf(c->app_id, sizeof(c->app_id), "%s", m->str ? m->str : "");
        lwp_msg r;
        if (lwp_msg_build(&r, LWP_WELCOME, (uint32_t)LWP_VERSION, output_primary()->info.scale_x1000, "lumen") == 0)
            client_send(c, &r);
        break;
    }
    case LWP_CREATE_WINDOW:
        if (!m->num[0] || window_by_cid(c, m->num[0]))
            protocol_error(c, 2, "invalid or duplicate window id");
        else if (c->nwindows >= CLIENT_MAX_WINDOWS)
            protocol_error(c, 4, "too many windows");
        else if (!m->num[1] || !m->num[2] || m->num[1] > LWP_MAX_DIM || m->num[2] > LWP_MAX_DIM)
            protocol_error(c, 3, "invalid window size");
        else if (!window_create(c, m))
            protocol_error(c, 7, "out of memory");
        break;
    case LWP_DESTROY_WINDOW:
        if ((w = window_by_cid(c, m->num[0])))
            window_destroy(w);
        break;
    case LWP_SET_TITLE:
        if ((w = window_by_cid(c, m->num[0])))
            window_set_title(w, m->str);
        break;
    case LWP_SET_SIZE_LIMITS:
        if ((w = window_by_cid(c, m->num[0]))) {
            w->min_w = m->num[1];
            w->min_h = m->num[2];
            w->max_w = m->num[3];
            w->max_h = m->num[4];
        }
        break;
    case LWP_CREATE_BUFFER:
        create_buffer(c, m);
        break;
    case LWP_DESTROY_BUFFER: {
        comp_buffer *b = buffer_find(c, m->num[0]);
        if (b)
            buffer_free(c, b);
        break;
    }
    case LWP_COMMIT: {
        comp_buffer *b = buffer_find(c, m->num[1]);
        w = window_by_cid(c, m->num[0]);
        if (!b || !w) {
            protocol_error(c, 2, "commit for an unknown window or buffer");
            return;
        }
        window_commit(w, b, m->rects, m->nrects);
        lwp_msg r;
        if (lwp_msg_build(&r, LWP_BUFFER_RELEASE, b->id) == 0)
            client_send(c, &r);
        if (lwp_msg_build(&r, LWP_FRAME_DONE, w->cid, comp_now_ms()) == 0)
            client_send(c, &r);
        break;
    }
    case LWP_ACK_CONFIGURE:
        if ((w = window_by_cid(c, m->num[0])))
            window_ack(w, m->num[1]);
        break;
    case LWP_REQUEST:
        if (!(w = window_by_cid(c, m->num[0])))
            break;
        switch (m->num[1]) {
        case LWP_ACTION_MOVE:
            if (C.buttons & 1) {
                C.grab = GRAB_MOVE;
                C.grab_win = w;
                C.grab_px = C.px;
                C.grab_py = C.py;
                C.grab_wx = w->x;
                C.grab_wy = w->y;
            }
            break;
        case LWP_ACTION_RESIZE:
            if (C.buttons & 1) {
                C.grab = GRAB_RESIZE;
                C.grab_win = w;
                C.grab_edges = m->num[2] & 15;
                C.grab_px = C.px;
                C.grab_py = C.py;
                C.grab_wx = w->x;
                C.grab_wy = w->y;
                C.grab_ww = w->w;
                C.grab_wh = w->h;
            }
            break;
        case LWP_ACTION_MINIMIZE: wm_minimize(w); break;
        case LWP_ACTION_MAXIMIZE: wm_maximize(w, true); break;
        case LWP_ACTION_UNMAXIMIZE: wm_maximize(w, false); break;
        case LWP_ACTION_FULLSCREEN: wm_set_fullscreen(w, true); break;
        case LWP_ACTION_UNFULLSCREEN: wm_set_fullscreen(w, false); break;
        case LWP_ACTION_ACTIVATE:
            if (w->minimized)
                wm_unminimize(w);
            wm_focus(w);
            break;
        }
        break;
    case LWP_SET_CURSOR:
        if ((w = window_by_cid(c, m->num[0]))) {
            w->cursor_shape = m->num[1];
            if (C.hovered == w)
                cursor_set_shape(w->cursor_shape);
        }
        break;
    case LWP_PONG:
        if (m->num[0] == c->ping_serial) {
            c->ping_outstanding = false;
            if (c->unresponsive) {
                c->unresponsive = false;
                for (comp_window *x = C.windows; x; x = x->next)
                    if (x->client == c)
                        window_update_decoration(x);
            }
        }
        break;
    case LWP_SET_APP_STATE:
        if ((w = window_by_cid(c, m->num[0])))
            w->attention = (m->num[1] & 1) != 0;
        break;
    default:
        protocol_error(c, 8, "message not allowed from a client");
        break;
    }
}

void client_read(comp_client *c)
{
    for (int round = 0; round < 8 && !c->dead; round++) {
        int rc = lwp_conn_read(c->conn);
        lwp_msg m;
        int t;
        while (!c->dead && (t = lwp_conn_next(c->conn, &m)) == 1) {
            handle(c, &m);
            lwp_msg_free(&m);
        }
        if (!c->dead && t < 0) {
            protocol_error(c, 9, "malformed message");
            return;
        }
        if (rc == -EAGAIN)
            return;
        if (rc < 0) {
            client_kill(c, rc == -ECONNRESET ? NULL : "read error");
            return;
        }
    }
}

void client_kill(comp_client *c, const char *why)
{
    if (c->dead)
        return;
    if (why && C.verbose)
        comp_log("dropping client %s: %s", c->app_id, why);
    c->dead = true;
}

void clients_reap(void)
{
    for (comp_client **pp = &C.clients; *pp;) {
        comp_client *c = *pp;
        if (!c->dead) {
            pp = &c->next;
            continue;
        }
        *pp = c->next;
        for (comp_window *w = C.windows, *next; w; w = next) {
            next = w->next;
            if (w->client == c)
                window_destroy(w);
        }
        while (c->buffers)
            buffer_free(c, c->buffers);
        lwp_conn_free(c->conn);
        free(c);
    }
}

void clients_ping(void)
{
    uint32_t now = comp_now_ms();
    for (comp_client *c = C.clients; c; c = c->next) {
        if (c->dead || !c->nwindows)
            continue;
        if (c->ping_outstanding) {
            if (!c->unresponsive && now - c->ping_sent_ms > PING_INTERVAL_MS) {
                c->unresponsive = true;
                for (comp_window *w = C.windows; w; w = w->next)
                    if (w->client == c)
                        window_update_decoration(w);
            }
            continue;
        }
        if (now - c->ping_sent_ms < PING_INTERVAL_MS)
            continue;
        c->ping_serial++;
        c->ping_sent_ms = now;
        c->ping_outstanding = true;
        lwp_msg m;
        if (lwp_msg_build(&m, LWP_PING, c->ping_serial) == 0)
            client_send(c, &m);
    }
}
