// SPDX-License-Identifier: MIT
// passwd / group / shadow: strict parsing, formatting, lookups, edits and atomic saves.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <lumen/auth.h>

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---------------- helpers ---------------- */

static char *dupn(const char *s, size_t n)
{
    char *d = malloc(n + 1);
    if (d) {
        memcpy(d, s, n);
        d[n] = 0;
    }
    return d;
}

static char *dup0(const char *s) { return dupn(s ? s : "", s ? strlen(s) : 0); }

bool lumen_name_valid(const char *n)
{
    if (!n || !n[0])
        return false;
    size_t len = strlen(n);
    if (len > LUMEN_NAME_MAX)
        return false;
    if (!((n[0] >= 'a' && n[0] <= 'z') || n[0] == '_'))
        return false;
    for (size_t i = 1; i < len; i++) {
        char c = n[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                  (c == '$' && i == len - 1);
        if (!ok)
            return false;
    }
    return true;
}

/* A free-text field may not contain the separators or control characters. */
static bool text_ok(const char *s)
{
    for (; s && *s; s++)
        if (*s == ':' || (unsigned char)*s < 0x20 || *s == 0x7f)
            return false;
    return true;
}

static bool path_ok(const char *s, bool allow_empty)
{
    if (!s || !s[0])
        return allow_empty;
    return s[0] == '/' && text_ok(s) && !strchr(s, ',');
}

static bool hash_ok(const char *s)
{
    for (; *s; s++)
        if (*s == ':' || (unsigned char)*s <= 0x20 || *s == 0x7f)
            return false;
    return true;
}

static int parse_id(const char *s, size_t n, uint32_t *out)
{
    if (n == 0 || n > 10 || (n > 1 && s[0] == '0'))
        return -1;
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return -1;
        v = v * 10 + (uint64_t)(s[i] - '0');
    }
    if (v >= LUMEN_UID_INVALID)
        return -1;
    *out = (uint32_t)v;
    return 0;
}

static int parse_num(const char *s, size_t n, int64_t *out)
{
    if (n == 0) {
        *out = -1;
        return 0;
    }
    if (n > 18 || (n > 1 && s[0] == '0'))
        return -1;
    int64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return -1;
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return 0;
}

typedef struct field {
    const char *s;
    size_t n;
} field;

/* Split one line into exactly `want` ':'-separated fields. */
static int split(const char *line, size_t len, field *f, int want)
{
    int k = 0;
    size_t start = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i == len || line[i] == ':') {
            if (k == want)
                return -1;
            f[k].s = line + start;
            f[k].n = i - start;
            k++;
            start = i + 1;
        }
    }
    return k == want ? 0 : -1;
}

static void set_err(lumen_parse_error *e, const char *file, unsigned line, const char *fmt, ...)
{
    if (!e)
        return;
    snprintf(e->file, sizeof(e->file), "%s", file);
    e->line = line;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e->what, sizeof(e->what), fmt, ap);
    va_end(ap);
}

/* Iterate over lines; a final newline is optional; blank lines and NUL bytes are errors. */
typedef int (*line_fn)(lumen_accounts *acc, const char *line, size_t len, unsigned no, lumen_parse_error *err);

static int for_lines(lumen_accounts *acc, const char *text, size_t len, const char *file, line_fn fn,
                     lumen_parse_error *err)
{
    if (memchr(text, 0, len)) {
        set_err(err, file, 0, "NUL byte");
        return -EBADMSG;
    }
    unsigned no = 0;
    size_t i = 0;
    while (i < len) {
        no++;
        const char *nl = memchr(text + i, '\n', len - i);
        size_t end = nl ? (size_t)(nl - text) : len;
        if (end == i) {
            set_err(err, file, no, "empty line");
            return -EBADMSG;
        }
        int r = fn(acc, text + i, end - i, no, err);
        if (r < 0)
            return r;
        i = end + 1;
    }
    return 0;
}

/* ---------------- free ---------------- */

static void user_free(lumen_user *u)
{
    free(u->name);
    free(u->gecos);
    free(u->home);
    free(u->shell);
}

static void group_free(lumen_group *g)
{
    free(g->name);
    for (size_t i = 0; i < g->nmembers; i++)
        free(g->members[i]);
    free(g->members);
}

static void shadow_free(lumen_shadow *s)
{
    if (s->hash)
        lumen_wipe(s->hash, strlen(s->hash));
    free(s->name);
    free(s->hash);
}

static void free_users(lumen_accounts *a)
{
    for (size_t i = 0; i < a->nusers; i++)
        user_free(&a->users[i]);
    free(a->users);
    a->users = NULL;
    a->nusers = 0;
}

static void free_groups(lumen_accounts *a)
{
    for (size_t i = 0; i < a->ngroups; i++)
        group_free(&a->groups[i]);
    free(a->groups);
    a->groups = NULL;
    a->ngroups = 0;
}

static void free_shadow(lumen_accounts *a)
{
    for (size_t i = 0; i < a->nshadow; i++)
        shadow_free(&a->shadow[i]);
    free(a->shadow);
    a->shadow = NULL;
    a->nshadow = 0;
}

void lumen_accounts_free(lumen_accounts *a)
{
    if (!a)
        return;
    free_users(a);
    free_groups(a);
    free_shadow(a);
    a->have_shadow = false;
}

/* ---------------- growable arrays ---------------- */

static int grow(void **arr, size_t n, size_t elem)
{
    if ((n & (n - 1)) == 0) { // capacity is the next power of two
        size_t cap = n ? n * 2 : 4;
        void *p = realloc(*arr, cap * elem);
        if (!p)
            return -ENOMEM;
        *arr = p;
    }
    return 0;
}

/* ---------------- passwd ---------------- */

static int passwd_line(lumen_accounts *a, const char *line, size_t len, unsigned no, lumen_parse_error *err)
{
    field f[7];
    if (split(line, len, f, 7) < 0) {
        set_err(err, "passwd", no, "expected 7 fields");
        return -EBADMSG;
    }
    lumen_user u = { 0 };
    u.name = dupn(f[0].s, f[0].n);
    u.gecos = dupn(f[4].s, f[4].n);
    u.home = dupn(f[5].s, f[5].n);
    u.shell = dupn(f[6].s, f[6].n);
    const char *bad = NULL;
    if (!u.name || !u.gecos || !u.home || !u.shell)
        bad = "out of memory";
    else if (!lumen_name_valid(u.name))
        bad = "invalid user name";
    else if (!(f[1].n == 1 && f[1].s[0] == 'x'))
        bad = "password field must be 'x' (hashes live in shadow)";
    else if (parse_id(f[2].s, f[2].n, &u.uid) < 0)
        bad = "invalid uid";
    else if (parse_id(f[3].s, f[3].n, &u.gid) < 0)
        bad = "invalid gid";
    else if (!text_ok(u.gecos))
        bad = "invalid gecos";
    else if (!path_ok(u.home, false))
        bad = "home must be an absolute path";
    else if (!path_ok(u.shell, true))
        bad = "shell must be an absolute path";
    else if (lumen_user_by_name(a, u.name))
        bad = "duplicate user";
    if (!bad && grow((void **)&a->users, a->nusers, sizeof(lumen_user)) < 0)
        bad = "out of memory";
    if (bad) {
        set_err(err, "passwd", no, "%s", bad);
        user_free(&u);
        return -EBADMSG;
    }
    a->users[a->nusers++] = u;
    return 0;
}

int lumen_passwd_parse(lumen_accounts *a, const char *text, size_t len, lumen_parse_error *err)
{
    free_users(a);
    int r = for_lines(a, text, len, "passwd", passwd_line, err);
    if (r < 0)
        free_users(a);
    return r;
}

/* ---------------- group ---------------- */

static int group_line(lumen_accounts *a, const char *line, size_t len, unsigned no, lumen_parse_error *err)
{
    field f[4];
    if (split(line, len, f, 4) < 0) {
        set_err(err, "group", no, "expected 4 fields");
        return -EBADMSG;
    }
    lumen_group g = { 0 };
    g.name = dupn(f[0].s, f[0].n);
    const char *bad = NULL;
    if (!g.name)
        bad = "out of memory";
    else if (!lumen_name_valid(g.name))
        bad = "invalid group name";
    else if (!(f[1].n == 0 || (f[1].n == 1 && (f[1].s[0] == 'x' || f[1].s[0] == '!'))))
        bad = "group password field must be empty, 'x' or '!'";
    else if ((g.pw_field = f[1].n ? f[1].s[0] : 0), parse_id(f[2].s, f[2].n, &g.gid) < 0)
        bad = "invalid gid";
    else if (lumen_group_by_name(a, g.name))
        bad = "duplicate group";
    size_t i = 0;
    while (!bad && i < f[3].n) {
        const char *s = f[3].s + i, *c = memchr(s, ',', f[3].n - i);
        size_t n = c ? (size_t)(c - s) : f[3].n - i;
        char *m = dupn(s, n);
        if (!m || !lumen_name_valid(m)) {
            bad = m ? "invalid member name" : "out of memory";
            free(m);
            break;
        }
        for (size_t k = 0; k < g.nmembers; k++)
            if (!strcmp(g.members[k], m))
                bad = "duplicate member";
        if (!bad && grow((void **)&g.members, g.nmembers, sizeof(char *)) < 0)
            bad = "out of memory";
        if (bad) {
            free(m);
            break;
        }
        g.members[g.nmembers++] = m;
        i += n + 1;
        if (c && i == f[3].n)
            bad = "trailing comma";
    }
    if (!bad && grow((void **)&a->groups, a->ngroups, sizeof(lumen_group)) < 0)
        bad = "out of memory";
    if (bad) {
        set_err(err, "group", no, "%s", bad);
        group_free(&g);
        return -EBADMSG;
    }
    a->groups[a->ngroups++] = g;
    return 0;
}

int lumen_group_parse(lumen_accounts *a, const char *text, size_t len, lumen_parse_error *err)
{
    free_groups(a);
    int r = for_lines(a, text, len, "group", group_line, err);
    if (r < 0)
        free_groups(a);
    return r;
}

/* ---------------- shadow ---------------- */

static int shadow_line(lumen_accounts *a, const char *line, size_t len, unsigned no, lumen_parse_error *err)
{
    field f[9];
    if (split(line, len, f, 9) < 0) {
        set_err(err, "shadow", no, "expected 9 fields");
        return -EBADMSG;
    }
    lumen_shadow s = { 0 };
    s.name = dupn(f[0].s, f[0].n);
    s.hash = dupn(f[1].s, f[1].n);
    const char *bad = NULL;
    if (!s.name || !s.hash)
        bad = "out of memory";
    else if (!lumen_name_valid(s.name))
        bad = "invalid user name";
    else if (!hash_ok(s.hash))
        bad = "invalid hash field";
    else if (parse_num(f[2].s, f[2].n, &s.last_change) || parse_num(f[3].s, f[3].n, &s.min_days) ||
             parse_num(f[4].s, f[4].n, &s.max_days) || parse_num(f[5].s, f[5].n, &s.warn_days) ||
             parse_num(f[6].s, f[6].n, &s.inactive_days) || parse_num(f[7].s, f[7].n, &s.expire))
        bad = "invalid number";
    else if (f[8].n)
        bad = "reserved field must be empty";
    else if (lumen_shadow_by_name(a, s.name))
        bad = "duplicate entry";
    if (!bad && grow((void **)&a->shadow, a->nshadow, sizeof(lumen_shadow)) < 0)
        bad = "out of memory";
    if (bad) {
        set_err(err, "shadow", no, "%s", bad);
        shadow_free(&s);
        return -EBADMSG;
    }
    a->shadow[a->nshadow++] = s;
    return 0;
}

int lumen_shadow_parse(lumen_accounts *a, const char *text, size_t len, lumen_parse_error *err)
{
    free_shadow(a);
    int r = for_lines(a, text, len, "shadow", shadow_line, err);
    if (r < 0)
        free_shadow(a);
    else
        a->have_shadow = true;
    return r;
}

/* ---------------- format ---------------- */

typedef struct sbuf {
    char *p;
    size_t n, cap;
    bool oom;
} sbuf;

static void sb_printf(sbuf *b, const char *fmt, ...)
{
    if (b->oom)
        return;
    for (;;) {
        va_list ap;
        va_start(ap, fmt);
        int r = vsnprintf(b->p ? b->p + b->n : NULL, b->p ? b->cap - b->n : 0, fmt, ap);
        va_end(ap);
        if (r < 0) {
            b->oom = true;
            return;
        }
        if (b->p && (size_t)r < b->cap - b->n) {
            b->n += (size_t)r;
            return;
        }
        size_t cap = (b->cap ? b->cap : 256);
        while (cap < b->n + (size_t)r + 1)
            cap *= 2;
        char *p = realloc(b->p, cap);
        if (!p) {
            b->oom = true;
            return;
        }
        b->p = p;
        b->cap = cap;
    }
}

static char *sb_done(sbuf *b)
{
    if (!b->p && !b->oom)
        return dup0("");
    if (b->oom) {
        free(b->p);
        return NULL;
    }
    return b->p;
}

char *lumen_passwd_format(const lumen_accounts *a)
{
    sbuf b = { 0 };
    for (size_t i = 0; i < a->nusers; i++) {
        const lumen_user *u = &a->users[i];
        sb_printf(&b, "%s:x:%u:%u:%s:%s:%s\n", u->name, u->uid, u->gid, u->gecos, u->home, u->shell);
    }
    return sb_done(&b);
}

char *lumen_group_format(const lumen_accounts *a)
{
    sbuf b = { 0 };
    for (size_t i = 0; i < a->ngroups; i++) {
        const lumen_group *g = &a->groups[i];
        sb_printf(&b, "%s:%s:%u:", g->name, g->pw_field == '!' ? "!" : g->pw_field ? "x" : "", g->gid);
        for (size_t k = 0; k < g->nmembers; k++)
            sb_printf(&b, "%s%s", k ? "," : "", g->members[k]);
        sb_printf(&b, "\n");
    }
    return sb_done(&b);
}

static void num(sbuf *b, int64_t v, const char *sep)
{
    if (v >= 0)
        sb_printf(b, "%lld%s", (long long)v, sep);
    else
        sb_printf(b, "%s", sep);
}

char *lumen_shadow_format(const lumen_accounts *a)
{
    sbuf b = { 0 };
    for (size_t i = 0; i < a->nshadow; i++) {
        const lumen_shadow *s = &a->shadow[i];
        sb_printf(&b, "%s:%s:", s->name, s->hash);
        num(&b, s->last_change, ":");
        num(&b, s->min_days, ":");
        num(&b, s->max_days, ":");
        num(&b, s->warn_days, ":");
        num(&b, s->inactive_days, ":");
        num(&b, s->expire, ":");
        sb_printf(&b, "\n");
    }
    return sb_done(&b);
}

/* ---------------- lookups ---------------- */

const lumen_user *lumen_user_by_name(const lumen_accounts *a, const char *name)
{
    for (size_t i = 0; name && i < a->nusers; i++)
        if (!strcmp(a->users[i].name, name))
            return &a->users[i];
    return NULL;
}

const lumen_user *lumen_user_by_uid(const lumen_accounts *a, uint32_t uid)
{
    for (size_t i = 0; i < a->nusers; i++)
        if (a->users[i].uid == uid)
            return &a->users[i];
    return NULL;
}

const lumen_group *lumen_group_by_name(const lumen_accounts *a, const char *name)
{
    for (size_t i = 0; name && i < a->ngroups; i++)
        if (!strcmp(a->groups[i].name, name))
            return &a->groups[i];
    return NULL;
}

const lumen_group *lumen_group_by_gid(const lumen_accounts *a, uint32_t gid)
{
    for (size_t i = 0; i < a->ngroups; i++)
        if (a->groups[i].gid == gid)
            return &a->groups[i];
    return NULL;
}

lumen_shadow *lumen_shadow_by_name(lumen_accounts *a, const char *name)
{
    for (size_t i = 0; name && i < a->nshadow; i++)
        if (!strcmp(a->shadow[i].name, name))
            return &a->shadow[i];
    return NULL;
}

static bool is_member(const lumen_group *g, const char *user)
{
    for (size_t k = 0; k < g->nmembers; k++)
        if (!strcmp(g->members[k], user))
            return true;
    return false;
}

bool lumen_user_in_group(const lumen_accounts *a, const char *user, const char *group)
{
    const lumen_user *u = lumen_user_by_name(a, user);
    const lumen_group *g = lumen_group_by_name(a, group);
    if (!u || !g)
        return false;
    return u->gid == g->gid || is_member(g, user);
}

int lumen_user_gids(const lumen_accounts *a, const char *user, uint32_t *gids, int cap)
{
    const lumen_user *u = lumen_user_by_name(a, user);
    if (!u)
        return -ENOENT;
    int n = 0;
    if (n < cap)
        gids[n++] = u->gid;
    for (size_t i = 0; i < a->ngroups && n < cap; i++)
        if (a->groups[i].gid != u->gid && is_member(&a->groups[i], user))
            gids[n++] = a->groups[i].gid;
    return n;
}

/* ---------------- edits ---------------- */

static bool uid_used(const lumen_accounts *a, uint32_t uid) { return lumen_user_by_uid(a, uid) != NULL; }
static bool gid_used(const lumen_accounts *a, uint32_t gid) { return lumen_group_by_gid(a, gid) != NULL; }

int lumen_group_add(lumen_accounts *a, const char *name, uint32_t gid, uint32_t *gid_out)
{
    if (!lumen_name_valid(name))
        return -EINVAL;
    if (lumen_group_by_name(a, name))
        return -EEXIST;
    if (gid == LUMEN_UID_INVALID) {
        for (gid = LUMEN_GID_MIN_SYSTEM; gid < LUMEN_UID_MIN_USER && gid_used(a, gid); gid++)
            ;
        if (gid >= LUMEN_UID_MIN_USER)
            return -ENOSPC;
    } else if (gid_used(a, gid))
        return -EEXIST;
    if (grow((void **)&a->groups, a->ngroups, sizeof(lumen_group)) < 0)
        return -ENOMEM;
    lumen_group g = { .name = dup0(name), .gid = gid, .pw_field = 'x' };
    if (!g.name)
        return -ENOMEM;
    a->groups[a->ngroups++] = g;
    if (gid_out)
        *gid_out = gid;
    return 0;
}

static lumen_group *group_mut(lumen_accounts *a, const char *name)
{
    return (lumen_group *)lumen_group_by_name(a, name);
}

int lumen_group_add_member(lumen_accounts *a, const char *group, const char *user)
{
    lumen_group *g = group_mut(a, group);
    if (!g)
        return -ENOENT;
    if (!lumen_name_valid(user) || !lumen_user_by_name(a, user))
        return -EINVAL;
    if (is_member(g, user))
        return 0;
    if (grow((void **)&g->members, g->nmembers, sizeof(char *)) < 0)
        return -ENOMEM;
    char *m = dup0(user);
    if (!m)
        return -ENOMEM;
    g->members[g->nmembers++] = m;
    return 0;
}

int lumen_group_remove_member(lumen_accounts *a, const char *group, const char *user)
{
    lumen_group *g = group_mut(a, group);
    if (!g)
        return -ENOENT;
    for (size_t k = 0; k < g->nmembers; k++)
        if (!strcmp(g->members[k], user)) {
            free(g->members[k]);
            memmove(&g->members[k], &g->members[k + 1], (g->nmembers - k - 1) * sizeof(char *));
            g->nmembers--;
            return 0;
        }
    return -ENOENT;
}

int lumen_group_del(lumen_accounts *a, const char *name)
{
    lumen_group *g = group_mut(a, name);
    if (!g)
        return -ENOENT;
    for (size_t i = 0; i < a->nusers; i++)
        if (a->users[i].gid == g->gid)
            return -EBUSY;
    size_t idx = (size_t)(g - a->groups);
    group_free(g);
    memmove(&a->groups[idx], &a->groups[idx + 1], (a->ngroups - idx - 1) * sizeof(lumen_group));
    a->ngroups--;
    return 0;
}

int lumen_user_add(lumen_accounts *a, const lumen_user_spec *sp, uint32_t *uid_out)
{
    if (!sp || !lumen_name_valid(sp->name) || !text_ok(sp->gecos) || !path_ok(sp->home, true) ||
        !path_ok(sp->shell, true) || !a->have_shadow)
        return -EINVAL;
    if (lumen_user_by_name(a, sp->name) || lumen_shadow_by_name(a, sp->name))
        return -EEXIST;
    for (const char *const *g = sp->groups; g && *g; g++)
        if (!lumen_group_by_name(a, *g))
            return -ENOENT;
    uint32_t uid = sp->uid;
    if (uid == LUMEN_UID_INVALID) {
        for (uid = LUMEN_UID_MIN_USER; uid <= LUMEN_UID_MAX_USER && uid_used(a, uid); uid++)
            ;
        if (uid > LUMEN_UID_MAX_USER)
            return -ENOSPC;
    } else if (uid_used(a, uid))
        return -EEXIST;
    uint32_t gid = sp->gid;
    bool made_group = false;
    if (gid == LUMEN_UID_INVALID) {
        if (lumen_group_by_name(a, sp->name))
            return -EEXIST;
        gid = uid;
        if (gid_used(a, gid)) // pick the first free gid ≥ 1000
            for (gid = LUMEN_UID_MIN_USER; gid_used(a, gid); gid++)
                ;
        int r = lumen_group_add(a, sp->name, gid, NULL);
        if (r < 0)
            return r;
        made_group = true;
    } else if (!lumen_group_by_gid(a, gid))
        return -ENOENT;

    char homebuf[LUMEN_NAME_MAX + 8];
    snprintf(homebuf, sizeof(homebuf), "/home/%s", sp->name);
    lumen_user u = { .name = dup0(sp->name), .uid = uid, .gid = gid, .gecos = dup0(sp->gecos),
                     .home = dup0(sp->home && sp->home[0] ? sp->home : homebuf),
                     .shell = dup0(sp->shell ? sp->shell : "/bin/lsh") };
    lumen_shadow s = { .name = dup0(sp->name), .hash = dup0("!"), .last_change = -1, .min_days = -1,
                       .max_days = -1, .warn_days = -1, .inactive_days = -1, .expire = -1 };
    int r = 0;
    if (!u.name || !u.gecos || !u.home || !u.shell || !s.name || !s.hash ||
        grow((void **)&a->users, a->nusers, sizeof(lumen_user)) < 0 ||
        grow((void **)&a->shadow, a->nshadow, sizeof(lumen_shadow)) < 0)
        r = -ENOMEM;
    if (r < 0) {
        user_free(&u);
        shadow_free(&s);
        if (made_group)
            lumen_group_del(a, sp->name);
        return r;
    }
    a->users[a->nusers++] = u;
    a->shadow[a->nshadow++] = s;
    for (const char *const *g = sp->groups; g && *g; g++)
        if ((r = lumen_group_add_member(a, *g, sp->name)) < 0)
            return r;
    if (uid_out)
        *uid_out = uid;
    return 0;
}

int lumen_user_del(lumen_accounts *a, const char *name)
{
    const lumen_user *cu = lumen_user_by_name(a, name);
    if (!cu)
        return -ENOENT;
    uint32_t gid = cu->gid;
    for (size_t i = 0; i < a->ngroups; i++)
        lumen_group_remove_member(a, a->groups[i].name, name);
    size_t idx = (size_t)(cu - a->users);
    user_free(&a->users[idx]);
    memmove(&a->users[idx], &a->users[idx + 1], (a->nusers - idx - 1) * sizeof(lumen_user));
    a->nusers--;
    lumen_shadow *s = lumen_shadow_by_name(a, name);
    if (s) {
        size_t si = (size_t)(s - a->shadow);
        shadow_free(s);
        memmove(&a->shadow[si], &a->shadow[si + 1], (a->nshadow - si - 1) * sizeof(lumen_shadow));
        a->nshadow--;
    }
    const lumen_group *pg = lumen_group_by_name(a, name); // the personal group, if it is still unused
    if (pg && pg->gid == gid && pg->nmembers == 0)
        lumen_group_del(a, name);
    return 0;
}

int lumen_user_set_field(lumen_accounts *a, const char *name, const char *field, const char *value)
{
    lumen_user *u = (lumen_user *)lumen_user_by_name(a, name);
    if (!u)
        return -ENOENT;
    char **slot;
    bool ok;
    if (!strcmp(field, "gecos")) {
        slot = &u->gecos;
        ok = text_ok(value);
    } else if (!strcmp(field, "home")) {
        slot = &u->home;
        ok = path_ok(value, false);
    } else if (!strcmp(field, "shell")) {
        slot = &u->shell;
        ok = path_ok(value, true);
    } else
        return -EINVAL;
    if (!ok || !value)
        return -EINVAL;
    char *d = dup0(value);
    if (!d)
        return -ENOMEM;
    free(*slot);
    *slot = d;
    return 0;
}

int lumen_user_set_password(lumen_accounts *a, const char *name, const char *password, int64_t days)
{
    if (!lumen_user_by_name(a, name))
        return -ENOENT;
    lumen_shadow *s = lumen_shadow_by_name(a, name);
    if (!s)
        return -ENOENT;
    char phc[LUMEN_PHC_MAX];
    int r = lumen_pw_hash(password, NULL, phc, sizeof(phc));
    if (r < 0)
        return r;
    char *d = dup0(phc);
    lumen_wipe(phc, sizeof(phc));
    if (!d)
        return -ENOMEM;
    lumen_wipe(s->hash, strlen(s->hash));
    free(s->hash);
    s->hash = d;
    s->last_change = days;
    return 0;
}

int lumen_user_lock(lumen_accounts *a, const char *name, bool locked)
{
    lumen_shadow *s = lumen_shadow_by_name(a, name);
    if (!s)
        return -ENOENT;
    bool is_locked = s->hash[0] == '!';
    if (locked == is_locked)
        return 0;
    size_t n = strlen(s->hash);
    char *d;
    if (locked) {
        d = malloc(n + 2);
        if (!d)
            return -ENOMEM;
        d[0] = '!';
        memcpy(d + 1, s->hash, n + 1);
    } else {
        d = dupn(s->hash + 1, n - 1);
        if (!d)
            return -ENOMEM;
    }
    lumen_wipe(s->hash, n);
    free(s->hash);
    s->hash = d;
    return 0;
}

/* ---------------- load / save ---------------- */

static int path_in(char *buf, size_t n, const char *root, const char *rel)
{
    int r = snprintf(buf, n, "%s%s", root && root[0] ? root : "", rel);
    return r < 0 || (size_t)r >= n ? -ENAMETOOLONG : 0;
}

static int read_file(const char *path, char **out, size_t *len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return -errno;
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > 64 * 1024 * 1024) {
        close(fd);
        return -EINVAL;
    }
    char *b = malloc((size_t)st.st_size + 1);
    if (!b) {
        close(fd);
        return -ENOMEM;
    }
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t r = read(fd, b + got, (size_t)st.st_size - got);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    close(fd);
    b[got] = 0;
    *out = b;
    *len = got;
    return 0;
}

int lumen_accounts_load(const char *root, unsigned flags, lumen_accounts *a, lumen_parse_error *err)
{
    memset(a, 0, sizeof(*a));
    static const struct {
        const char *rel;
        int (*parse)(lumen_accounts *, const char *, size_t, lumen_parse_error *);
    } files[] = { { "/etc/passwd", lumen_passwd_parse },
                  { "/etc/group", lumen_group_parse },
                  { "/etc/shadow", lumen_shadow_parse } };
    for (int i = 0; i < 3; i++) {
        char path[4096], *text;
        size_t len;
        int r = path_in(path, sizeof(path), root, files[i].rel);
        if (r == 0)
            r = read_file(path, &text, &len);
        if (r < 0) {
            if (i == 2 && (r == -EACCES || r == -EPERM) && !(flags & LUMEN_ACCOUNTS_NEED_SHADOW))
                break;
            set_err(err, files[i].rel + 5, 0, "cannot read: %s", strerror(-r));
            lumen_accounts_free(a);
            return r;
        }
        r = files[i].parse(a, text, len, err);
        if (i == 2)
            lumen_wipe(text, len);
        free(text);
        if (r < 0) {
            lumen_accounts_free(a);
            return r;
        }
    }
    return 0;
}

static int fsync_dir(const char *file)
{
    char dir[4096];
    snprintf(dir, sizeof(dir), "%s", file);
    char *slash = strrchr(dir, '/');
    if (!slash)
        return 0;
    *slash = 0;
    int fd = open(dir[0] ? dir : "/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    int r = fsync(fd) < 0 ? -errno : 0;
    close(fd);
    return r;
}

/* Write `text` to `path` atomically with `mode`; keep the previous version at path- . */
static int write_atomic(const char *path, const char *text, mode_t mode)
{
    char tmp[4200], bak[4200];
    snprintf(tmp, sizeof(tmp), "%s+", path);
    snprintf(bak, sizeof(bak), "%s-", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, mode);
    if (fd < 0 && errno == EEXIST) { // a stale temp from a crash; we hold the lock, so it is ours to remove
        unlink(tmp);
        fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, mode);
    }
    if (fd < 0)
        return -errno;
    int r = 0;
    if (fchmod(fd, mode) < 0)
        r = -errno;
    size_t len = strlen(text), off = 0;
    while (r == 0 && off < len) {
        ssize_t w = write(fd, text + off, len - off);
        if (w < 0 && errno == EINTR)
            continue;
        if (w < 0)
            r = -errno;
        else
            off += (size_t)w;
    }
    if (r == 0 && fsync(fd) < 0)
        r = -errno;
    close(fd);
    if (r == 0) {
        unlink(bak);
        if (link(path, bak) < 0 && errno != ENOENT)
            r = -errno;
    }
    if (r == 0 && rename(tmp, path) < 0)
        r = -errno;
    if (r < 0)
        unlink(tmp);
    else
        r = fsync_dir(path);
    return r;
}

int lumen_accounts_save(const char *root, const lumen_accounts *a)
{
    if (!a->have_shadow)
        return -EPERM;
    char lock[4096], p_passwd[4096], p_group[4096], p_shadow[4096];
    if (path_in(lock, sizeof(lock), root, "/etc/.pwd.lock") || path_in(p_passwd, sizeof(p_passwd), root, "/etc/passwd") ||
        path_in(p_group, sizeof(p_group), root, "/etc/group") || path_in(p_shadow, sizeof(p_shadow), root, "/etc/shadow"))
        return -ENAMETOOLONG;
    int lfd = open(lock, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lfd < 0)
        return -errno;
    if (flock(lfd, LOCK_EX) < 0) {
        int e = -errno;
        close(lfd);
        return e;
    }
    char *tp = lumen_passwd_format(a), *tg = lumen_group_format(a), *ts = lumen_shadow_format(a);
    int r = tp && tg && ts ? 0 : -ENOMEM;
    // Order: group, shadow, then passwd. A new user appears only once their group and shadow entry exist.
    if (r == 0)
        r = write_atomic(p_group, tg, 0644);
    if (r == 0)
        r = write_atomic(p_shadow, ts, 0600);
    if (r == 0)
        r = write_atomic(p_passwd, tp, 0644);
    if (ts)
        lumen_wipe(ts, strlen(ts));
    free(tp);
    free(tg);
    free(ts);
    flock(lfd, LOCK_UN);
    close(lfd);
    return r;
}
