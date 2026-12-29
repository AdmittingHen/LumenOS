// SPDX-License-Identifier: MIT
// libconf: INI-style configuration parsing, editing and writing. See lumen/conf.h.
#define _GNU_SOURCE
#include <lumen/conf.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct entry {
    char *key, *value;
} entry;

typedef struct section {
    char *name;
    entry *entries;
    size_t count, cap;
} section;

struct conf_doc {
    section *sections;
    size_t count, cap;
};

conf_doc *conf_new(void) { return calloc(1, sizeof(conf_doc)); }

void conf_free(conf_doc *d)
{
    if (!d)
        return;
    for (size_t i = 0; i < d->count; i++) {
        for (size_t k = 0; k < d->sections[i].count; k++) {
            free(d->sections[i].entries[k].key);
            free(d->sections[i].entries[k].value);
        }
        free(d->sections[i].entries);
        free(d->sections[i].name);
    }
    free(d->sections);
    free(d);
}

static section *find_section(const conf_doc *d, const char *name)
{
    for (size_t i = 0; i < d->count; i++)
        if (strcmp(d->sections[i].name, name) == 0)
            return &d->sections[i];
    return NULL;
}

static section *get_section(conf_doc *d, const char *name)
{
    section *s = find_section(d, name);
    if (s)
        return s;
    if (d->count == d->cap) {
        size_t ncap = d->cap ? d->cap * 2 : 4;
        section *n = realloc(d->sections, ncap * sizeof(*n));
        if (!n)
            return NULL;
        d->sections = n;
        d->cap = ncap;
    }
    s = &d->sections[d->count];
    memset(s, 0, sizeof(*s));
    if (!(s->name = strdup(name)))
        return NULL;
    d->count++;
    return s;
}

int conf_set(conf_doc *d, const char *sec, const char *key, const char *value)
{
    section *s = get_section(d, sec ? sec : "");
    if (!s)
        return -ENOMEM;
    char *v = strdup(value ? value : "");
    if (!v)
        return -ENOMEM;
    for (size_t i = 0; i < s->count; i++) {
        if (strcmp(s->entries[i].key, key) == 0) {
            free(s->entries[i].value);
            s->entries[i].value = v;
            return 0;
        }
    }
    if (s->count == s->cap) {
        size_t ncap = s->cap ? s->cap * 2 : 8;
        entry *n = realloc(s->entries, ncap * sizeof(*n));
        if (!n) {
            free(v);
            return -ENOMEM;
        }
        s->entries = n;
        s->cap = ncap;
    }
    if (!(s->entries[s->count].key = strdup(key))) {
        free(v);
        return -ENOMEM;
    }
    s->entries[s->count++].value = v;
    return 0;
}

int conf_remove(conf_doc *d, const char *sec, const char *key)
{
    section *s = find_section(d, sec ? sec : "");
    for (size_t i = 0; s && i < s->count; i++) {
        if (strcmp(s->entries[i].key, key) == 0) {
            free(s->entries[i].key);
            free(s->entries[i].value);
            memmove(&s->entries[i], &s->entries[i + 1], (s->count - i - 1) * sizeof(entry));
            s->count--;
            return 0;
        }
    }
    return -ENOENT;
}

static void set_err(char **err, const char *name, int line, const char *fmt, ...)
{
    if (!err)
        return;
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (asprintf(err, "%s:%d: %s", name ? name : "<string>", line, msg) < 0)
        *err = NULL;
}

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r'))
        *--e = '\0';
    return s;
}

/* Parses a double-quoted value in place. Returns 0, or -1 on error. */
static int unquote(char *s, char **out)
{
    char *w = s, *r = s + 1;
    for (;;) {
        char c = *r++;
        if (c == '\0')
            return -1;
        if (c == '"')
            break;
        if (c == '\\') {
            char e = *r++;
            switch (e) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case '\\': c = '\\'; break;
            case '"': c = '"'; break;
            default: return -1;
            }
        }
        *w++ = c;
    }
    char *rest = trim(r);
    if (*rest && *rest != '#' && *rest != ';')
        return -1;
    *w = '\0';
    *out = s;
    return 0;
}

conf_doc *conf_parse_string(const char *text, const char *name, char **err)
{
    if (err)
        *err = NULL;
    conf_doc *d = conf_new();
    char *buf = strdup(text ? text : "");
    if (!d || !buf) {
        conf_free(d);
        free(buf);
        return NULL;
    }
    char cur[512] = "";
    int lineno = 0;
    char *save = NULL;
    // strtok_r skips empty lines, so count newlines manually instead.
    for (char *line = buf; line; ) {
        char *nl = strchr(line, '\n');
        if (nl)
            *nl = '\0';
        lineno++;
        (void)save;
        char *l = trim(line);
        if (*l == '\0' || *l == '#' || *l == ';')
            goto next;
        if (*l == '[') {
            char *end = strrchr(l, ']');
            if (!end || trim(end + 1)[0] != '\0') {
                set_err(err, name, lineno, "malformed section header");
                goto fail;
            }
            *end = '\0';
            char *sec = trim(l + 1);
            if (!*sec || strlen(sec) >= sizeof(cur)) {
                set_err(err, name, lineno, "empty or too long section name");
                goto fail;
            }
            strcpy(cur, sec);
            if (!get_section(d, cur))
                goto oom;
            goto next;
        }
        char *eq = strchr(l, '=');
        if (!eq) {
            set_err(err, name, lineno, "expected 'key = value'");
            goto fail;
        }
        *eq = '\0';
        char *key = trim(l), *value = trim(eq + 1);
        if (!*key) {
            set_err(err, name, lineno, "empty key");
            goto fail;
        }
        for (char *k = key; *k; k++) {
            if (*k == ' ' || *k == '\t' || *k == '[' || *k == ']') {
                set_err(err, name, lineno, "invalid character in key '%s'", key);
                goto fail;
            }
        }
        if (*value == '"' && unquote(value, &value) < 0) {
            set_err(err, name, lineno, "malformed quoted value");
            goto fail;
        }
        if (conf_set(d, cur, key, value) < 0)
            goto oom;
    next:
        line = nl ? nl + 1 : NULL;
    }
    free(buf);
    return d;
oom:
    set_err(err, name, lineno, "out of memory");
fail:
    free(buf);
    conf_free(d);
    return NULL;
}

conf_doc *conf_parse_file(const char *path, char **err)
{
    if (err)
        *err = NULL;
    FILE *f = fopen(path, "rb");
    if (!f) {
        set_err(err, path, 0, "%s", strerror(errno));
        return NULL;
    }
    char *data = NULL;
    size_t len = 0, cap = 0;
    for (;;) {
        if (len + 4096 + 1 > cap) {
            cap = cap ? cap * 2 : 8192;
            if (cap > 4 * 1024 * 1024) {
                set_err(err, path, 0, "file too large");
                free(data);
                fclose(f);
                return NULL;
            }
            char *n = realloc(data, cap);
            if (!n) {
                free(data);
                fclose(f);
                return NULL;
            }
            data = n;
        }
        size_t n = fread(data + len, 1, 4096, f);
        len += n;
        if (n < 4096)
            break;
    }
    fclose(f);
    data[len] = '\0';
    if (memchr(data, '\0', len)) {
        set_err(err, path, 0, "file contains NUL bytes");
        free(data);
        return NULL;
    }
    conf_doc *d = conf_parse_string(data, path, err);
    free(data);
    return d;
}

const char *conf_get(const conf_doc *d, const char *sec, const char *key)
{
    const section *s = d ? find_section(d, sec ? sec : "") : NULL;
    for (size_t i = 0; s && i < s->count; i++)
        if (strcmp(s->entries[i].key, key) == 0)
            return s->entries[i].value;
    return NULL;
}

const char *conf_get_default(const conf_doc *d, const char *sec, const char *key, const char *dflt)
{
    const char *v = conf_get(d, sec, key);
    return v ? v : dflt;
}

bool conf_get_bool(const conf_doc *d, const char *sec, const char *key, bool dflt)
{
    const char *v = conf_get(d, sec, key);
    if (!v)
        return dflt;
    if (!strcasecmp(v, "true") || !strcasecmp(v, "yes") || !strcasecmp(v, "on") || !strcmp(v, "1"))
        return true;
    if (!strcasecmp(v, "false") || !strcasecmp(v, "no") || !strcasecmp(v, "off") || !strcmp(v, "0"))
        return false;
    return dflt;
}

int64_t conf_get_int(const conf_doc *d, const char *sec, const char *key, int64_t dflt)
{
    const char *v = conf_get(d, sec, key);
    if (!v || !*v)
        return dflt;
    char *end;
    errno = 0;
    long long n = strtoll(v, &end, 0);
    return (*end || errno) ? dflt : (int64_t)n;
}

bool conf_has_section(const conf_doc *d, const char *sec) { return d && find_section(d, sec); }
size_t conf_section_count(const conf_doc *d) { return d ? d->count : 0; }
const char *conf_section_name(const conf_doc *d, size_t i) { return d && i < d->count ? d->sections[i].name : NULL; }

size_t conf_key_count(const conf_doc *d, const char *sec)
{
    const section *s = d ? find_section(d, sec ? sec : "") : NULL;
    return s ? s->count : 0;
}

const char *conf_key_name(const conf_doc *d, const char *sec, size_t i)
{
    const section *s = d ? find_section(d, sec ? sec : "") : NULL;
    return s && i < s->count ? s->entries[i].key : NULL;
}

static bool needs_quotes(const char *v)
{
    if (!*v)
        return false;
    if (v[0] == ' ' || v[0] == '\t' || v[0] == '"' || v[0] == '#' || v[0] == ';')
        return true;
    size_t n = strlen(v);
    if (v[n - 1] == ' ' || v[n - 1] == '\t')
        return true;
    return strpbrk(v, "\n\t\\\r") != NULL;
}

char *conf_to_string(const conf_doc *d)
{
    char *out = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&out, &len);
    if (!f)
        return NULL;
    for (size_t i = 0; i < d->count; i++) {
        const section *s = &d->sections[i];
        if (s->name[0])
            fprintf(f, "%s[%s]\n", ftell(f) ? "\n" : "", s->name);
        for (size_t k = 0; k < s->count; k++) {
            const char *v = s->entries[k].value;
            if (!needs_quotes(v)) {
                fprintf(f, "%s = %s\n", s->entries[k].key, v);
                continue;
            }
            fprintf(f, "%s = \"", s->entries[k].key);
            for (const char *p = v; *p; p++) {
                if (*p == '"' || *p == '\\')
                    fprintf(f, "\\%c", *p);
                else if (*p == '\n')
                    fputs("\\n", f);
                else if (*p == '\t')
                    fputs("\\t", f);
                else
                    fputc(*p, f);
            }
            fputs("\"\n", f);
        }
    }
    fclose(f);
    return out;
}

int conf_write_file(const conf_doc *d, const char *path)
{
    char *text = conf_to_string(d);
    if (!text)
        return -ENOMEM;
    char tmp[4096];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid()) >= (int)sizeof(tmp)) {
        free(text);
        return -ENAMETOOLONG;
    }
    FILE *f = fopen(tmp, "wb");
    int rc = 0;
    if (!f) {
        rc = -errno;
    } else {
        size_t n = strlen(text);
        if (fwrite(text, 1, n, f) != n || fflush(f) != 0 || fsync(fileno(f)) != 0)
            rc = -EIO;
        if (fclose(f) != 0 && rc == 0)
            rc = -EIO;
        if (rc == 0 && rename(tmp, path) != 0)
            rc = -errno;
        if (rc < 0)
            unlink(tmp);
    }
    free(text);
    return rc;
}

/* ---------------- word / list splitting ---------------- */

static int push_word(char ***v, int *n, int *cap, const char *s, size_t len)
{
    if (*n + 2 > *cap) {
        int ncap = *cap ? *cap * 2 : 8;
        char **nv = realloc(*v, (size_t)ncap * sizeof(char *));
        if (!nv)
            return -1;
        *v = nv;
        *cap = ncap;
    }
    char *w = strndup(s, len);
    if (!w)
        return -1;
    (*v)[(*n)++] = w;
    (*v)[*n] = NULL;
    return 0;
}

void conf_free_words(char **argv)
{
    for (char **p = argv; p && *p; p++)
        free(*p);
    free(argv);
}

int conf_split_words(const char *s, char ***argv)
{
    char **v = NULL;
    int n = 0, cap = 0;
    char *word = malloc(strlen(s) + 1);
    if (!word)
        return -1;
    const char *p = s;
    for (;;) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        size_t len = 0;
        while (*p && *p != ' ' && *p != '\t') {
            if (*p == '\'') {
                const char *e = strchr(p + 1, '\'');
                if (!e)
                    goto fail;
                memcpy(word + len, p + 1, (size_t)(e - p - 1));
                len += (size_t)(e - p - 1);
                p = e + 1;
            } else if (*p == '"') {
                p++;
                while (*p && *p != '"') {
                    if (*p == '\\' && (p[1] == '"' || p[1] == '\\'))
                        p++;
                    word[len++] = *p++;
                }
                if (*p != '"')
                    goto fail;
                p++;
            } else {
                word[len++] = *p++;
            }
        }
        if (push_word(&v, &n, &cap, word, len) < 0)
            goto fail;
    }
    free(word);
    if (!v && push_word(&v, &n, &cap, "", 0) == 0) { // always return a NULL-terminated array
        free(v[0]);
        v[0] = NULL;
        n = 0;
    }
    *argv = v;
    return n;
fail:
    free(word);
    conf_free_words(v);
    *argv = NULL;
    return -1;
}

int conf_split_list(const char *s, char ***items)
{
    char **v = NULL;
    int n = 0, cap = 0;
    const char *p = s;
    while (p) {
        const char *comma = strchr(p, ',');
        const char *end = comma ? comma : p + strlen(p);
        while (p < end && (*p == ' ' || *p == '\t'))
            p++;
        const char *e = end;
        while (e > p && (e[-1] == ' ' || e[-1] == '\t'))
            e--;
        if (e > p && push_word(&v, &n, &cap, p, (size_t)(e - p)) < 0) {
            conf_free_words(v);
            *items = NULL;
            return -1;
        }
        p = comma ? comma + 1 : NULL;
    }
    if (!v) {
        v = calloc(1, sizeof(char *));
        if (!v)
            return -1;
    }
    *items = v;
    return n;
}
