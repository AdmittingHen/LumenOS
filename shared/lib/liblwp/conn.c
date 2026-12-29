// SPDX-License-Identifier: MIT
// liblwp connections: non-blocking framed I/O with one fd per message (SCM_RIGHTS).
#define _GNU_SOURCE
#include <lumen/lwp.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define MAX_QUEUED_FDS 32
#define MAX_OUT_BYTES (8u * 1024 * 1024)

typedef struct out_item {
    struct out_item *next;
    lwp_buf data;
    size_t off;
    int fd;
} out_item;

struct lwp_conn {
    int sock;
    lwp_buf in;
    int in_fds[MAX_QUEUED_FDS];
    int n_in_fds;
    out_item *out_head, *out_tail;
    size_t out_bytes;
};

lwp_conn *lwp_conn_new(int fd)
{
    lwp_conn *c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->sock = fd;
    int fl = fcntl(fd, F_GETFL);
    if (fl >= 0)
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    return c;
}

int lwp_default_path(char *buf, size_t size)
{
    const char *env = getenv("LUMEN_DISPLAY");
    if (env && *env)
        return snprintf(buf, size, "%s", env) < (int)size ? 0 : -ENAMETOOLONG;
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt)
        return -ENOENT;
    return snprintf(buf, size, "%s/lumen/compositor.sock", rt) < (int)size ? 0 : -ENAMETOOLONG;
}

lwp_conn *lwp_connect(const char *path)
{
    char def[256];
    if (!path) {
        int rc = lwp_default_path(def, sizeof(def));
        if (rc < 0) {
            errno = -rc;
            return NULL;
        }
        path = def;
    }
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof(sa.sun_path)) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    strcpy(sa.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return NULL;
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        int e = errno;
        close(fd);
        errno = e;
        return NULL;
    }
    lwp_conn *c = lwp_conn_new(fd);
    if (!c)
        close(fd);
    return c;
}

static void out_free(out_item *o)
{
    lwp_buf_free(&o->data);
    if (o->fd >= 0)
        close(o->fd);
    free(o);
}

void lwp_conn_free(lwp_conn *c)
{
    if (!c)
        return;
    while (c->out_head) {
        out_item *o = c->out_head;
        c->out_head = o->next;
        out_free(o);
    }
    for (int i = 0; i < c->n_in_fds; i++)
        close(c->in_fds[i]);
    lwp_buf_free(&c->in);
    close(c->sock);
    free(c);
}

int lwp_conn_fd(const lwp_conn *c) { return c->sock; }
bool lwp_conn_wants_write(const lwp_conn *c) { return c->out_head != NULL; }

int lwp_conn_peer(const lwp_conn *c, uint32_t *uid, uint32_t *pid)
{
    struct ucred cred;
    socklen_t len = sizeof(cred);
    if (getsockopt(c->sock, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0)
        return -errno;
    if (uid)
        *uid = cred.uid;
    if (pid)
        *pid = (uint32_t)cred.pid;
    return 0;
}

int lwp_conn_flush(lwp_conn *c)
{
    while (c->out_head) {
        out_item *o = c->out_head;
        struct iovec iov = { o->data.data + o->off, o->data.len - o->off };
        struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1 };
        union {
            char buf[CMSG_SPACE(sizeof(int))];
            struct cmsghdr align;
        } ctl;
        if (o->off == 0 && o->fd >= 0) {
            memset(&ctl, 0, sizeof(ctl));
            mh.msg_control = ctl.buf;
            mh.msg_controllen = sizeof(ctl.buf);
            struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
            cm->cmsg_level = SOL_SOCKET;
            cm->cmsg_type = SCM_RIGHTS;
            cm->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(cm), &o->fd, sizeof(int));
        }
        ssize_t n = sendmsg(c->sock, &mh, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return 1;
            return -errno;
        }
        if (o->off == 0 && o->fd >= 0) {
            close(o->fd);
            o->fd = -1;
        }
        o->off += (size_t)n;
        if (o->off < o->data.len)
            return 1;
        c->out_bytes -= o->data.len;
        c->out_head = o->next;
        if (!c->out_head)
            c->out_tail = NULL;
        out_free(o);
    }
    return 0;
}

int lwp_conn_send(lwp_conn *c, const lwp_msg *m)
{
    out_item *o = calloc(1, sizeof(*o));
    if (!o)
        return -ENOMEM;
    o->fd = -1;
    int rc = lwp_encode(m, &o->data);
    if (rc == 0 && strchr(lwp_schema(m->op), 'h')) {
        o->fd = fcntl(m->fd, F_DUPFD_CLOEXEC, 3);
        if (o->fd < 0)
            rc = -errno;
    }
    if (rc == 0 && c->out_bytes + o->data.len > MAX_OUT_BYTES)
        rc = -ENOBUFS;
    if (rc < 0) {
        out_free(o);
        return rc;
    }
    c->out_bytes += o->data.len;
    if (c->out_tail)
        c->out_tail->next = o;
    else
        c->out_head = o;
    c->out_tail = o;
    rc = lwp_conn_flush(c);
    return rc < 0 ? rc : 0;
}

int lwp_conn_read(lwp_conn *c)
{
    if (c->in.cap - c->in.len < 16384) {
        size_t ncap = c->in.cap ? c->in.cap * 2 : 32768;
        if (ncap > LWP_MAX_PAYLOAD * 4)
            ncap = c->in.cap; // the buffer never needs to exceed a few messages
        if (ncap > c->in.cap) {
            uint8_t *d = realloc(c->in.data, ncap);
            if (!d)
                return -ENOMEM;
            c->in.data = d;
            c->in.cap = ncap;
        }
    }
    if (c->in.cap == c->in.len)
        return -EPROTO;
    struct iovec iov = { c->in.data + c->in.len, c->in.cap - c->in.len };
    union {
        char buf[CMSG_SPACE(sizeof(int) * 8)];
        struct cmsghdr align;
    } ctl;
    struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = ctl.buf, .msg_controllen = sizeof(ctl.buf) };
    ssize_t n;
    do {
        n = recvmsg(c->sock, &mh, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
    } while (n < 0 && errno == EINTR);
    if (n < 0)
        return errno == EAGAIN || errno == EWOULDBLOCK ? -EAGAIN : -ECONNRESET;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm)) {
        if (cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS)
            continue;
        int count = (int)((cm->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        int *fds = (int *)CMSG_DATA(cm);
        for (int i = 0; i < count; i++) {
            if (c->n_in_fds < MAX_QUEUED_FDS)
                c->in_fds[c->n_in_fds++] = fds[i];
            else
                close(fds[i]);
        }
    }
    if (mh.msg_flags & MSG_CTRUNC)
        return -EPROTO;
    if (n == 0)
        return -ECONNRESET;
    c->in.len += (size_t)n;
    return 0;
}

int lwp_conn_next(lwp_conn *c, lwp_msg *out)
{
    lwp_msg_init(out, 0);
    if (c->in.len < LWP_HEADER_SIZE)
        return 0;
    uint16_t op;
    uint32_t payload;
    int nfds;
    if (lwp_peek_header(c->in.data, &op, &payload, &nfds) < 0)
        return -EPROTO;
    size_t total = LWP_HEADER_SIZE + (size_t)payload;
    if (c->in.len < total)
        return 0;
    int fd = -1;
    if (nfds) {
        if (c->n_in_fds == 0)
            return -EPROTO; // the fd arrives with the message's first byte
        fd = c->in_fds[0];
        memmove(c->in_fds, c->in_fds + 1, sizeof(int) * (size_t)(c->n_in_fds - 1));
        c->n_in_fds--;
    }
    int rc = lwp_decode(c->in.data, total, fd, out);
    memmove(c->in.data, c->in.data + total, c->in.len - total);
    c->in.len -= total;
    return rc < 0 ? -EPROTO : 1;
}
