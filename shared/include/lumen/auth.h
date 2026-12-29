/* SPDX-License-Identifier: MIT
 * libauth — accounts and authentication (PLAN.md §5.3, §5.6). Both editions.
 *
 *   Accounts:   /etc/passwd, /etc/group, /etc/shadow (shadow mode 0600). Strict parsing: a malformed file is an error,
 *               never silently "repaired", so a corrupt database is never rewritten. Saves are atomic (temp file +
 *               fsync + rename, under an exclusive lock on /etc/.pwd.lock) and keep the previous file as passwd- etc.
 *   Passwords:  Argon2id (Monocypher) in PHC string format: $argon2id$v=19$m=<KiB>,t=<passes>,p=<lanes>$<salt>$<hash>
 *               (unpadded standard base64). Verification compares in constant time; parameters from a stored
 *               hash are bounded so a crafted shadow entry cannot exhaust memory.
 *   Login:      lumen_auth_check() — locked/expired/no-password handling, a dummy hash for unknown users so timing
 *               does not reveal which names exist, and the faillog (/var/lib/lumen/faillog) with the escalating
 *               delay after 3 failures.
 *   lsudo:      timestamps in /run/lumen/lsudo/, valid 5 minutes, per user and session, tied to the boot.
 *
 * Every function takes `root`, the system root ("" or NULL for /); tests and installers pass a directory.
 * Functions return 0 or a negative errno unless documented otherwise.
 */
#ifndef LUMEN_AUTH_H
#define LUMEN_AUTH_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LUMEN_NAME_MAX       32
#define LUMEN_UID_INVALID    UINT32_MAX
#define LUMEN_UID_MIN_USER   1000u
#define LUMEN_UID_MAX_USER   59999u
#define LUMEN_GID_MIN_SYSTEM 100u /* auto-allocated system groups: 100..999 */

/* ---------------- accounts ---------------- */

typedef struct lumen_user {
    char *name;
    uint32_t uid, gid;
    char *gecos, *home, *shell;
} lumen_user;

typedef struct lumen_group {
    char *name;
    uint32_t gid;
    char **members;
    size_t nmembers;
    char pw_field; /* the unused group password field, preserved: 'x', '!' or 0 (empty) */
} lumen_group;

/* shadow(5) fields; numeric fields are -1 when empty. hash: a PHC string, "!..." (locked), "*" (no password login),
 * or "" (no password — lumen_auth_check refuses it unless allow_empty is set). */
typedef struct lumen_shadow {
    char *name, *hash;
    int64_t last_change, min_days, max_days, warn_days, inactive_days, expire;
} lumen_shadow;

typedef struct lumen_accounts {
    lumen_user *users;
    size_t nusers;
    lumen_group *groups;
    size_t ngroups;
    lumen_shadow *shadow;
    size_t nshadow;
    bool have_shadow; /* false if shadow was not readable (non-root) and load allowed that */
} lumen_accounts;

typedef struct lumen_parse_error {
    char file[16]; /* "passwd" | "group" | "shadow" */
    unsigned line;
    char what[96];
} lumen_parse_error;

enum { LUMEN_ACCOUNTS_NEED_SHADOW = 1 };

bool lumen_name_valid(const char *name);
/* Parse one file's text into acc (replacing that part). err may be NULL. -EBADMSG on a malformed line. */
int lumen_passwd_parse(lumen_accounts *acc, const char *text, size_t len, lumen_parse_error *err);
int lumen_group_parse(lumen_accounts *acc, const char *text, size_t len, lumen_parse_error *err);
int lumen_shadow_parse(lumen_accounts *acc, const char *text, size_t len, lumen_parse_error *err);
/* Serialise; returns malloc'd text (caller frees) or NULL. */
char *lumen_passwd_format(const lumen_accounts *acc);
char *lumen_group_format(const lumen_accounts *acc);
char *lumen_shadow_format(const lumen_accounts *acc);

int lumen_accounts_load(const char *root, unsigned flags, lumen_accounts *acc, lumen_parse_error *err);
int lumen_accounts_save(const char *root, const lumen_accounts *acc); /* requires have_shadow */
void lumen_accounts_free(lumen_accounts *acc);

const lumen_user *lumen_user_by_name(const lumen_accounts *acc, const char *name);
const lumen_user *lumen_user_by_uid(const lumen_accounts *acc, uint32_t uid);
const lumen_group *lumen_group_by_name(const lumen_accounts *acc, const char *name);
const lumen_group *lumen_group_by_gid(const lumen_accounts *acc, uint32_t gid);
lumen_shadow *lumen_shadow_by_name(lumen_accounts *acc, const char *name);
bool lumen_user_in_group(const lumen_accounts *acc, const char *user, const char *group); /* primary or listed */
/* Supplementary + primary gids of a user; returns count written (≤ cap) or -errno. */
int lumen_user_gids(const lumen_accounts *acc, const char *user, uint32_t *gids, int cap);

typedef struct lumen_user_spec {
    const char *name;
    uint32_t uid;       /* LUMEN_UID_INVALID: next free from 1000 */
    uint32_t gid;       /* LUMEN_UID_INVALID: create a personal group with the same name (and gid = uid if free) */
    const char *gecos, *home, *shell; /* NULL: "", /home/<name>, /bin/lsh */
    const char *const *groups;        /* supplementary groups (must exist), NULL-terminated, may be NULL */
} lumen_user_spec;

int lumen_user_add(lumen_accounts *acc, const lumen_user_spec *spec, uint32_t *uid_out); /* shadow entry: "!" */
int lumen_user_del(lumen_accounts *acc, const char *name); /* also its personal group and group memberships */
int lumen_group_add(lumen_accounts *acc, const char *name, uint32_t gid, uint32_t *gid_out);
int lumen_group_del(lumen_accounts *acc, const char *name); /* -EBUSY if it is someone's primary group */
int lumen_group_add_member(lumen_accounts *acc, const char *group, const char *user);
int lumen_group_remove_member(lumen_accounts *acc, const char *group, const char *user);
int lumen_user_set_field(lumen_accounts *acc, const char *name, const char *field, const char *value); /* gecos|home|shell */
/* Set a new password (hashes with default parameters); days_since_epoch is stored as last_change. */
int lumen_user_set_password(lumen_accounts *acc, const char *name, const char *password, int64_t days_since_epoch);
int lumen_user_lock(lumen_accounts *acc, const char *name, bool locked); /* "!" prefix */

/* ---------------- passwords ---------------- */

typedef struct lumen_argon2_params {
    uint32_t m_kib, t, p;
} lumen_argon2_params;

/* Defaults: Argon2id, m=64 MiB, t=3, p=1 (RFC 9106 §4 second recommendation, single lane). */
extern const lumen_argon2_params LUMEN_ARGON2_DEFAULT;
/* Bounds accepted from stored hashes. */
#define LUMEN_ARGON2_MAX_M_KIB (1024u * 1024u)
#define LUMEN_ARGON2_MAX_T     64u
#define LUMEN_ARGON2_MAX_P     16u
#define LUMEN_PHC_MAX          160

typedef struct lumen_phc {
    int algorithm; /* 0 d, 1 i, 2 id (Monocypher's numbering) */
    uint32_t version, m_kib, t, p;
    uint8_t salt[64];
    size_t salt_len;
    uint8_t hash[64];
    size_t hash_len;
} lumen_phc;

int lumen_phc_parse(const char *s, lumen_phc *out); /* -EINVAL if malformed or out of bounds */
int lumen_phc_format(const lumen_phc *phc, char *out, size_t n); /* -ENOSPC if too small */
size_t lumen_b64_encode(const uint8_t *in, size_t n, char *out, size_t cap); /* unpadded; 0 on overflow */
int lumen_b64_decode(const char *in, size_t n, uint8_t *out, size_t cap);    /* length or -EINVAL */

/* Hash with fresh random salt; params NULL = default. out ≥ LUMEN_PHC_MAX. */
int lumen_pw_hash(const char *password, const lumen_argon2_params *params, char *out, size_t n);
/* Hash with a given salt (tests, cross-checks). */
int lumen_pw_hash_salt(const char *password, const lumen_argon2_params *params, const uint8_t *salt, size_t salt_len,
                       char *out, size_t n);
/* 0 match, -EACCES mismatch, -EINVAL unusable hash, -ENOMEM. */
int lumen_pw_verify(const char *password, const char *phc);
bool lumen_pw_needs_rehash(const char *phc, const lumen_argon2_params *params);
/* Raw Argon2 (exposed for the RFC 9106 test vectors and the keyring KDF). */
int lumen_argon2(int algorithm, const lumen_argon2_params *params, const void *pass, size_t pass_len,
                 const void *salt, size_t salt_len, const void *key, size_t key_len, const void *ad, size_t ad_len,
                 uint8_t *out, size_t out_len);
bool lumen_ct_equal(const void *a, const void *b, size_t n);
void lumen_wipe(void *p, size_t n);

/* ---------------- login ---------------- */

typedef enum lumen_auth_result {
    LUMEN_AUTH_OK = 0,
    LUMEN_AUTH_DENIED,      /* unknown user or wrong password (indistinguishable to the caller's user) */
    LUMEN_AUTH_LOCKED,      /* account locked or has no password login ("!..." / "*") */
    LUMEN_AUTH_EXPIRED,     /* account expired */
    LUMEN_AUTH_PW_EXPIRED,  /* password expired: must change (credentials were right) */
    LUMEN_AUTH_DELAYED,     /* too soon after recent failures; *retry_after is set */
    LUMEN_AUTH_ERROR,       /* database or system error */
} lumen_auth_result;

typedef struct lumen_auth_opts {
    bool allow_empty;   /* accept an empty shadow hash with an empty password */
    bool no_faillog;    /* do not read or update the faillog (e.g. lock screen self-test) */
    int64_t now;        /* unix seconds; 0 = time(NULL) */
} lumen_auth_opts;

const char *lumen_auth_result_str(lumen_auth_result r);
/* Full login check against the loaded accounts. retry_after (may be NULL) gets seconds to wait on DELAYED. */
lumen_auth_result lumen_auth_check(const char *root, lumen_accounts *acc, const char *user, const char *password,
                                   const lumen_auth_opts *opts, int64_t *retry_after);

/* faillog: one "name:count:last_failure_unix" line per user. */
int lumen_faillog_get(const char *root, const char *user, unsigned *count, int64_t *last);
int lumen_faillog_record(const char *root, const char *user, bool success, int64_t now);
/* Seconds to wait after `count` consecutive failures: 0 below 3, then 2, 4, 8, 16, 30, 30, ... */
int64_t lumen_faillog_delay(unsigned count);

/* ---------------- lsudo timestamps ---------------- */

#define LUMEN_TS_LIFETIME 300 /* seconds */
/* `session` identifies the terminal or graphical session (e.g. "tty2", "seat0-1"); [A-Za-z0-9_.-]{1,64}. */
int lumen_ts_touch(const char *root, uint32_t uid, const char *session);
bool lumen_ts_valid(const char *root, uint32_t uid, const char *session);
int lumen_ts_clear(const char *root, uint32_t uid); /* all sessions of uid */

#endif
