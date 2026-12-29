// SPDX-License-Identifier: MIT
// liblbus messages: header framing, field map, validation, socket I/O with SCM_RIGHTS.
#define _GNU_SOURCE
#include "lbus_internal.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static const uint8_t MAGIC[4] = { 'L', 'B', 'S', '1' };

uint64_t lbus_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

lbus_msg *lbus_msg_new(uint8_t type)
{
    lbus_msg *m = calloc(1, sizeof(*m));
    if (!m)
        return NULL;
    m->type = type;
    m->uid = UINT64_MAX;
    m->body = lbus_array();
    if (!m->body) {
        free(m);
        return NULL;
    }
    return m;
}

void lbus_msg_free(lbus_msg *m)
{
    if (!m)
        return;
    free(m->dest);
    free(m->path);
    free(m->iface);
    free(m->member);
    free(m->error);
    free(m->sender);
    lbus_val_free(m->body);
    free(m);
}

int lbus_msg_set(char **field, const char *value)
{
    char *n = NULL;
    if (value && !(n = strdup(value)))
        return -ENOMEM;
    free(*field);
    *field = n;
    return 0;
}

const char *lbus_msg_body_str(const lbus_msg *m, uint32_t index)
{
    return lbus_val_str(lbus_array_get(m->body, index), NULL);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int add_field(lbus_val *fields, const char *key, const char *value)
{
    return value ? lbus_map_set(fields, key, lbus_string(value)) : 0;
}

int lbus_msg_encode(const lbus_msg *m, lbus_buf *out, int *fds, int *nfds)
{
    lbus_val *fields = lbus_map();
    if (!fields)
        return -ENOMEM;
    int rc = 0;
    if ((rc = add_field(fields, "dest", m->dest)) < 0 || (rc = add_field(fields, "path", m->path)) < 0 ||
        (rc = add_field(fields, "iface", m->iface)) < 0 || (rc = add_field(fields, "member", m->member)) < 0 ||
        (rc = add_field(fields, "error", m->error)) < 0 || (rc = add_field(fields, "sender", m->sender)) < 0 ||
        (m->uid != UINT64_MAX && (rc = lbus_map_set(fields, "uid", lbus_uint(m->uid))) < 0)) {
        lbus_val_free(fields);
        return rc;
    }
    size_t start = out->len;
    int start_nfds = *nfds;
    uint8_t hdr[LBUS_HEADER_SIZE] = { 0 };
    rc = lbus_buf_append(out, hdr, sizeof(hdr));
    if (rc == 0)
        rc = lbus_encode(fields, out, fds, nfds);
    lbus_val_free(fields);
    if (rc == 0)
        rc = lbus_encode(m->body ? m->body : &(lbus_val){ .type = LBUS_ARRAY }, out, fds, nfds);
    size_t payload = out->len - start - LBUS_HEADER_SIZE;
    if (rc == 0 && payload > LBUS_MAX_MSG)
        rc = -E2BIG;
    if (rc < 0) {
        out->len = start;
        *nfds = start_nfds;
        return rc;
    }
    uint8_t *h = out->data + start;
    memcpy(h, MAGIC, 4);
    h[4] = m->type;
    h[5] = m->flags;
    h[6] = (uint8_t)(*nfds - start_nfds);
    h[7] = 0;
    put32(h + 8, m->serial);
    put32(h + 12, m->reply_serial);
    put32(h + 16, (uint32_t)payload);
    put32(h + 20, 0);
    return 0;
}

int lbus_msg_peek_header(const uint8_t hdr[LBUS_HEADER_SIZE], uint32_t *payload_len, int *nfds)
{
    if (memcmp(hdr, MAGIC, 4) != 0 || hdr[4] < LBUS_MSG_CALL || hdr[4] > LBUS_MSG_SIGNAL ||
        hdr[6] > LBUS_MAX_FDS || hdr[7] != 0 || get32(hdr + 20) != 0)
        return -EBADMSG;
    uint32_t len = get32(hdr + 16);
    if (len > LBUS_MAX_MSG)
        return -EBADMSG;
    *payload_len = len;
    *nfds = hdr[6];
    return 0;
}

static int take_field(lbus_val *fields, const char *key, char **dst)
{
    lbus_val *v = lbus_map_get(fields, key);
    if (!v)
        return 0;
    if (v->type != LBUS_STRING)
        return -EBADMSG;
    return lbus_msg_set(dst, v->str.ptr);
}

int lbus_msg_decode(const uint8_t *data, size_t len, int *fds, int nfds, lbus_msg **out)
{
    *out = NULL;
    bool used[LBUS_MAX_FDS] = { false };
    uint32_t payload;
    int hdr_nfds;
    int rc = -EBADMSG;
    lbus_val *fields = NULL, *body = NULL;
    lbus_msg *m = NULL;

    if (len < LBUS_HEADER_SIZE || lbus_msg_peek_header(data, &payload, &hdr_nfds) < 0 ||
        len != LBUS_HEADER_SIZE + payload || hdr_nfds != nfds)
        goto out;
    size_t used1 = 0, used2 = 0;
    const uint8_t *p = data + LBUS_HEADER_SIZE;
    if ((rc = lbus_decode(p, payload, &used1, fds, nfds, used, &fields)) < 0)
        goto out;
    if ((rc = lbus_decode(p + used1, payload - used1, &used2, fds, nfds, used, &body)) < 0)
        goto out;
    rc = -EBADMSG;
    if (used1 + used2 != payload || fields->type != LBUS_MAP || body->type != LBUS_ARRAY)
        goto out;
    if (!(m = lbus_msg_new(data[4])))
        goto out;
    m->flags = data[5];
    m->serial = get32(data + 8);
    m->reply_serial = get32(data + 12);
    if (take_field(fields, "dest", &m->dest) < 0 || take_field(fields, "path", &m->path) < 0 ||
        take_field(fields, "iface", &m->iface) < 0 || take_field(fields, "member", &m->member) < 0 ||
        take_field(fields, "error", &m->error) < 0 || take_field(fields, "sender", &m->sender) < 0)
        goto out;
    lbus_val *uid = lbus_map_get(fields, "uid");
    if (uid) {
        if (uid->type != LBUS_UINT)
            goto out;
        m->uid = uid->u;
    }
    lbus_val_free(m->body);
    m->body = body;
    body = NULL;
    *out = m;
    m = NULL;
    rc = 0;
out:
    lbus_val_free(fields);
    lbus_val_free(body);
    lbus_msg_free(m);
    for (int i = 0; i < nfds; i++)
        if (!used[i])
            close(fds[i]);
    return rc;
}

int lbus_msg_validate(const lbus_msg *m)
{
    if (m->serial == 0)
        return -EINVAL;
    if (m->dest && !lbus_valid_bus_name(m->dest))
        return -EINVAL;
    if (m->path && !lbus_valid_path(m->path))
        return -EINVAL;
    if (m->iface && !lbus_valid_interface(m->iface))
        return -EINVAL;
    if (m->member && !lbus_valid_member(m->member))
        return -EINVAL;
    if (m->error && !lbus_valid_interface(m->error))
        return -EINVAL;
    switch (m->type) {
    case LBUS_MSG_CALL:
        return m->path && m->member ? 0 : -EINVAL;
    case LBUS_MSG_SIGNAL:
        return m->path && m->iface && m->member ? 0 : -EINVAL;
    case LBUS_MSG_ERROR:
        return m->error && m->reply_serial ? 0 : -EINVAL;
    case LBUS_MSG_REPLY:
        return m->reply_serial ? 0 : -EINVAL;
    }
    return -EINVAL;
}

/* ---------------- socket I/O ---------------- */

int lbus_sock_send_all(int sock, const uint8_t *data, size_t len, const int *fds, int nfds)
{
    size_t off = 0;
    bool fds_sent = nfds == 0;
    while (off < len) {
        struct iovec iov = { (void *)(data + off), len - off };
        struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1 };
        union {
            char buf[CMSG_SPACE(sizeof(int) * LBUS_MAX_FDS)];
            struct cmsghdr align;
        } ctl;
        if (!fds_sent) {
            memset(&ctl, 0, sizeof(ctl));
            mh.msg_control = ctl.buf;
            mh.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)nfds);
            struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
            cm->cmsg_level = SOL_SOCKET;
            cm->cmsg_type = SCM_RIGHTS;
            cm->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)nfds);
            memcpy(CMSG_DATA(cm), fds, sizeof(int) * (size_t)nfds);
        }
        ssize_t n = sendmsg(sock, &mh, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd = { sock, POLLOUT, 0 };
                if (poll(&pfd, 1, 30000) <= 0)
                    return -ETIMEDOUT;
                continue;
            }
            return -errno;
        }
        fds_sent = true;
        off += (size_t)n;
    }
    return 0;
}

ssize_t lbus_sock_recv(int sock, uint8_t *buf, size_t cap, int *fds, int *nfds, int fds_cap)
{
    struct iovec iov = { buf, cap };
    union {
        char buf[CMSG_SPACE(sizeof(int) * LBUS_MAX_FDS * 2)];
        struct cmsghdr align;
    } ctl;
    struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = ctl.buf, .msg_controllen = sizeof(ctl.buf) };
    ssize_t n;
    do {
        n = recvmsg(sock, &mh, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
    } while (n < 0 && errno == EINTR);
    if (n < 0)
        return -errno;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm)) {
        if (cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS)
            continue;
        int count = (int)((cm->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        int *rx = (int *)CMSG_DATA(cm);
        for (int i = 0; i < count; i++) {
            if (*nfds < fds_cap)
                fds[(*nfds)++] = rx[i];
            else
                close(rx[i]); // too many: drop (the message will then fail to decode)
        }
    }
    if (mh.msg_flags & MSG_CTRUNC)
        return -EBADMSG;
    return n;
}

int lbus_inbuf_fill(lbus_inbuf *in, int sock)
{
    int rc = lbus_buf_reserve(&in->data, 65536);
    if (rc < 0)
        return rc;
    ssize_t n = lbus_sock_recv(sock, in->data.data + in->data.len, in->data.cap - in->data.len, in->fds,
                               &in->nfds, (int)(sizeof(in->fds) / sizeof(in->fds[0])));
    if (n == 0)
        return -ECONNRESET;
    if (n < 0)
        return n == -EAGAIN || n == -EWOULDBLOCK ? -EAGAIN : (int)n;
    in->data.len += (size_t)n;
    return 0;
}

int lbus_inbuf_take(lbus_inbuf *in, lbus_msg **out)
{
    *out = NULL;
    if (in->data.len < LBUS_HEADER_SIZE)
        return 0;
    uint32_t payload;
    int nfds;
    if (lbus_msg_peek_header(in->data.data, &payload, &nfds) < 0)
        return -EBADMSG;
    size_t total = LBUS_HEADER_SIZE + (size_t)payload;
    if (in->data.len < total)
        return 0;
    if (nfds > in->nfds)
        return -EBADMSG; // fds always arrive with the first byte of their message
    int fds[LBUS_MAX_FDS];
    memcpy(fds, in->fds, sizeof(int) * (size_t)nfds);
    memmove(in->fds, in->fds + nfds, sizeof(int) * (size_t)(in->nfds - nfds));
    in->nfds -= nfds;
    int rc = lbus_msg_decode(in->data.data, total, fds, nfds, out);
    memmove(in->data.data, in->data.data + total, in->data.len - total);
    in->data.len -= total;
    return rc < 0 ? -EBADMSG : 1;
}

void lbus_inbuf_free(lbus_inbuf *in)
{
    lbus_buf_free(&in->data);
    for (int i = 0; i < in->nfds; i++)
        close(in->fds[i]);
    in->nfds = 0;
}
