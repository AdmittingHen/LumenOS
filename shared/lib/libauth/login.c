// SPDX-License-Identifier: MIT
// Login checks, the faillog, and lsudo timestamps.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <lumen/auth.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int path_in(char *buf, size_t n, const char *root, const char *fmt, const char *a)
{
    char rel[512];
    int r = snprintf(rel, sizeof(rel), fmt, a ? a : "");
    if (r < 0 || (size_t)r >= sizeof(rel))
        return -ENAMETOOLONG;
    r = snprintf(buf, n, "%s%s", root && root[0] ? root : "", rel);
    return r < 0 || (size_t)r >= n ? -ENAMETOOLONG : 0;
}

/* mkdir -p for the directories under root (root itself must exist). */
static int mkdirs(const char *root, const char *rel, mode_t mode)
{
    char path[4096];
    if (path_in(path, sizeof(path), root, "%s", rel) < 0)
        return -ENAMETOOLONG;
    size_t skip = root && root[0] ? strlen(root) : 0;
    for (char *p = path + skip + 1;; p++) {
        if (*p == '/' || *p == 0) {
            char c = *p;
            *p = 0;
            if (mkdir(path, mode) < 0 && errno != EEXIST)
                return -errno;
            *p = c;
            if (!c)
                break;
        }
    }
    return 0;
}

static int write_replace(const char *path, const char *text, size_t len, mode_t mode)
{
    char tmp[4200];
    snprintf(tmp, sizeof(tmp), "%s+", path);
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, mode);
    if (fd < 0)
        return -errno;
    int r = fchmod(fd, mode) < 0 ? -errno : 0;
    size_t off = 0;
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
    if (r == 0 && rename(tmp, path) < 0)
        r = -errno;
    if (r < 0)
        unlink(tmp);
    return r;
}

/* ---------------- faillog ---------------- */

int64_t lumen_faillog_delay(unsigned count)
{
    if (count < 3)
        return 0;
    unsigned k = count - 3;
    return k >= 4 ? 30 : (int64_t)2 << k; // 2, 4, 8, 16, then 30
}

typedef struct fl_entry {
    char name[LUMEN_NAME_MAX + 1];
    unsigned count;
    int64_t last;
} fl_entry;

/* Parse the faillog leniently: it is our own state, not a source of truth, so a bad line is dropped. */
static int fl_read(const char *path, fl_entry **out, size_t *n)
{
    *out = NULL;
    *n = 0;
    FILE *f = fopen(path, "re");
    if (!f)
        return errno == ENOENT ? 0 : -errno;
    char line[256];
    size_t cap = 0;
    while (fgets(line, sizeof(line), f)) {
        fl_entry e = { 0 };
        char *c1 = strchr(line, ':'), *c2 = c1 ? strchr(c1 + 1, ':') : NULL;
        if (!c1 || !c2 || (size_t)(c1 - line) > LUMEN_NAME_MAX)
            continue;
        memcpy(e.name, line, (size_t)(c1 - line));
        char *end;
        unsigned long cnt = strtoul(c1 + 1, &end, 10);
        long long last = strtoll(c2 + 1, NULL, 10);
        if (!lumen_name_valid(e.name) || end != c2 || cnt > 1000000)
            continue;
        e.count = (unsigned)cnt;
        e.last = last;
        if (*n == cap) {
            cap = cap ? cap * 2 : 16;
            fl_entry *p = realloc(*out, cap * sizeof(fl_entry));
            if (!p) {
                fclose(f);
                free(*out);
                *out = NULL;
                return -ENOMEM;
            }
            *out = p;
        }
        (*out)[(*n)++] = e;
    }
    fclose(f);
    return 0;
}

int lumen_faillog_get(const char *root, const char *user, unsigned *count, int64_t *last)
{
    *count = 0;
    *last = 0;
    char path[4096];
    if (path_in(path, sizeof(path), root, "/var/lib/lumen/faillog", NULL) < 0)
        return -ENAMETOOLONG;
    fl_entry *e;
    size_t n;
    int r = fl_read(path, &e, &n);
    if (r < 0)
        return r;
    for (size_t i = 0; i < n; i++)
        if (!strcmp(e[i].name, user)) {
            *count = e[i].count;
            *last = e[i].last;
        }
    free(e);
    return 0;
}

int lumen_faillog_record(const char *root, const char *user, bool success, int64_t now)
{
    if (!lumen_name_valid(user))
        return -EINVAL;
    int r = mkdirs(root, "/var/lib/lumen", 0755);
    if (r < 0)
        return r;
    char path[4096], lock[4096];
    if (path_in(path, sizeof(path), root, "/var/lib/lumen/faillog", NULL) < 0 ||
        path_in(lock, sizeof(lock), root, "/var/lib/lumen/faillog.lock", NULL) < 0)
        return -ENAMETOOLONG;
    int lfd = open(lock, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lfd < 0)
        return -errno;
    flock(lfd, LOCK_EX);
    fl_entry *e;
    size_t n;
    r = fl_read(path, &e, &n);
    if (r == 0) {
        size_t cap = n + 1;
        char *text = malloc(cap * 80 + 1);
        size_t len = 0;
        bool found = false;
        if (!text)
            r = -ENOMEM;
        for (size_t i = 0; r == 0 && i < n; i++) {
            if (!strcmp(e[i].name, user)) {
                found = true;
                if (success)
                    continue; // success clears the entry
                e[i].count++;
                e[i].last = now;
            }
            len += (size_t)snprintf(text + len, 80, "%s:%u:%lld\n", e[i].name, e[i].count, (long long)e[i].last);
        }
        if (r == 0 && !found && !success)
            len += (size_t)snprintf(text + len, 80, "%s:1:%lld\n", user, (long long)now);
        if (r == 0)
            r = write_replace(path, text, len, 0600);
        free(text);
    }
    free(e);
    flock(lfd, LOCK_UN);
    close(lfd);
    return r;
}

/* ---------------- login ---------------- */

const char *lumen_auth_result_str(lumen_auth_result r)
{
    switch (r) {
    case LUMEN_AUTH_OK: return "ok";
    case LUMEN_AUTH_DENIED: return "denied";
    case LUMEN_AUTH_LOCKED: return "locked";
    case LUMEN_AUTH_EXPIRED: return "account expired";
    case LUMEN_AUTH_PW_EXPIRED: return "password expired";
    case LUMEN_AUTH_DELAYED: return "delayed";
    case LUMEN_AUTH_ERROR: return "error";
    }
    return "?";
}

/* Equalise timing for unknown users and unusable hashes: verify against a fixed hash at the default cost. */
static void dummy_verify(const char *password)
{
    static char phc[LUMEN_PHC_MAX];
    if (!phc[0]) {
        static const uint8_t salt[16] = { 0x4c, 0x75, 0x6d, 0x65, 0x6e }; // "Lumen", zero padded
        if (lumen_pw_hash_salt("", NULL, salt, sizeof(salt), phc, sizeof(phc)) < 0)
            return;
    }
    (void)lumen_pw_verify(password ? password : "", phc);
}

lumen_auth_result lumen_auth_check(const char *root, lumen_accounts *acc, const char *user, const char *password,
                                   const lumen_auth_opts *opts, int64_t *retry_after)
{
    lumen_auth_opts o = opts ? *opts : (lumen_auth_opts){ 0 };
    int64_t now = o.now ? o.now : (int64_t)time(NULL);
    if (retry_after)
        *retry_after = 0;
    if (!password)
        password = "";
    if (!user || !lumen_name_valid(user)) {
        dummy_verify(password);
        return LUMEN_AUTH_DENIED;
    }
    if (!acc->have_shadow)
        return LUMEN_AUTH_ERROR;
    if (!o.no_faillog) {
        unsigned count;
        int64_t last;
        if (lumen_faillog_get(root, user, &count, &last) == 0) {
            int64_t wait = last + lumen_faillog_delay(count) - now;
            if (wait > 0) {
                if (retry_after)
                    *retry_after = wait;
                return LUMEN_AUTH_DELAYED;
            }
        }
    }
    const lumen_user *u = lumen_user_by_name(acc, user);
    lumen_shadow *s = lumen_shadow_by_name(acc, user);
    if (!u || !s) {
        dummy_verify(password);
        return LUMEN_AUTH_DENIED; // unknown users are not recorded: the faillog must not grow from guesses
    }

    const char *hash = s->hash;
    bool locked = false;
    if (hash[0] == '!') {
        locked = true;
        hash++;
    }
    bool match;
    if (hash[0] == 0)
        match = !locked && o.allow_empty && password[0] == 0;
    else if (hash[0] == '*') {
        dummy_verify(password);
        match = false;
    } else {
        int r = lumen_pw_verify(password, hash);
        if (r == -EINVAL)
            dummy_verify(password); // an unusable stored hash costs the same as a real one
        else if (r == -ENOMEM)
            return LUMEN_AUTH_ERROR;
        match = r == 0;
    }
    if (!match) {
        if (!o.no_faillog)
            lumen_faillog_record(root, user, false, now);
        return LUMEN_AUTH_DENIED;
    }
    if (locked) // the right password for a locked account: say so (only now, so locking is not revealed to guessers)
        return LUMEN_AUTH_LOCKED;
    int64_t today = now / 86400;
    if (s->expire >= 0 && today >= s->expire)
        return LUMEN_AUTH_EXPIRED;
    if (s->last_change == 0 || (s->max_days >= 0 && s->last_change > 0 && today > s->last_change + s->max_days)) {
        if (!o.no_faillog)
            lumen_faillog_record(root, user, true, now);
        return LUMEN_AUTH_PW_EXPIRED;
    }
    if (!o.no_faillog)
        lumen_faillog_record(root, user, true, now);
    return LUMEN_AUTH_OK;
}

/* ---------------- lsudo timestamps ---------------- */

static bool session_ok(const char *s)
{
    if (!s || !s[0] || strlen(s) > 64 || !strcmp(s, ".") || !strcmp(s, ".."))
        return false;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_' ||
              *s == '-' || *s == '.'))
            return false;
    return true;
}

static void boot_id(char out[40])
{
    snprintf(out, 40, "none");
    FILE *f = fopen("/proc/sys/kernel/random/boot_id", "re");
    if (!f)
        return;
    char b[64];
    if (fgets(b, sizeof(b), f)) {
        b[strcspn(b, "\n")] = 0;
        if (b[0] && strlen(b) < 40 && !strchr(b, ' '))
            snprintf(out, 40, "%s", b);
    }
    fclose(f);
}

static int64_t boottime(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) < 0)
        clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec;
}

static int ts_path(char *buf, size_t n, const char *root, uint32_t uid, const char *session)
{
    char name[96];
    snprintf(name, sizeof(name), "%u-%s", uid, session);
    return path_in(buf, n, root, "/run/lumen/lsudo/%s", name);
}

int lumen_ts_touch(const char *root, uint32_t uid, const char *session)
{
    if (!session_ok(session))
        return -EINVAL;
    int r = mkdirs(root, "/run/lumen/lsudo", 0700);
    if (r < 0)
        return r;
    char dir[4096];
    path_in(dir, sizeof(dir), root, "/run/lumen/lsudo", NULL);
    chmod(dir, 0700);
    char path[4096], id[40], text[96];
    if (ts_path(path, sizeof(path), root, uid, session) < 0)
        return -ENAMETOOLONG;
    boot_id(id);
    int len = snprintf(text, sizeof(text), "%s %lld\n", id, (long long)boottime());
    return write_replace(path, text, (size_t)len, 0600);
}

bool lumen_ts_valid(const char *root, uint32_t uid, const char *session)
{
    if (!session_ok(session))
        return false;
    char dir[4096], path[4096];
    path_in(dir, sizeof(dir), root, "/run/lumen/lsudo", NULL);
    struct stat st;
    // The directory and file must belong to us (root in production) and not be writable by anyone else.
    if (lstat(dir, &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0077))
        return false;
    if (ts_path(path, sizeof(path), root, uid, session) < 0)
        return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return false;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 0077);
    char buf[96] = { 0 };
    ssize_t n = ok ? read(fd, buf, sizeof(buf) - 1) : -1;
    close(fd);
    if (!ok || n <= 0)
        return false;
    char id[40], got_id[40];
    long long t;
    if (sscanf(buf, "%39s %lld", got_id, &t) != 2)
        return false;
    boot_id(id);
    int64_t now = boottime();
    return !strcmp(id, got_id) && t <= now && now - t <= LUMEN_TS_LIFETIME;
}

int lumen_ts_clear(const char *root, uint32_t uid)
{
    char dir[4096], prefix[16];
    path_in(dir, sizeof(dir), root, "/run/lumen/lsudo", NULL);
    snprintf(prefix, sizeof(prefix), "%u-", uid);
    DIR *d = opendir(dir);
    if (!d)
        return errno == ENOENT ? 0 : -errno;
    int r = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (strncmp(de->d_name, prefix, strlen(prefix)))
            continue;
        if (unlinkat(dirfd(d), de->d_name, 0) < 0 && errno != ENOENT)
            r = -errno;
    }
    closedir(d);
    return r;
}
