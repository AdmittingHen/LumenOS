// SPDX-License-Identifier: MIT
// liblbus binary value codec (docs/lbus.md §2).
#include "lbus_internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int lbus_buf_reserve(lbus_buf *b, size_t extra)
{
    if (b->len + extra <= b->cap)
        return 0;
    if (b->len + extra > LBUS_MAX_MSG + LBUS_HEADER_SIZE + 4096)
        return -E2BIG;
    size_t ncap = b->cap ? b->cap : 256;
    while (ncap < b->len + extra)
        ncap *= 2;
    uint8_t *n = realloc(b->data, ncap);
    if (!n)
        return -ENOMEM;
    b->data = n;
    b->cap = ncap;
    return 0;
}

int lbus_buf_append(lbus_buf *b, const void *p, size_t n)
{
    int rc = lbus_buf_reserve(b, n);
    if (rc < 0)
        return rc;
    if (n)
        memcpy(b->data + b->len, p, n);
    b->len += n;
    return 0;
}

void lbus_buf_free(lbus_buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

bool lbus_utf8_valid(const uint8_t *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t c = s[i];
        if (c == 0)
            return false;
        if (c < 0x80) {
            i++;
            continue;
        }
        size_t len;
        uint32_t cp;
        if ((c & 0xE0) == 0xC0) {
            len = 2;
            cp = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            len = 3;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            len = 4;
            cp = c & 0x07;
        } else {
            return false;
        }
        if (i + len > n)
            return false;
        for (size_t k = 1; k < len; k++) {
            if ((s[i + k] & 0xC0) != 0x80)
                return false;
            cp = (cp << 6) | (s[i + k] & 0x3F);
        }
        if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) ||
            cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return false;
        i += len;
    }
    return true;
}

static int put_u32(lbus_buf *b, uint32_t v)
{
    uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    return lbus_buf_append(b, t, 4);
}

static int put_u64(lbus_buf *b, uint64_t v)
{
    uint8_t t[8];
    for (int i = 0; i < 8; i++)
        t[i] = (uint8_t)(v >> (8 * i));
    return lbus_buf_append(b, t, 8);
}

static int encode(const lbus_val *v, lbus_buf *b, int *fds, int *nfds, int depth)
{
    if (!v)
        return -EINVAL;
    if (depth > LBUS_MAX_DEPTH)
        return -ELOOP;
    uint8_t tag = (uint8_t)v->type;
    int rc = lbus_buf_append(b, &tag, 1);
    if (rc < 0)
        return rc;
    switch (v->type) {
    case LBUS_NIL:
        return 0;
    case LBUS_BOOL: {
        uint8_t x = v->b ? 1 : 0;
        return lbus_buf_append(b, &x, 1);
    }
    case LBUS_INT:
        return put_u64(b, (uint64_t)v->i);
    case LBUS_UINT:
        return put_u64(b, v->u);
    case LBUS_DOUBLE: {
        uint64_t bits;
        memcpy(&bits, &v->d, 8);
        return put_u64(b, bits);
    }
    case LBUS_STRING:
        if (!lbus_utf8_valid((const uint8_t *)v->str.ptr, v->str.len))
            return -EILSEQ;
        if ((rc = put_u32(b, v->str.len)) < 0)
            return rc;
        return lbus_buf_append(b, v->str.ptr, v->str.len);
    case LBUS_BYTES:
        if ((rc = put_u32(b, v->bytes.len)) < 0)
            return rc;
        return lbus_buf_append(b, v->bytes.ptr, v->bytes.len);
    case LBUS_FD:
        if (!fds || !nfds || *nfds >= LBUS_MAX_FDS || v->fd < 0)
            return -EBADF;
        fds[*nfds] = v->fd;
        return put_u32(b, (uint32_t)(*nfds)++);
    case LBUS_ARRAY:
        if ((rc = put_u32(b, v->arr.count)) < 0)
            return rc;
        for (uint32_t i = 0; i < v->arr.count; i++)
            if ((rc = encode(v->arr.items[i], b, fds, nfds, depth + 1)) < 0)
                return rc;
        return 0;
    case LBUS_MAP:
        if ((rc = put_u32(b, v->map.count)) < 0)
            return rc;
        for (uint32_t i = 0; i < v->map.count; i++) {
            size_t klen = strlen(v->map.keys[i]);
            if (klen > 4096)
                return -E2BIG;
            if (!lbus_utf8_valid((const uint8_t *)v->map.keys[i], klen))
                return -EILSEQ;
            if ((rc = put_u32(b, (uint32_t)klen)) < 0 || (rc = lbus_buf_append(b, v->map.keys[i], klen)) < 0)
                return rc;
            if ((rc = encode(v->map.vals[i], b, fds, nfds, depth + 1)) < 0)
                return rc;
        }
        return 0;
    }
    return -EINVAL;
}

int lbus_encode(const lbus_val *v, lbus_buf *out, int *fds, int *nfds)
{
    size_t start = out->len;
    int start_fds = nfds ? *nfds : 0;
    int rc = encode(v, out, fds, nfds, 0);
    if (rc < 0) {
        out->len = start;
        if (nfds)
            *nfds = start_fds;
    }
    return rc;
}

/* ---------------- decoding ---------------- */

typedef struct reader {
    const uint8_t *p;
    size_t len, pos;
    int *fds;
    int nfds;
    bool *fd_used;
} reader;

static int get(reader *r, void *dst, size_t n)
{
    if (r->len - r->pos < n)
        return -EBADMSG;
    memcpy(dst, r->p + r->pos, n);
    r->pos += n;
    return 0;
}

static int get_u32(reader *r, uint32_t *v)
{
    uint8_t t[4];
    if (get(r, t, 4) < 0)
        return -EBADMSG;
    *v = (uint32_t)t[0] | (uint32_t)t[1] << 8 | (uint32_t)t[2] << 16 | (uint32_t)t[3] << 24;
    return 0;
}

static int get_u64(reader *r, uint64_t *v)
{
    uint8_t t[8];
    if (get(r, t, 8) < 0)
        return -EBADMSG;
    *v = 0;
    for (int i = 7; i >= 0; i--)
        *v = (*v << 8) | t[i];
    return 0;
}

static int decode(reader *r, lbus_val **out, int depth)
{
    *out = NULL;
    if (depth > LBUS_MAX_DEPTH)
        return -EBADMSG;
    uint8_t tag;
    if (get(r, &tag, 1) < 0)
        return -EBADMSG;
    lbus_val *v = NULL;
    uint64_t u64;
    uint32_t n;
    switch (tag) {
    case LBUS_NIL:
        v = lbus_nil();
        break;
    case LBUS_BOOL: {
        uint8_t b;
        if (get(r, &b, 1) < 0 || b > 1)
            return -EBADMSG;
        v = lbus_bool(b);
        break;
    }
    case LBUS_INT:
        if (get_u64(r, &u64) < 0)
            return -EBADMSG;
        v = lbus_int((int64_t)u64);
        break;
    case LBUS_UINT:
        if (get_u64(r, &u64) < 0)
            return -EBADMSG;
        v = lbus_uint(u64);
        break;
    case LBUS_DOUBLE: {
        if (get_u64(r, &u64) < 0)
            return -EBADMSG;
        double d;
        memcpy(&d, &u64, 8);
        v = lbus_double(d);
        break;
    }
    case LBUS_STRING:
    case LBUS_BYTES:
        if (get_u32(r, &n) < 0 || n > LBUS_MAX_MSG || r->len - r->pos < n)
            return -EBADMSG;
        if (tag == LBUS_STRING) {
            if (!lbus_utf8_valid(r->p + r->pos, n))
                return -EBADMSG;
            v = lbus_string_n((const char *)r->p + r->pos, n);
        } else {
            v = lbus_bytes(r->p + r->pos, n);
        }
        r->pos += n;
        break;
    case LBUS_FD: {
        if (get_u32(r, &n) < 0 || !r->fds || n >= (uint32_t)r->nfds || r->fd_used[n])
            return -EBADMSG;
        r->fd_used[n] = true;
        v = lbus_fd(r->fds[n]);
        if (!v)
            return -ENOMEM;
        break;
    }
    case LBUS_ARRAY: {
        // Each element needs at least one byte, so a count larger than what is left is invalid.
        if (get_u32(r, &n) < 0 || n > LBUS_MAX_ELEMENTS || n > r->len - r->pos)
            return -EBADMSG;
        v = lbus_array();
        if (!v)
            return -ENOMEM;
        for (uint32_t i = 0; i < n; i++) {
            lbus_val *item;
            int rc = decode(r, &item, depth + 1);
            if (rc < 0 || (rc = lbus_array_append(v, item)) < 0) {
                lbus_val_free(v);
                return rc;
            }
        }
        break;
    }
    case LBUS_MAP: {
        if (get_u32(r, &n) < 0 || n > LBUS_MAX_MAP || n > (r->len - r->pos) / 5)
            return -EBADMSG;
        v = lbus_map();
        if (!v)
            return -ENOMEM;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t klen;
            if (get_u32(r, &klen) < 0 || klen > 4096 || r->len - r->pos < klen ||
                !lbus_utf8_valid(r->p + r->pos, klen)) {
                lbus_val_free(v);
                return -EBADMSG;
            }
            char key[4097];
            memcpy(key, r->p + r->pos, klen);
            key[klen] = '\0';
            r->pos += klen;
            if (lbus_map_get(v, key)) { // duplicate keys are invalid
                lbus_val_free(v);
                return -EBADMSG;
            }
            lbus_val *item;
            int rc = decode(r, &item, depth + 1);
            if (rc < 0 || (rc = lbus_map_set(v, key, item)) < 0) {
                lbus_val_free(v);
                return rc;
            }
        }
        break;
    }
    default:
        return -EBADMSG;
    }
    if (!v)
        return -ENOMEM;
    *out = v;
    return 0;
}

int lbus_decode(const uint8_t *data, size_t len, size_t *consumed, int *fds, int nfds, bool *fd_used,
                lbus_val **out)
{
    reader r = { data, len, 0, fds, nfds, fd_used };
    int rc = decode(&r, out, 0);
    if (rc == 0 && consumed)
        *consumed = r.pos;
    return rc;
}
