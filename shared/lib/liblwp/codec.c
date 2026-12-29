// SPDX-License-Identifier: MIT
// liblwp message codec: schema-driven encoding and strict decoding (docs/lwp.md §2, §4).
#define _GNU_SOURCE
#include <lumen/lwp.h>

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const struct {
    uint16_t op;
    const char *schema;
    const char *name;
} OPS[] = {
    { LWP_HELLO, "us", "HELLO" },
    { LWP_CREATE_WINDOW, "uuuuuiis", "CREATE_WINDOW" },
    { LWP_DESTROY_WINDOW, "u", "DESTROY_WINDOW" },
    { LWP_SET_TITLE, "us", "SET_TITLE" },
    { LWP_SET_SIZE_LIMITS, "uuuuu", "SET_SIZE_LIMITS" },
    { LWP_CREATE_BUFFER, "uuuuuh", "CREATE_BUFFER" },
    { LWP_DESTROY_BUFFER, "u", "DESTROY_BUFFER" },
    { LWP_COMMIT, "uur", "COMMIT" },
    { LWP_ACK_CONFIGURE, "uu", "ACK_CONFIGURE" },
    { LWP_REQUEST, "uuu", "REQUEST" },
    { LWP_SET_CURSOR, "uu", "SET_CURSOR" },
    { LWP_PONG, "u", "PONG" },
    { LWP_SET_APP_STATE, "uu", "SET_APP_STATE" },
    { LWP_WELCOME, "uus", "WELCOME" },
    { LWP_CONFIGURE, "uuuuuu", "CONFIGURE" },
    { LWP_CLOSE_REQUEST, "u", "CLOSE_REQUEST" },
    { LWP_BUFFER_RELEASE, "u", "BUFFER_RELEASE" },
    { LWP_FRAME_DONE, "uu", "FRAME_DONE" },
    { LWP_POINTER_ENTER, "uii", "POINTER_ENTER" },
    { LWP_POINTER_LEAVE, "u", "POINTER_LEAVE" },
    { LWP_POINTER_MOTION, "uuii", "POINTER_MOTION" },
    { LWP_POINTER_BUTTON, "uuuu", "POINTER_BUTTON" },
    { LWP_POINTER_AXIS, "uuiiu", "POINTER_AXIS" },
    { LWP_KEY, "uuuuuus", "KEY" },
    { LWP_FOCUS, "uu", "FOCUS" },
    { LWP_PING, "u", "PING" },
    { LWP_ERROR, "us", "ERROR" },
    { LWP_TOUCH, "uuuuii", "TOUCH" },
};

const char *lwp_schema(uint16_t op)
{
    for (size_t i = 0; i < sizeof(OPS) / sizeof(OPS[0]); i++)
        if (OPS[i].op == op)
            return OPS[i].schema;
    return NULL;
}

const char *lwp_op_name(uint16_t op)
{
    for (size_t i = 0; i < sizeof(OPS) / sizeof(OPS[0]); i++)
        if (OPS[i].op == op)
            return OPS[i].name;
    return "UNKNOWN";
}

void lwp_msg_init(lwp_msg *m, uint16_t op)
{
    memset(m, 0, sizeof(*m));
    m->op = op;
    m->fd = -1;
}

void lwp_msg_free(lwp_msg *m)
{
    free(m->str);
    free(m->rects);
    if (m->fd >= 0)
        close(m->fd);
    m->str = NULL;
    m->rects = NULL;
    m->nrects = 0;
    m->fd = -1;
}

int lwp_msg_build(lwp_msg *m, unsigned op, ...)
{
    lwp_msg_init(m, (uint16_t)op);
    const char *schema = op <= 0xFFFF ? lwp_schema((uint16_t)op) : NULL;
    if (!schema)
        return -EINVAL;
    va_list ap;
    va_start(ap, op);
    int n = 0, rc = 0;
    for (const char *p = schema; *p && rc == 0; p++) {
        switch (*p) {
        case 'u': m->num[n++] = va_arg(ap, uint32_t); break;
        case 'i': m->num[n++] = (uint32_t)va_arg(ap, int32_t); break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (s && strlen(s) > LWP_MAX_STRING)
                rc = -E2BIG;
            else if (!(m->str = strdup(s ? s : "")))
                rc = -ENOMEM;
            break;
        }
        case 'r': {
            const lwp_rect *r = va_arg(ap, const lwp_rect *);
            uint32_t count = va_arg(ap, uint32_t);
            if (count > LWP_MAX_RECTS) {
                rc = -E2BIG;
            } else if (count) {
                m->rects = malloc(count * sizeof(lwp_rect));
                if (!m->rects)
                    rc = -ENOMEM;
                else {
                    memcpy(m->rects, r, count * sizeof(lwp_rect));
                    m->nrects = count;
                }
            }
            break;
        }
        case 'h': m->fd = va_arg(ap, int); break;
        }
    }
    va_end(ap);
    if (rc < 0)
        lwp_msg_free(m);
    return rc;
}

void lwp_buf_free(lwp_buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

static int buf_put(lwp_buf *b, const void *p, size_t n)
{
    if (b->len + n > b->cap) {
        size_t ncap = b->cap ? b->cap : 128;
        while (ncap < b->len + n)
            ncap *= 2;
        uint8_t *d = realloc(b->data, ncap);
        if (!d)
            return -ENOMEM;
        b->data = d;
        b->cap = ncap;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
    return 0;
}

static int put_u32(lwp_buf *b, uint32_t v)
{
    uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    return buf_put(b, t, 4);
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int lwp_encode(const lwp_msg *m, lwp_buf *out)
{
    const char *schema = lwp_schema(m->op);
    if (!schema)
        return -EINVAL;
    size_t start = out->len;
    uint8_t hdr[LWP_HEADER_SIZE] = { 0 };
    int rc = buf_put(out, hdr, sizeof(hdr));
    int n = 0;
    bool has_fd = false;
    for (const char *p = schema; *p && rc == 0; p++) {
        switch (*p) {
        case 'u':
        case 'i':
            rc = put_u32(out, m->num[n++]);
            break;
        case 's': {
            const char *s = m->str ? m->str : "";
            size_t len = strlen(s);
            if (len > LWP_MAX_STRING)
                rc = -E2BIG;
            else if ((rc = put_u32(out, (uint32_t)len)) == 0)
                rc = buf_put(out, s, len);
            break;
        }
        case 'r':
            if (m->nrects > LWP_MAX_RECTS) {
                rc = -E2BIG;
                break;
            }
            rc = put_u32(out, m->nrects);
            for (uint32_t i = 0; rc == 0 && i < m->nrects; i++) {
                const lwp_rect *r = &m->rects[i];
                if ((rc = put_u32(out, (uint32_t)r->x)) == 0 && (rc = put_u32(out, (uint32_t)r->y)) == 0 &&
                    (rc = put_u32(out, (uint32_t)r->w)) == 0)
                    rc = put_u32(out, (uint32_t)r->h);
            }
            break;
        case 'h':
            if (m->fd < 0)
                rc = -EBADF;
            has_fd = true;
            break;
        }
    }
    size_t payload = out->len - start - LWP_HEADER_SIZE;
    if (rc == 0 && payload > LWP_MAX_PAYLOAD)
        rc = -E2BIG;
    if (rc < 0) {
        out->len = start;
        return rc;
    }
    uint8_t *h = out->data + start;
    h[0] = (uint8_t)m->op;
    h[1] = (uint8_t)(m->op >> 8);
    h[2] = has_fd ? 1 : 0;
    h[3] = 0;
    h[4] = (uint8_t)payload;
    h[5] = (uint8_t)(payload >> 8);
    h[6] = (uint8_t)(payload >> 16);
    h[7] = (uint8_t)(payload >> 24);
    return 0;
}

int lwp_peek_header(const uint8_t hdr[LWP_HEADER_SIZE], uint16_t *op, uint32_t *payload_len, int *nfds)
{
    uint16_t o = (uint16_t)(hdr[0] | hdr[1] << 8);
    uint32_t len = get_u32(hdr + 4);
    const char *schema = lwp_schema(o);
    if (!schema || hdr[3] != 0 || hdr[2] > 1 || len > LWP_MAX_PAYLOAD)
        return -EPROTO;
    if ((hdr[2] == 1) != (strchr(schema, 'h') != NULL))
        return -EPROTO;
    *op = o;
    *payload_len = len;
    *nfds = hdr[2];
    return 0;
}

static bool utf8_ok(const uint8_t *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        uint8_t c = s[i];
        size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        if (c == 0 || len == 0 || i + len > n)
            return false;
        uint32_t cp = len == 1 ? c : len == 2 ? (c & 0x1Fu) : len == 3 ? (c & 0x0Fu) : (c & 0x07u);
        for (size_t k = 1; k < len; k++) {
            if ((s[i + k] & 0xC0) != 0x80)
                return false;
            cp = (cp << 6) | (s[i + k] & 0x3F);
        }
        if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) || cp > 0x10FFFF ||
            (cp >= 0xD800 && cp <= 0xDFFF))
            return false;
        i += len;
    }
    return true;
}

int lwp_decode(const uint8_t *data, size_t len, int fd, lwp_msg *out)
{
    uint16_t op;
    uint32_t payload;
    int nfds;
    lwp_msg_init(out, 0);
    if (len < LWP_HEADER_SIZE || lwp_peek_header(data, &op, &payload, &nfds) < 0 ||
        len != LWP_HEADER_SIZE + payload || (nfds == 1) != (fd >= 0)) {
        if (fd >= 0)
            close(fd);
        return -EPROTO;
    }
    out->op = op;
    out->fd = fd;
    const uint8_t *p = data + LWP_HEADER_SIZE, *end = p + payload;
    int n = 0;
    for (const char *s = lwp_schema(op); *s; s++) {
        switch (*s) {
        case 'u':
        case 'i':
            if (end - p < 4)
                goto bad;
            out->num[n++] = get_u32(p);
            p += 4;
            break;
        case 's': {
            if (end - p < 4)
                goto bad;
            uint32_t slen = get_u32(p);
            p += 4;
            if (slen > LWP_MAX_STRING || (uint32_t)(end - p) < slen || !utf8_ok(p, slen))
                goto bad;
            out->str = malloc(slen + 1);
            if (!out->str)
                goto bad;
            memcpy(out->str, p, slen);
            out->str[slen] = '\0';
            p += slen;
            break;
        }
        case 'r': {
            if (end - p < 4)
                goto bad;
            uint32_t count = get_u32(p);
            p += 4;
            if (count > LWP_MAX_RECTS || (uint32_t)(end - p) / 16 < count)
                goto bad;
            if (count) {
                out->rects = malloc(count * sizeof(lwp_rect));
                if (!out->rects)
                    goto bad;
                for (uint32_t i = 0; i < count; i++, p += 16) {
                    out->rects[i].x = (int32_t)get_u32(p);
                    out->rects[i].y = (int32_t)get_u32(p + 4);
                    out->rects[i].w = (int32_t)get_u32(p + 8);
                    out->rects[i].h = (int32_t)get_u32(p + 12);
                }
            }
            out->nrects = count;
            break;
        }
        case 'h':
            break;
        }
    }
    if (p != end)
        goto bad;
    return 0;
bad:
    lwp_msg_free(out);
    return -EPROTO;
}
