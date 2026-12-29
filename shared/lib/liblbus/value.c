// SPDX-License-Identifier: MIT
// liblbus values: construction, containers, copying, comparison, pack/unpack, name validation.
#define _GNU_SOURCE
#include "lbus_internal.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static lbus_val *val_new(lbus_type t)
{
    lbus_val *v = calloc(1, sizeof(*v));
    if (v)
        v->type = t;
    return v;
}

lbus_val *lbus_nil(void) { return val_new(LBUS_NIL); }

lbus_val *lbus_bool(bool b)
{
    lbus_val *v = val_new(LBUS_BOOL);
    if (v)
        v->b = b;
    return v;
}

lbus_val *lbus_int(int64_t i)
{
    lbus_val *v = val_new(LBUS_INT);
    if (v)
        v->i = i;
    return v;
}

lbus_val *lbus_uint(uint64_t u)
{
    lbus_val *v = val_new(LBUS_UINT);
    if (v)
        v->u = u;
    return v;
}

lbus_val *lbus_double(double d)
{
    lbus_val *v = val_new(LBUS_DOUBLE);
    if (v)
        v->d = d;
    return v;
}

lbus_val *lbus_string_n(const char *s, size_t n)
{
    if (n > LBUS_MAX_MSG)
        return NULL;
    lbus_val *v = val_new(LBUS_STRING);
    if (!v)
        return NULL;
    v->str.ptr = malloc(n + 1);
    if (!v->str.ptr) {
        free(v);
        return NULL;
    }
    if (n)
        memcpy(v->str.ptr, s, n);
    v->str.ptr[n] = '\0';
    v->str.len = (uint32_t)n;
    return v;
}

lbus_val *lbus_string(const char *s) { return lbus_string_n(s ? s : "", s ? strlen(s) : 0); }

lbus_val *lbus_bytes(const void *p, size_t n)
{
    if (n > LBUS_MAX_MSG)
        return NULL;
    lbus_val *v = val_new(LBUS_BYTES);
    if (!v)
        return NULL;
    v->bytes.ptr = malloc(n ? n : 1);
    if (!v->bytes.ptr) {
        free(v);
        return NULL;
    }
    if (n)
        memcpy(v->bytes.ptr, p, n);
    v->bytes.len = (uint32_t)n;
    return v;
}

lbus_val *lbus_array(void) { return val_new(LBUS_ARRAY); }
lbus_val *lbus_map(void) { return val_new(LBUS_MAP); }

lbus_val *lbus_fd(int fd)
{
    lbus_val *v = val_new(LBUS_FD);
    if (v)
        v->fd = fd;
    else if (fd >= 0)
        close(fd);
    return v;
}

int lbus_array_append(lbus_val *arr, lbus_val *item)
{
    if (!arr || arr->type != LBUS_ARRAY || !item) {
        lbus_val_free(item);
        return -EINVAL;
    }
    if (arr->arr.count >= LBUS_MAX_ELEMENTS) {
        lbus_val_free(item);
        return -E2BIG;
    }
    if (arr->arr.count == arr->arr.cap) {
        uint32_t ncap = arr->arr.cap ? arr->arr.cap * 2 : 4;
        lbus_val **n = realloc(arr->arr.items, ncap * sizeof(*n));
        if (!n) {
            lbus_val_free(item);
            return -ENOMEM;
        }
        arr->arr.items = n;
        arr->arr.cap = ncap;
    }
    arr->arr.items[arr->arr.count++] = item;
    return 0;
}

int lbus_map_set(lbus_val *map, const char *key, lbus_val *val)
{
    if (!map || map->type != LBUS_MAP || !key || !val) {
        lbus_val_free(val);
        return -EINVAL;
    }
    for (uint32_t i = 0; i < map->map.count; i++) {
        if (strcmp(map->map.keys[i], key) == 0) {
            lbus_val_free(map->map.vals[i]);
            map->map.vals[i] = val;
            return 0;
        }
    }
    if (map->map.count >= LBUS_MAX_MAP) {
        lbus_val_free(val);
        return -E2BIG;
    }
    if (map->map.count == map->map.cap) {
        uint32_t ncap = map->map.cap ? map->map.cap * 2 : 4;
        char **nk = realloc(map->map.keys, ncap * sizeof(*nk));
        if (!nk) {
            lbus_val_free(val);
            return -ENOMEM;
        }
        map->map.keys = nk;
        lbus_val **nv = realloc(map->map.vals, ncap * sizeof(*nv));
        if (!nv) {
            lbus_val_free(val);
            return -ENOMEM;
        }
        map->map.vals = nv;
        map->map.cap = ncap;
    }
    char *k = strdup(key);
    if (!k) {
        lbus_val_free(val);
        return -ENOMEM;
    }
    map->map.keys[map->map.count] = k;
    map->map.vals[map->map.count] = val;
    map->map.count++;
    return 0;
}

lbus_val *lbus_map_get(const lbus_val *map, const char *key)
{
    if (!map || map->type != LBUS_MAP || !key)
        return NULL;
    for (uint32_t i = 0; i < map->map.count; i++)
        if (strcmp(map->map.keys[i], key) == 0)
            return map->map.vals[i];
    return NULL;
}

lbus_val *lbus_array_get(const lbus_val *arr, uint32_t index)
{
    if (!arr || arr->type != LBUS_ARRAY || index >= arr->arr.count)
        return NULL;
    return arr->arr.items[index];
}

void lbus_val_free(lbus_val *v)
{
    if (!v)
        return;
    switch (v->type) {
    case LBUS_STRING:
        free(v->str.ptr);
        break;
    case LBUS_BYTES:
        free(v->bytes.ptr);
        break;
    case LBUS_ARRAY:
        for (uint32_t i = 0; i < v->arr.count; i++)
            lbus_val_free(v->arr.items[i]);
        free(v->arr.items);
        break;
    case LBUS_MAP:
        for (uint32_t i = 0; i < v->map.count; i++) {
            free(v->map.keys[i]);
            lbus_val_free(v->map.vals[i]);
        }
        free(v->map.keys);
        free(v->map.vals);
        break;
    case LBUS_FD:
        if (v->fd >= 0)
            close(v->fd);
        break;
    default:
        break;
    }
    free(v);
}

lbus_val *lbus_val_dup(const lbus_val *v)
{
    if (!v)
        return NULL;
    switch (v->type) {
    case LBUS_NIL: return lbus_nil();
    case LBUS_BOOL: return lbus_bool(v->b);
    case LBUS_INT: return lbus_int(v->i);
    case LBUS_UINT: return lbus_uint(v->u);
    case LBUS_DOUBLE: return lbus_double(v->d);
    case LBUS_STRING: return lbus_string_n(v->str.ptr, v->str.len);
    case LBUS_BYTES: return lbus_bytes(v->bytes.ptr, v->bytes.len);
    case LBUS_FD: {
        int fd = v->fd >= 0 ? fcntl_dupfd_cloexec(v->fd) : -1;
        if (v->fd >= 0 && fd < 0)
            return NULL;
        return lbus_fd(fd);
    }
    case LBUS_ARRAY: {
        lbus_val *a = lbus_array();
        for (uint32_t i = 0; a && i < v->arr.count; i++) {
            lbus_val *c = lbus_val_dup(v->arr.items[i]);
            if (!c || lbus_array_append(a, c) < 0) {
                lbus_val_free(a);
                return NULL;
            }
        }
        return a;
    }
    case LBUS_MAP: {
        lbus_val *m = lbus_map();
        for (uint32_t i = 0; m && i < v->map.count; i++) {
            lbus_val *c = lbus_val_dup(v->map.vals[i]);
            if (!c || lbus_map_set(m, v->map.keys[i], c) < 0) {
                lbus_val_free(m);
                return NULL;
            }
        }
        return m;
    }
    }
    return NULL;
}

bool lbus_val_equal(const lbus_val *a, const lbus_val *b)
{
    if (!a || !b)
        return a == b;
    if (a->type != b->type)
        return false;
    switch (a->type) {
    case LBUS_NIL: return true;
    case LBUS_BOOL: return a->b == b->b;
    case LBUS_INT: return a->i == b->i;
    case LBUS_UINT: return a->u == b->u;
    case LBUS_DOUBLE: return memcmp(&a->d, &b->d, sizeof(double)) == 0 || a->d == b->d;
    case LBUS_STRING: return a->str.len == b->str.len && memcmp(a->str.ptr, b->str.ptr, a->str.len) == 0;
    case LBUS_BYTES: return a->bytes.len == b->bytes.len && memcmp(a->bytes.ptr, b->bytes.ptr, a->bytes.len) == 0;
    case LBUS_FD: return a->fd == b->fd;
    case LBUS_ARRAY:
        if (a->arr.count != b->arr.count)
            return false;
        for (uint32_t i = 0; i < a->arr.count; i++)
            if (!lbus_val_equal(a->arr.items[i], b->arr.items[i]))
                return false;
        return true;
    case LBUS_MAP:
        if (a->map.count != b->map.count)
            return false;
        for (uint32_t i = 0; i < a->map.count; i++)
            if (!lbus_val_equal(a->map.vals[i], lbus_map_get(b, a->map.keys[i])))
                return false;
        return true;
    }
    return false;
}

const char *lbus_val_str(const lbus_val *v, const char *dflt)
{
    return v && v->type == LBUS_STRING ? v->str.ptr : dflt;
}

int64_t lbus_val_int(const lbus_val *v, int64_t dflt)
{
    if (v && v->type == LBUS_INT)
        return v->i;
    if (v && v->type == LBUS_UINT && v->u <= INT64_MAX)
        return (int64_t)v->u;
    return dflt;
}

uint64_t lbus_val_uint(const lbus_val *v, uint64_t dflt)
{
    if (v && v->type == LBUS_UINT)
        return v->u;
    if (v && v->type == LBUS_INT && v->i >= 0)
        return (uint64_t)v->i;
    return dflt;
}

bool lbus_val_bool(const lbus_val *v, bool dflt) { return v && v->type == LBUS_BOOL ? v->b : dflt; }

double lbus_val_double(const lbus_val *v, double dflt)
{
    if (!v)
        return dflt;
    if (v->type == LBUS_DOUBLE)
        return v->d;
    if (v->type == LBUS_INT)
        return (double)v->i;
    if (v->type == LBUS_UINT)
        return (double)v->u;
    return dflt;
}

/* ---------------- pack / unpack ---------------- */

lbus_val *lbus_pack(const char *sig, ...)
{
    lbus_val *arr = lbus_array();
    if (!arr)
        return NULL;
    va_list ap;
    va_start(ap, sig);
    bool ok = true;
    for (const char *p = sig; *p; p++) {
        lbus_val *v = NULL;
        switch (*p) {
        case 'n': v = lbus_nil(); break;
        case 'b': v = lbus_bool(va_arg(ap, int) != 0); break;
        case 'i': v = lbus_int(va_arg(ap, int64_t)); break;
        case 'u': v = lbus_uint(va_arg(ap, uint64_t)); break;
        case 'd': v = lbus_double(va_arg(ap, double)); break;
        case 's': v = lbus_string(va_arg(ap, const char *)); break;
        case 'y': {
            const void *ptr = va_arg(ap, const void *);
            size_t n = va_arg(ap, size_t);
            v = lbus_bytes(ptr, n);
            break;
        }
        case 'h': v = lbus_fd(va_arg(ap, int)); break;
        case 'v':
        case 'a':
        case 'm': {
            v = va_arg(ap, lbus_val *);
            if (v && *p != 'v' && v->type != (lbus_type)*p) {
                lbus_val_free(v);
                v = NULL;
            }
            break;
        }
        default: break;
        }
        if (!v || lbus_array_append(arr, v) < 0) {
            ok = false;
            break;
        }
    }
    va_end(ap);
    if (!ok) {
        lbus_val_free(arr);
        return NULL;
    }
    return arr;
}

bool lbus_sig_match(const lbus_val *args, const char *sig)
{
    if (!sig)
        sig = "";
    uint32_t n = (uint32_t)strlen(sig);
    if (!args)
        return n == 0;
    if (args->type != LBUS_ARRAY || args->arr.count != n)
        return false;
    for (uint32_t i = 0; i < n; i++)
        if (sig[i] != 'v' && (char)args->arr.items[i]->type != sig[i])
            return false;
    return true;
}

int lbus_unpack(const lbus_val *args, const char *sig, ...)
{
    if (!lbus_sig_match(args, sig))
        return -EINVAL;
    va_list ap;
    va_start(ap, sig);
    for (uint32_t i = 0; sig[i]; i++) {
        const lbus_val *v = args->arr.items[i];
        switch (sig[i]) {
        case 'n': break;
        case 'b': *va_arg(ap, bool *) = v->b; break;
        case 'i': *va_arg(ap, int64_t *) = v->i; break;
        case 'u': *va_arg(ap, uint64_t *) = v->u; break;
        case 'd': *va_arg(ap, double *) = v->d; break;
        case 's': *va_arg(ap, const char **) = v->str.ptr; break;
        case 'y':
            *va_arg(ap, const uint8_t **) = v->bytes.ptr;
            *va_arg(ap, uint32_t *) = v->bytes.len;
            break;
        case 'h': *va_arg(ap, int *) = v->fd; break;
        default: *va_arg(ap, const lbus_val **) = v; break;
        }
    }
    va_end(ap);
    return 0;
}

/* ---------------- names ---------------- */

static bool ident_start(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
static bool ident_char(char c) { return ident_start(c) || (c >= '0' && c <= '9'); }

static bool dotted(const char *s, bool allow_dash)
{
    if (!s)
        return false;
    size_t len = strlen(s);
    if (len == 0 || len > 255)
        return false;
    int elems = 0;
    const char *p = s;
    for (;;) {
        if (!ident_start(*p))
            return false;
        p++;
        while (ident_char(*p) || (allow_dash && *p == '-'))
            p++;
        elems++;
        if (*p == '\0')
            break;
        if (*p != '.')
            return false;
        p++;
    }
    return elems >= 2;
}

bool lbus_valid_well_known_name(const char *s) { return dotted(s, true); }
bool lbus_valid_interface(const char *s) { return dotted(s, false); }

bool lbus_valid_unique_name(const char *s)
{
    if (!s || s[0] != ':' || strlen(s) > 255)
        return false;
    const char *p = s + 1;
    int parts = 0;
    for (;;) {
        if (!(*p >= '0' && *p <= '9'))
            return false;
        while (*p >= '0' && *p <= '9')
            p++;
        parts++;
        if (!*p)
            break;
        if (*p != '.')
            return false;
        p++;
    }
    return parts >= 2;
}

bool lbus_valid_bus_name(const char *s) { return lbus_valid_unique_name(s) || lbus_valid_well_known_name(s); }

bool lbus_valid_member(const char *s)
{
    if (!s || !ident_start(*s) || strlen(s) > 255)
        return false;
    for (const char *p = s; *p; p++)
        if (!ident_char(*p))
            return false;
    return true;
}

bool lbus_valid_path(const char *s)
{
    if (!s || s[0] != '/' || strlen(s) > 1024)
        return false;
    if (s[1] == '\0')
        return true;
    const char *p = s + 1;
    for (;;) {
        if (!ident_char(*p))
            return false;
        while (ident_char(*p))
            p++;
        if (!*p)
            return true;
        if (*p != '/')
            return false;
        p++;
    }
}
