// SPDX-License-Identifier: MIT
// liblbus text form (docs/lbus.md §2): printing and parsing, for lbusctl, logs and tests.
#include "lbus_internal.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- printing ---------------- */

static int appendf(lbus_buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static int appendf(lbus_buf *b, const char *fmt, ...)
{
    char tmp[64];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0 || n >= (int)sizeof(tmp))
        return -EINVAL;
    return lbus_buf_append(b, tmp, (size_t)n);
}

static int print_string(lbus_buf *b, const char *s, size_t n)
{
    int rc = lbus_buf_append(b, "\"", 1);
    for (size_t i = 0; rc == 0 && i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"': rc = lbus_buf_append(b, "\\\"", 2); break;
        case '\\': rc = lbus_buf_append(b, "\\\\", 2); break;
        case '\n': rc = lbus_buf_append(b, "\\n", 2); break;
        case '\t': rc = lbus_buf_append(b, "\\t", 2); break;
        case '\r': rc = lbus_buf_append(b, "\\r", 2); break;
        default:
            if (c < 0x20 || c == 0x7F)
                rc = appendf(b, "\\u%04x", c);
            else
                rc = lbus_buf_append(b, &s[i], 1);
        }
    }
    return rc ? rc : lbus_buf_append(b, "\"", 1);
}

static int print_val(lbus_buf *b, const lbus_val *v, int depth)
{
    if (depth > LBUS_MAX_DEPTH)
        return -ELOOP;
    int rc = 0;
    switch (v->type) {
    case LBUS_NIL: return lbus_buf_append(b, "nil", 3);
    case LBUS_BOOL: return v->b ? lbus_buf_append(b, "true", 4) : lbus_buf_append(b, "false", 5);
    case LBUS_INT: return appendf(b, "%lld", (long long)v->i);
    case LBUS_UINT: return appendf(b, "%lluu", (unsigned long long)v->u);
    case LBUS_DOUBLE:
        if (isnan(v->d))
            return lbus_buf_append(b, "nan", 3);
        if (isinf(v->d))
            return v->d > 0 ? lbus_buf_append(b, "inf", 3) : lbus_buf_append(b, "-inf", 4);
        {
            char tmp[40];
            snprintf(tmp, sizeof(tmp), "%.17g", v->d);
            if (!strpbrk(tmp, ".eEn"))
                strcat(tmp, ".0"); // keep doubles distinguishable from ints
            return lbus_buf_append(b, tmp, strlen(tmp));
        }
    case LBUS_STRING: return print_string(b, v->str.ptr, v->str.len);
    case LBUS_BYTES:
        rc = lbus_buf_append(b, "bytes:", 6);
        for (uint32_t i = 0; rc == 0 && i < v->bytes.len; i++)
            rc = appendf(b, "%02x", v->bytes.ptr[i]);
        return rc;
    case LBUS_FD: return appendf(b, "fd:%d", v->fd);
    case LBUS_ARRAY:
        rc = lbus_buf_append(b, "[", 1);
        for (uint32_t i = 0; rc == 0 && i < v->arr.count; i++) {
            if (i)
                rc = lbus_buf_append(b, ", ", 2);
            if (rc == 0)
                rc = print_val(b, v->arr.items[i], depth + 1);
        }
        return rc ? rc : lbus_buf_append(b, "]", 1);
    case LBUS_MAP:
        rc = lbus_buf_append(b, "{", 1);
        for (uint32_t i = 0; rc == 0 && i < v->map.count; i++) {
            if (i)
                rc = lbus_buf_append(b, ", ", 2);
            if (rc == 0)
                rc = print_string(b, v->map.keys[i], strlen(v->map.keys[i]));
            if (rc == 0)
                rc = lbus_buf_append(b, ": ", 2);
            if (rc == 0)
                rc = print_val(b, v->map.vals[i], depth + 1);
        }
        return rc ? rc : lbus_buf_append(b, "}", 1);
    }
    return -EINVAL;
}

char *lbus_val_to_text(const lbus_val *v)
{
    lbus_buf b = { 0 };
    if (!v || print_val(&b, v, 0) < 0 || lbus_buf_append(&b, "", 1) < 0) {
        lbus_buf_free(&b);
        return NULL;
    }
    return (char *)b.data;
}

/* ---------------- parsing ---------------- */

typedef struct parser {
    const char *s;
    const char *p;
} parser;

static void skip_ws(parser *ps)
{
    while (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r')
        ps->p++;
}

static bool word(parser *ps, const char *w)
{
    size_t n = strlen(w);
    if (strncmp(ps->p, w, n) != 0)
        return false;
    char c = ps->p[n];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')
        return false;
    ps->p += n;
    return true;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int encode_utf8(lbus_buf *b, uint32_t cp)
{
    uint8_t t[4];
    size_t n;
    if (cp < 0x80) {
        t[0] = (uint8_t)cp;
        n = 1;
    } else if (cp < 0x800) {
        t[0] = (uint8_t)(0xC0 | (cp >> 6));
        t[1] = (uint8_t)(0x80 | (cp & 0x3F));
        n = 2;
    } else {
        t[0] = (uint8_t)(0xE0 | (cp >> 12));
        t[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        t[2] = (uint8_t)(0x80 | (cp & 0x3F));
        n = 3;
    }
    return lbus_buf_append(b, t, n);
}

/* Parses a quoted string into a malloc'd buffer. */
static int parse_string(parser *ps, char **out, size_t *outlen)
{
    if (*ps->p != '"')
        return -EINVAL;
    ps->p++;
    lbus_buf b = { 0 };
    int rc = 0;
    while (rc == 0) {
        char c = *ps->p;
        if (c == '\0') {
            rc = -EINVAL;
            break;
        }
        ps->p++;
        if (c == '"')
            break;
        if (c != '\\') {
            rc = lbus_buf_append(&b, &c, 1);
            continue;
        }
        char e = *ps->p++;
        switch (e) {
        case '"': rc = lbus_buf_append(&b, "\"", 1); break;
        case '\\': rc = lbus_buf_append(&b, "\\", 1); break;
        case 'n': rc = lbus_buf_append(&b, "\n", 1); break;
        case 't': rc = lbus_buf_append(&b, "\t", 1); break;
        case 'r': rc = lbus_buf_append(&b, "\r", 1); break;
        case 'u': {
            uint32_t cp = 0;
            for (int k = 0; k < 4; k++) {
                int h = hexval(ps->p[k]);
                if (h < 0) {
                    rc = -EINVAL;
                    break;
                }
                cp = cp * 16 + (uint32_t)h;
            }
            if (rc == 0 && (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF)))
                rc = -EINVAL;
            if (rc == 0) {
                ps->p += 4;
                rc = encode_utf8(&b, cp);
            }
            break;
        }
        default: rc = -EINVAL; break;
        }
    }
    if (rc == 0 && !lbus_utf8_valid(b.data ? b.data : (const uint8_t *)"", b.len))
        rc = -EILSEQ;
    if (rc == 0)
        rc = lbus_buf_append(&b, "", 1);
    if (rc < 0) {
        lbus_buf_free(&b);
        return rc;
    }
    *out = (char *)b.data;
    *outlen = b.len - 1;
    return 0;
}

static int parse_val(parser *ps, lbus_val **out, int depth);

static int parse_number(parser *ps, lbus_val **out)
{
    const char *start = ps->p;
    if (*ps->p == '-' || *ps->p == '+')
        ps->p++;
    if (word(ps, "inf")) {
        *out = lbus_double(*start == '-' ? -INFINITY : INFINITY);
        return *out ? 0 : -ENOMEM;
    }
    bool is_double = false;
    while ((*ps->p >= '0' && *ps->p <= '9') || *ps->p == '.' || *ps->p == 'e' || *ps->p == 'E' ||
           ((*ps->p == '-' || *ps->p == '+') && (ps->p[-1] == 'e' || ps->p[-1] == 'E'))) {
        if (*ps->p == '.' || *ps->p == 'e' || *ps->p == 'E')
            is_double = true;
        ps->p++;
    }
    size_t n = (size_t)(ps->p - start);
    if (n == 0 || n > 64)
        return -EINVAL;
    char tmp[65];
    memcpy(tmp, start, n);
    tmp[n] = '\0';
    char *end;
    errno = 0;
    if (is_double) {
        double d = strtod(tmp, &end);
        if (*end || errno)
            return -EINVAL;
        *out = lbus_double(d);
    } else if (*ps->p == 'u') {
        ps->p++;
        if (tmp[0] == '-')
            return -EINVAL;
        unsigned long long u = strtoull(tmp, &end, 10);
        if (*end || errno)
            return -EINVAL;
        *out = lbus_uint(u);
    } else {
        long long i = strtoll(tmp, &end, 10);
        if (*end || errno)
            return -EINVAL;
        *out = lbus_int(i);
    }
    return *out ? 0 : -ENOMEM;
}

static int parse_val(parser *ps, lbus_val **out, int depth)
{
    *out = NULL;
    if (depth > LBUS_MAX_DEPTH)
        return -ELOOP;
    skip_ws(ps);
    char c = *ps->p;
    if (word(ps, "nil"))
        *out = lbus_nil();
    else if (word(ps, "true"))
        *out = lbus_bool(true);
    else if (word(ps, "false"))
        *out = lbus_bool(false);
    else if (word(ps, "nan"))
        *out = lbus_double(NAN);
    else if (word(ps, "inf"))
        *out = lbus_double(INFINITY);
    else if (strncmp(ps->p, "bytes:", 6) == 0) {
        ps->p += 6;
        lbus_buf b = { 0 };
        while (hexval(ps->p[0]) >= 0 && hexval(ps->p[1]) >= 0) {
            uint8_t byte = (uint8_t)(hexval(ps->p[0]) * 16 + hexval(ps->p[1]));
            if (lbus_buf_append(&b, &byte, 1) < 0) {
                lbus_buf_free(&b);
                return -ENOMEM;
            }
            ps->p += 2;
        }
        if (hexval(ps->p[0]) >= 0) { // odd number of digits
            lbus_buf_free(&b);
            return -EINVAL;
        }
        *out = lbus_bytes(b.data, b.len);
        lbus_buf_free(&b);
    } else if (strncmp(ps->p, "fd:", 3) == 0) {
        return -EINVAL; // fds cannot be created from text
    } else if (c == '"') {
        char *s;
        size_t n;
        int rc = parse_string(ps, &s, &n);
        if (rc < 0)
            return rc;
        *out = lbus_string_n(s, n);
        free(s);
    } else if (c == '[') {
        ps->p++;
        lbus_val *a = lbus_array();
        if (!a)
            return -ENOMEM;
        skip_ws(ps);
        if (*ps->p == ']') {
            ps->p++;
        } else {
            for (;;) {
                lbus_val *item;
                int rc = parse_val(ps, &item, depth + 1);
                if (rc < 0 || (rc = lbus_array_append(a, item)) < 0) {
                    lbus_val_free(a);
                    return rc;
                }
                skip_ws(ps);
                if (*ps->p == ',') {
                    ps->p++;
                    continue;
                }
                if (*ps->p == ']') {
                    ps->p++;
                    break;
                }
                lbus_val_free(a);
                return -EINVAL;
            }
        }
        *out = a;
    } else if (c == '{') {
        ps->p++;
        lbus_val *m = lbus_map();
        if (!m)
            return -ENOMEM;
        skip_ws(ps);
        if (*ps->p == '}') {
            ps->p++;
        } else {
            for (;;) {
                skip_ws(ps);
                char *key;
                size_t klen;
                int rc = parse_string(ps, &key, &klen);
                if (rc < 0) {
                    lbus_val_free(m);
                    return rc;
                }
                skip_ws(ps);
                if (*ps->p != ':' || lbus_map_get(m, key) || klen > 4096) {
                    free(key);
                    lbus_val_free(m);
                    return -EINVAL;
                }
                ps->p++;
                lbus_val *item;
                rc = parse_val(ps, &item, depth + 1);
                if (rc < 0 || (rc = lbus_map_set(m, key, item)) < 0) {
                    free(key);
                    lbus_val_free(m);
                    return rc;
                }
                free(key);
                skip_ws(ps);
                if (*ps->p == ',') {
                    ps->p++;
                    continue;
                }
                if (*ps->p == '}') {
                    ps->p++;
                    break;
                }
                lbus_val_free(m);
                return -EINVAL;
            }
        }
        *out = m;
    } else if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.') {
        return parse_number(ps, out);
    } else {
        return -EINVAL;
    }
    return *out ? 0 : -ENOMEM;
}

int lbus_val_from_text(const char *text, lbus_val **out, const char **err_pos)
{
    parser ps = { text, text };
    int rc = parse_val(&ps, out, 0);
    if (rc == 0) {
        skip_ws(&ps);
        if (*ps.p != '\0') {
            lbus_val_free(*out);
            *out = NULL;
            rc = -EINVAL;
        }
    }
    if (rc < 0 && err_pos)
        *err_pos = ps.p;
    return rc;
}
