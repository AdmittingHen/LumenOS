// SPDX-License-Identifier: MIT
// libauth: Argon2 known answers (RFC 9106 and the reference implementation), PHC, accounts files, edits,
// atomic saves, login checks, faillog, lsudo timestamps.
#define _GNU_SOURCE
#include "unit/check.h"
#include <lumen/auth.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const lumen_argon2_params FAST = { 256, 1, 1 };

/* ---------------- Argon2 ---------------- */

static void rfc9106_vectors(void)
{
    // RFC 9106 §5.1–5.3: password 32×0x01, salt 16×0x02, secret 8×0x03, AD 12×0x04, m=32, t=3, p=4, tag 32.
    uint8_t pw[32], salt[16], key[8], ad[12], tag[32];
    memset(pw, 1, sizeof(pw));
    memset(salt, 2, sizeof(salt));
    memset(key, 3, sizeof(key));
    memset(ad, 4, sizeof(ad));
    static const uint8_t want[3][32] = {
        { 0x51, 0x2b, 0x39, 0x1b, 0x6f, 0x11, 0x62, 0x97, 0x53, 0x71, 0xd3, 0x09, 0x19, 0x73, 0x42, 0x94,
          0xf8, 0x68, 0xe3, 0xbe, 0x39, 0x84, 0xf3, 0xc1, 0xa1, 0x3a, 0x4d, 0xb9, 0xfa, 0xbe, 0x4a, 0xcb },
        { 0xc8, 0x14, 0xd9, 0xd1, 0xdc, 0x7f, 0x37, 0xaa, 0x13, 0xf0, 0xd7, 0x7f, 0x24, 0x94, 0xbd, 0xa1,
          0xc8, 0xde, 0x6b, 0x01, 0x6d, 0xd3, 0x88, 0xd2, 0x99, 0x52, 0xa4, 0xc4, 0x67, 0x2b, 0x6c, 0xe8 },
        { 0x0d, 0x64, 0x0d, 0xf5, 0x8d, 0x78, 0x76, 0x6c, 0x08, 0xc0, 0x37, 0xa3, 0x4a, 0x8b, 0x53, 0xc9,
          0xd0, 0x1e, 0xf0, 0x45, 0x2d, 0x75, 0xb6, 0x5e, 0xb5, 0x25, 0x20, 0xe9, 0x6b, 0x01, 0xe6, 0x59 },
    };
    const lumen_argon2_params p = { 32, 3, 4 };
    for (int alg = 0; alg < 3; alg++) {
        CHECK_EQ(lumen_argon2(alg, &p, pw, 32, salt, 16, key, 8, ad, 12, tag, 32), 0);
        CHECK_MSG(memcmp(tag, want[alg], 32) == 0, "RFC 9106 vector for algorithm %d", alg);
    }
}

/* Generated with argon2-cffi (the reference implementation), salt "lumen-test-salt!". */
static const struct {
    const char *pw, *phc;
} REF[] = {
    { "correct horse battery staple",
      "$argon2id$v=19$m=1024,t=2,p=1$bHVtZW4tdGVzdC1zYWx0IQ$rCJUT5vZ4fI3bWwqxfY5WqvvWbA01xNzqDZAkiWGYug" },
    { "correct horse battery staple",
      "$argon2id$v=19$m=2048,t=3,p=4$bHVtZW4tdGVzdC1zYWx0IQ$aeQrNGxROAXOhLRpeXIeK2ErD+rPD0atl+XMMKh470k" },
    { "", "$argon2id$v=19$m=64,t=1,p=1$bHVtZW4tdGVzdC1zYWx0IQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw" },
    { "contrase\xc3\xb1" "a-\xc3\xb1" "and\xc3\xba",
      "$argon2id$v=19$m=512,t=1,p=2$bHVtZW4tdGVzdC1zYWx0IQ$/AXPSlQspWGVwzJSJA4rw1l2CnO5UCjW/eBbaBSKMw0" },
    { "xxx", "$argon2i$v=19$m=8,t=1,p=1$c2FsdHNhbHQ$MOFNnakiSVN63LPJyP7Q7tcdcgrM0U6r4LZuwxG9KzU" },
    { "xxx", "$argon2d$v=19$m=8,t=1,p=1$c2FsdHNhbHQ$iI2yzocZz9EZy5WGTyVdguJqZZ4gbX1Qpge8RKgm62k" },
};

static void reference_hashes(void)
{
    for (size_t i = 0; i < sizeof(REF) / sizeof(REF[0]); i++) {
        CHECK_MSG(lumen_pw_verify(REF[i].pw, REF[i].phc) == 0, "verify reference hash %zu", i);
        CHECK_EQ(lumen_pw_verify("wrong", REF[i].phc), -EACCES);
        lumen_phc phc;
        CHECK_EQ(lumen_phc_parse(REF[i].phc, &phc), 0);
        char again[LUMEN_PHC_MAX];
        CHECK_EQ(lumen_phc_format(&phc, again, sizeof(again)), 0);
        CHECK_STR(again, REF[i].phc);
        if (phc.algorithm == 2) { // our hasher reproduces the reference string exactly
            lumen_argon2_params p = { phc.m_kib, phc.t, phc.p };
            CHECK_EQ(lumen_pw_hash_salt(REF[i].pw, &p, phc.salt, phc.salt_len, again, sizeof(again)), 0);
            CHECK_STR(again, REF[i].phc);
        }
    }
}

static void phc_rejects(void)
{
    static const char *bad[] = {
        "",
        "argon2id$v=19$m=64,t=1,p=1$c2FsdHNhbHQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw",  // no leading $
        "$argon2x$v=19$m=64,t=1,p=1$c2FsdHNhbHQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw", // algorithm
        "$argon2id$v=16$m=64,t=1,p=1$c2FsdHNhbHQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw", // version 1.0
        "$argon2id$v=19$m=064,t=1,p=1$c2FsdHNhbHQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw", // leading zero
        "$argon2id$v=19$m=99999999,t=1,p=1$c2FsdHNhbHQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw", // memory bomb
        "$argon2id$v=19$m=64,t=0,p=1$c2FsdHNhbHQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw",
        "$argon2id$v=19$m=64,t=65,p=1$c2FsdHNhbHQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw",
        "$argon2id$v=19$m=64,t=1,p=0$c2FsdHNhbHQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw",
        "$argon2id$v=19$m=64,t=1,p=9$c2FsdHNhbHQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw", // m < 8p
        "$argon2id$v=19$m=64,t=1,p=1$c2FsdA$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw",       // salt < 8
        "$argon2id$v=19$m=64,t=1,p=1$c2FsdHNhbHQ$BCDwyn+z",                                     // hash < 16
        "$argon2id$v=19$m=64,t=1,p=1$c2FsdHNhbHQ=$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw", // padding
        "$argon2id$v=19$m=64,t=1,p=1$c2FsdHNhbHR$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw", // non-canonical
        "$argon2id$v=19$m=64,t=1,p=1$c2FsdHNhbHQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw$x",
        "$argon2id$v=19$m=64,t=1$c2FsdHNhbHQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw",
        "$argon2id$v=19$m=64,t=1,p=1,keyid=1$c2FsdHNhbHQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw",
        "$argon2id$v=19$m=4294967296,t=1,p=1$c2FsdHNhbHQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw",
    };
    lumen_phc phc;
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK_MSG(lumen_phc_parse(bad[i], &phc) == -EINVAL, "reject %zu: %s", i, bad[i]);
        CHECK_EQ(lumen_pw_verify("x", bad[i]), -EINVAL);
    }
}

static void base64(void)
{
    uint8_t in[21], out[21];
    char enc[40];
    for (size_t n = 0; n <= 20; n++) {
        for (size_t i = 0; i < n; i++)
            in[i] = (uint8_t)(i * 37 + n);
        size_t e = lumen_b64_encode(in, n, enc, sizeof(enc));
        CHECK_EQ(e, strlen(enc));
        CHECK(strchr(enc, '=') == NULL);
        CHECK_EQ(lumen_b64_decode(enc, e, out, sizeof(out)), (int)n);
        CHECK(memcmp(in, out, n) == 0);
    }
    CHECK_EQ(lumen_b64_encode(in, 20, enc, 27), 0); // too small (needs 27 + NUL)
    CHECK_EQ(lumen_b64_decode("A", 1, out, sizeof(out)), -EINVAL);
    CHECK_EQ(lumen_b64_decode("A-B_", 4, out, sizeof(out)), -EINVAL); // url-safe alphabet is not PHC
}

static void hashing(void)
{
    char a[LUMEN_PHC_MAX], b[LUMEN_PHC_MAX];
    CHECK_EQ(lumen_pw_hash("hunter2", &FAST, a, sizeof(a)), 0);
    CHECK_EQ(lumen_pw_hash("hunter2", &FAST, b, sizeof(b)), 0);
    CHECK(strcmp(a, b) != 0); // fresh salts
    static const char fast_pfx[] = "$argon2id$v=19$m=256,t=1,p=1$";
    CHECK(!strncmp(a, fast_pfx, sizeof(fast_pfx) - 1));
    CHECK_EQ(lumen_pw_verify("hunter2", a), 0);
    CHECK_EQ(lumen_pw_verify("hunter3", b), -EACCES);
    CHECK(lumen_pw_needs_rehash(a, NULL));   // below the default cost
    CHECK(!lumen_pw_needs_rehash(a, &FAST));
    CHECK(lumen_pw_needs_rehash(REF[4].phc, &FAST)); // argon2i
    CHECK(lumen_pw_needs_rehash("!", NULL));
    CHECK_EQ(lumen_pw_hash("x", &FAST, a, 40), -ENOSPC);
    // The default parameters work and produce the documented string.
    CHECK_EQ(lumen_pw_hash("default", NULL, a, sizeof(a)), 0);
    static const char def_pfx[] = "$argon2id$v=19$m=65536,t=3,p=1$";
    CHECK(!strncmp(a, def_pfx, sizeof(def_pfx) - 1));
    CHECK_EQ(lumen_pw_verify("default", a), 0);
    CHECK(lumen_ct_equal("abc", "abc", 3) && !lumen_ct_equal("abc", "abd", 3));
}

/* ---------------- accounts ---------------- */

static const char PASSWD[] = "root:x:0:0:root:/root:/bin/lsh\n"
                             "ben:x:1000:1000:Ben,,,:/home/ben:/bin/lsh\n"
                             "svc_logd:x:101:101::/var/empty:\n";
static const char GROUP[] = "root:x:0:\n"
                            "wheel:x:10:ben\n"
                            "audio:x:63:ben,root\n"
                            "ben:x:1000:\n"
                            "svc_logd:x:101:\n"
                            "games:!:20:\n"
                            "staff::50:\n";
static const char SHADOW[] = "root:!:19000::::::\n"
                             "ben:$argon2id$v=19$m=64,t=1,p=1$bHVtZW4tdGVzdC1zYWx0IQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw"
                             ":19000:0:99999:7:::\n"
                             "svc_logd:*:19000::::::\n";

static void load_strings(lumen_accounts *a)
{
    memset(a, 0, sizeof(*a));
    CHECK_EQ(lumen_passwd_parse(a, PASSWD, strlen(PASSWD), NULL), 0);
    CHECK_EQ(lumen_group_parse(a, GROUP, strlen(GROUP), NULL), 0);
    CHECK_EQ(lumen_shadow_parse(a, SHADOW, strlen(SHADOW), NULL), 0);
}

static void parse_and_format(void)
{
    lumen_accounts a;
    load_strings(&a);
    CHECK_EQ(a.nusers, 3);
    CHECK_EQ(a.ngroups, 7); // the group password field ('x', '!', empty) round-trips
    const lumen_user *ben = lumen_user_by_name(&a, "ben");
    CHECK(ben && ben->uid == 1000 && !strcmp(ben->gecos, "Ben,,,") && !strcmp(ben->home, "/home/ben"));
    CHECK(lumen_user_by_uid(&a, 101) && !strcmp(lumen_user_by_uid(&a, 101)->shell, ""));
    CHECK(lumen_user_in_group(&a, "ben", "wheel"));
    CHECK(lumen_user_in_group(&a, "ben", "ben")); // primary
    CHECK(!lumen_user_in_group(&a, "svc_logd", "wheel"));
    uint32_t gids[8];
    CHECK_EQ(lumen_user_gids(&a, "ben", gids, 8), 3);
    CHECK(gids[0] == 1000 && gids[1] == 10 && gids[2] == 63);
    lumen_shadow *s = lumen_shadow_by_name(&a, "ben");
    CHECK(s && s->last_change == 19000 && s->min_days == 0 && s->max_days == 99999 && s->warn_days == 7 &&
          s->inactive_days == -1 && s->expire == -1);
    char *p = lumen_passwd_format(&a), *g = lumen_group_format(&a), *sh = lumen_shadow_format(&a);
    CHECK_STR(p, PASSWD);
    CHECK_STR(g, GROUP);
    CHECK_STR(sh, SHADOW);
    free(p);
    free(g);
    free(sh);
    lumen_accounts_free(&a);
}

static void parse_rejects(void)
{
    static const struct {
        int file; /* 0 passwd, 1 group, 2 shadow */
        const char *text;
        unsigned line;
    } bad[] = {
        { 0, "root:x:0:0:root:/root\n", 1 },                         // 6 fields
        { 0, "root:x:0:0:root:/root:/bin/lsh:extra\n", 1 },
        { 0, "root:x:0:0:root:/root:/bin/lsh\nroot:x:1:1::/r:/bin/lsh\n", 2 }, // duplicate
        { 0, "Root:x:0:0::/root:/bin/lsh\n", 1 },                    // uppercase
        { 0, "1root:x:0:0::/root:/bin/lsh\n", 1 },
        { 0, "root:$1$abc:0:0::/root:/bin/lsh\n", 1 },               // hash in passwd
        { 0, "root:x:-1:0::/root:/bin/lsh\n", 1 },
        { 0, "root:x:4294967295:0::/root:/bin/lsh\n", 1 },
        { 0, "root:x:00:0::/root:/bin/lsh\n", 1 },
        { 0, "root:x:0:0::root:/bin/lsh\n", 1 },                     // relative home
        { 0, "root:x:0:0::/root:lsh\n", 1 },
        { 0, "root:x:0:0::/root:/bin/lsh\n\nben:x:1:1::/h:/bin/lsh\n", 2 }, // blank line
        { 0, "root:x:0:0:a\tb:/root:/bin/lsh\n", 1 },                // control character
        { 1, "wheel:x:10:ben,\n", 1 },                               // trailing comma
        { 1, "wheel:x:10:ben,,root\n", 1 },
        { 1, "wheel:x:10:ben,ben\n", 1 },
        { 1, "wheel:secret:10:\n", 1 },
        { 1, "wheel:x:10\n", 1 },
        { 2, "root:!:19000:::::\n", 1 },                             // 8 fields
        { 2, "root:!:19000::::::x\n", 1 },                           // reserved
        { 2, "root:!:abc::::::\n", 1 },
        { 2, "root:! x:19000::::::\n", 1 },                          // space in hash
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        lumen_accounts a = { 0 };
        lumen_parse_error e = { 0 };
        int r = bad[i].file == 0   ? lumen_passwd_parse(&a, bad[i].text, strlen(bad[i].text), &e)
                : bad[i].file == 1 ? lumen_group_parse(&a, bad[i].text, strlen(bad[i].text), &e)
                                   : lumen_shadow_parse(&a, bad[i].text, strlen(bad[i].text), &e);
        CHECK_MSG(r == -EBADMSG, "reject case %zu", i);
        CHECK_MSG(e.line == bad[i].line, "case %zu: line %u, expected %u (%s)", i, e.line, bad[i].line, e.what);
        CHECK(a.nusers == 0 && a.ngroups == 0 && a.nshadow == 0); // nothing half-loaded
        lumen_accounts_free(&a);
    }
    lumen_accounts a = { 0 };
    CHECK_EQ(lumen_passwd_parse(&a, "root:x:0:0::/root:/bin/lsh\0", 27, NULL), -EBADMSG);
    CHECK_EQ(lumen_passwd_parse(&a, "root:x:0:0::/root:/bin/lsh", 26, NULL), 0); // no final newline is fine
    lumen_accounts_free(&a);
    CHECK(lumen_name_valid("_apt") && lumen_name_valid("machine$") && lumen_name_valid("a-b_c9"));
    CHECK(!lumen_name_valid("a$b") && !lumen_name_valid("") && !lumen_name_valid("-x") &&
          !lumen_name_valid("abcdefghijklmnopqrstuvwxyz0123456"));
}

static void edits(void)
{
    lumen_accounts a;
    load_strings(&a);
    const char *groups[] = { "wheel", "audio", NULL };
    lumen_user_spec sp = { .name = "ana", .uid = LUMEN_UID_INVALID, .gid = LUMEN_UID_INVALID,
                           .gecos = "Ana Torres", .groups = groups };
    uint32_t uid;
    CHECK_EQ(lumen_user_add(&a, &sp, &uid), 0);
    CHECK_EQ(uid, 1001);
    const lumen_user *ana = lumen_user_by_name(&a, "ana");
    CHECK(ana && ana->gid == 1001 && !strcmp(ana->home, "/home/ana") && !strcmp(ana->shell, "/bin/lsh"));
    CHECK(lumen_group_by_name(&a, "ana") && lumen_group_by_name(&a, "ana")->gid == 1001);
    CHECK(lumen_user_in_group(&a, "ana", "wheel") && lumen_user_in_group(&a, "ana", "audio"));
    CHECK_STR(lumen_shadow_by_name(&a, "ana")->hash, "!"); // no password until one is set
    CHECK_EQ(lumen_user_add(&a, &sp, NULL), -EEXIST);
    sp.name = "bad\nname";
    CHECK_EQ(lumen_user_add(&a, &sp, NULL), -EINVAL);
    const char *nogroup[] = { "nosuch", NULL };
    lumen_user_spec sp2 = { .name = "cat", .uid = LUMEN_UID_INVALID, .gid = LUMEN_UID_INVALID, .groups = nogroup };
    CHECK_EQ(lumen_user_add(&a, &sp2, NULL), -ENOENT);
    CHECK(!lumen_group_by_name(&a, "cat")); // failed add leaves nothing behind
    lumen_user_spec sp3 = { .name = "dee", .uid = 1000, .gid = LUMEN_UID_INVALID };
    CHECK_EQ(lumen_user_add(&a, &sp3, NULL), -EEXIST); // uid taken

    // Field injection: separators and newlines must never reach the files.
    CHECK_EQ(lumen_user_set_field(&a, "ana", "gecos", "x\nevil:x:0:0::/root:/bin/lsh"), -EINVAL);
    CHECK_EQ(lumen_user_set_field(&a, "ana", "gecos", "a:b"), -EINVAL);
    CHECK_EQ(lumen_user_set_field(&a, "ana", "shell", "/bin/sh\n"), -EINVAL);
    CHECK_EQ(lumen_user_set_field(&a, "ana", "home", "relative"), -EINVAL);
    CHECK_EQ(lumen_user_set_field(&a, "ana", "uid", "0"), -EINVAL);
    CHECK_EQ(lumen_user_set_field(&a, "ana", "gecos", "Ana T."), 0);
    CHECK_EQ(lumen_user_set_field(&a, "ana", "shell", "/bin/zsh"), 0);

    CHECK_EQ(lumen_user_lock(&a, "ben", true), 0);
    CHECK(lumen_shadow_by_name(&a, "ben")->hash[0] == '!' && lumen_shadow_by_name(&a, "ben")->hash[1] == '$');
    CHECK_EQ(lumen_user_lock(&a, "ben", true), 0); // idempotent
    CHECK_EQ(lumen_user_lock(&a, "ben", false), 0);
    CHECK(lumen_shadow_by_name(&a, "ben")->hash[0] == '$');

    uint32_t gid;
    CHECK_EQ(lumen_group_add(&a, "video", LUMEN_UID_INVALID, &gid), 0);
    CHECK_EQ(gid, 100);
    CHECK_EQ(lumen_group_add(&a, "video2", 10, NULL), -EEXIST);
    CHECK_EQ(lumen_group_add_member(&a, "video", "ana"), 0);
    CHECK_EQ(lumen_group_add_member(&a, "video", "ghost"), -EINVAL);
    CHECK_EQ(lumen_group_del(&a, "ben"), -EBUSY); // ben's primary group

    CHECK_EQ(lumen_user_del(&a, "ana"), 0);
    CHECK(!lumen_user_by_name(&a, "ana") && !lumen_shadow_by_name(&a, "ana") && !lumen_group_by_name(&a, "ana"));
    CHECK(!lumen_user_in_group(&a, "ana", "wheel"));
    CHECK_EQ(lumen_group_by_name(&a, "wheel")->nmembers, 1);
    CHECK_EQ(lumen_group_by_name(&a, "video")->nmembers, 0);
    CHECK_EQ(lumen_user_del(&a, "ana"), -ENOENT);
    // Everything still formats into files that parse.
    char *p = lumen_passwd_format(&a), *g = lumen_group_format(&a), *s = lumen_shadow_format(&a);
    lumen_accounts b = { 0 };
    CHECK_EQ(lumen_passwd_parse(&b, p, strlen(p), NULL), 0);
    CHECK_EQ(lumen_group_parse(&b, g, strlen(g), NULL), 0);
    CHECK_EQ(lumen_shadow_parse(&b, s, strlen(s), NULL), 0);
    free(p);
    free(g);
    free(s);
    lumen_accounts_free(&b);
    lumen_accounts_free(&a);
}

static char ROOT_DIR[64];

static void write_text(const char *rel, const char *text, mode_t mode)
{
    char path[256];
    snprintf(path, sizeof(path), "%s%s", ROOT_DIR, rel);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, text, strlen(text)), (ssize_t)strlen(text));
    close(fd);
}

static mode_t mode_of(const char *rel)
{
    char path[256];
    struct stat st;
    snprintf(path, sizeof(path), "%s%s", ROOT_DIR, rel);
    return stat(path, &st) == 0 ? st.st_mode & 07777 : (mode_t)-1;
}

static void make_root(void)
{
    snprintf(ROOT_DIR, sizeof(ROOT_DIR), "/tmp/lumen-auth-XXXXXX");
    CHECK(mkdtemp(ROOT_DIR) != NULL);
    char etc[96];
    snprintf(etc, sizeof(etc), "%s/etc", ROOT_DIR);
    mkdir(etc, 0755);
    write_text("/etc/passwd", PASSWD, 0644);
    write_text("/etc/group", GROUP, 0644);
    write_text("/etc/shadow", SHADOW, 0600);
}

static void load_save(void)
{
    make_root();
    lumen_accounts a;
    lumen_parse_error e;
    CHECK_EQ(lumen_accounts_load(ROOT_DIR, LUMEN_ACCOUNTS_NEED_SHADOW, &a, &e), 0);
    CHECK(a.have_shadow && a.nusers == 3);
    lumen_user_spec sp = { .name = "ana", .uid = LUMEN_UID_INVALID, .gid = LUMEN_UID_INVALID };
    CHECK_EQ(lumen_user_add(&a, &sp, NULL), 0);
    CHECK_EQ(lumen_accounts_save(ROOT_DIR, &a), 0);
    CHECK_EQ(mode_of("/etc/passwd"), 0644);
    CHECK_EQ(mode_of("/etc/group"), 0644);
    CHECK_EQ(mode_of("/etc/shadow"), 0600);
    CHECK_EQ(mode_of("/etc/shadow-"), 0600); // the previous version is kept, still private
    CHECK_EQ(mode_of("/etc/passwd-"), 0644);
    CHECK_EQ(mode_of("/etc/passwd+"), (mode_t)-1); // no temp file left behind
    lumen_accounts b;
    CHECK_EQ(lumen_accounts_load(ROOT_DIR, LUMEN_ACCOUNTS_NEED_SHADOW, &b, NULL), 0);
    CHECK(lumen_user_by_name(&b, "ana") && lumen_group_by_name(&b, "ana") && lumen_shadow_by_name(&b, "ana"));
    lumen_accounts_free(&b);
    // A corrupt file is reported with its line and never rewritten.
    write_text("/etc/group", "root:x:0:\nwheel:x:ten:\n", 0644);
    CHECK_EQ(lumen_accounts_load(ROOT_DIR, LUMEN_ACCOUNTS_NEED_SHADOW, &b, &e), -EBADMSG);
    CHECK_STR(e.file, "group");
    CHECK_EQ(e.line, 2);
    // A missing file is an error, with the file named.
    char path[256];
    snprintf(path, sizeof(path), "%s/etc/shadow", ROOT_DIR);
    unlink(path);
    CHECK_EQ(lumen_accounts_load(ROOT_DIR, 0, &b, &e), -EBADMSG); // group is still corrupt and read first
    write_text("/etc/group", GROUP, 0644);
    CHECK_EQ(lumen_accounts_load(ROOT_DIR, LUMEN_ACCOUNTS_NEED_SHADOW, &b, &e), -ENOENT);
    CHECK_STR(e.file, "shadow");
    lumen_accounts nos = a;
    nos.have_shadow = false;
    CHECK_EQ(lumen_accounts_save(ROOT_DIR, &nos), -EPERM); // never save without the shadow data
    lumen_accounts_free(&a);
}

/* ---------------- login ---------------- */

static void login(void)
{
    make_root();
    lumen_accounts a;
    CHECK_EQ(lumen_accounts_load(ROOT_DIR, LUMEN_ACCOUNTS_NEED_SHADOW, &a, NULL), 0);
    char phc[LUMEN_PHC_MAX];
    CHECK_EQ(lumen_pw_hash("s3cret", &FAST, phc, sizeof(phc)), 0);
    lumen_shadow *s = lumen_shadow_by_name(&a, "ben");
    free(s->hash);
    s->hash = strdup(phc);
    s->last_change = 19000;
    s->max_days = -1;
    int64_t now = 20000LL * 86400, wait;
    lumen_auth_opts o = { .now = now };

    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "s3cret", &o, NULL), LUMEN_AUTH_OK);
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ghost", "s3cret", &o, NULL), LUMEN_AUTH_DENIED);
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "../etc", "x", &o, NULL), LUMEN_AUTH_DENIED);
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "svc_logd", "", &o, NULL), LUMEN_AUTH_DENIED); // "*"
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "root", "", &o, NULL), LUMEN_AUTH_DENIED);     // "!"

    // Failures: two are free, the third starts the delay.
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "nope", &o, NULL), LUMEN_AUTH_DENIED);
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "nope", &o, NULL), LUMEN_AUTH_DENIED);
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "nope", &o, NULL), LUMEN_AUTH_DENIED);
    unsigned count;
    int64_t last;
    CHECK_EQ(lumen_faillog_get(ROOT_DIR, "ben", &count, &last), 0);
    CHECK(count == 3 && last == now);
    CHECK_EQ(mode_of("/var/lib/lumen/faillog"), 0600);
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "s3cret", &o, &wait), LUMEN_AUTH_DELAYED); // even when right
    CHECK_EQ(wait, 2);
    o.now = now + 2;
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "nope", &o, NULL), LUMEN_AUTH_DENIED); // 4th failure
    o.now = now + 3;
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "s3cret", &o, &wait), LUMEN_AUTH_DELAYED);
    CHECK_EQ(wait, 3); // 4 s after the 4th failure at now+2
    o.now = now + 6;
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "s3cret", &o, NULL), LUMEN_AUTH_OK);
    CHECK_EQ(lumen_faillog_get(ROOT_DIR, "ben", &count, &last), 0);
    CHECK_EQ(count, 0); // success clears
    CHECK(lumen_faillog_delay(0) == 0 && lumen_faillog_delay(2) == 0 && lumen_faillog_delay(3) == 2 &&
          lumen_faillog_delay(6) == 16 && lumen_faillog_delay(7) == 30 && lumen_faillog_delay(500) == 30);
    o.no_faillog = true;

    // Locked: a guess gets "denied"; only the right password learns the account is locked.
    CHECK_EQ(lumen_user_lock(&a, "ben", true), 0);
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "nope", &o, NULL), LUMEN_AUTH_DENIED);
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "s3cret", &o, NULL), LUMEN_AUTH_LOCKED);
    CHECK_EQ(lumen_user_lock(&a, "ben", false), 0);

    // Expiry.
    s = lumen_shadow_by_name(&a, "ben");
    s->expire = 20000;
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "s3cret", &o, NULL), LUMEN_AUTH_EXPIRED);
    s->expire = 20001;
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "s3cret", &o, NULL), LUMEN_AUTH_OK);
    s->max_days = 999;
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "s3cret", &o, NULL), LUMEN_AUTH_PW_EXPIRED);
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "nope", &o, NULL), LUMEN_AUTH_DENIED); // only with the right one
    s->max_days = -1;
    s->last_change = 0; // "must change at next login"
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "s3cret", &o, NULL), LUMEN_AUTH_PW_EXPIRED);
    s->last_change = 19000;

    // Empty password: refused unless explicitly allowed.
    free(s->hash);
    s->hash = strdup("");
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "", &o, NULL), LUMEN_AUTH_DENIED);
    lumen_auth_opts oe = o;
    oe.allow_empty = true;
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "", &oe, NULL), LUMEN_AUTH_OK);
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "x", &oe, NULL), LUMEN_AUTH_DENIED);

    // An unusable stored hash denies (and does not crash or allocate wildly).
    free(s->hash);
    s->hash = strdup("$argon2id$v=19$m=99999999,t=1,p=1$c2FsdHNhbHQ$BCDwyn+zdyQBW3wm8WVpgc5NYje0W+6JBJYuw0N9wzw");
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "x", &o, NULL), LUMEN_AUTH_DENIED);

    // set_password with the default cost, then a login.
    CHECK_EQ(lumen_user_set_password(&a, "ben", "new pass \xc3\xb1", 20000), 0);
    CHECK(!lumen_pw_needs_rehash(lumen_shadow_by_name(&a, "ben")->hash, NULL));
    CHECK_EQ(lumen_auth_check(ROOT_DIR, &a, "ben", "new pass \xc3\xb1", &o, NULL), LUMEN_AUTH_OK);
    CHECK_EQ(lumen_shadow_by_name(&a, "ben")->last_change, 20000);
    lumen_accounts_free(&a);
}

static void timestamps(void)
{
    make_root();
    CHECK(!lumen_ts_valid(ROOT_DIR, 1000, "tty2"));
    CHECK_EQ(lumen_ts_touch(ROOT_DIR, 1000, "tty2"), 0);
    CHECK(lumen_ts_valid(ROOT_DIR, 1000, "tty2"));
    CHECK(!lumen_ts_valid(ROOT_DIR, 1000, "tty3")); // per session
    CHECK(!lumen_ts_valid(ROOT_DIR, 1001, "tty2")); // per user
    CHECK_EQ(mode_of("/run/lumen/lsudo"), 0700);
    CHECK_EQ(mode_of("/run/lumen/lsudo/1000-tty2"), 0600);
    CHECK_EQ(lumen_ts_touch(ROOT_DIR, 1000, "../x"), -EINVAL);
    CHECK_EQ(lumen_ts_touch(ROOT_DIR, 1000, ".."), -EINVAL);
    CHECK(!lumen_ts_valid(ROOT_DIR, 1000, "a/b"));
    // Expired, future-dated and other-boot stamps are invalid.
    char bootid[64] = "none";
    FILE *f = fopen("/proc/sys/kernel/random/boot_id", "r");
    if (f) {
        if (fgets(bootid, sizeof(bootid), f))
            bootid[strcspn(bootid, "\n")] = 0;
        fclose(f);
    }
    char text[128];
    snprintf(text, sizeof(text), "%s -1000\n", bootid);
    write_text("/run/lumen/lsudo/1000-tty2", text, 0600);
    CHECK(!lumen_ts_valid(ROOT_DIR, 1000, "tty2"));
    snprintf(text, sizeof(text), "%s 9999999999\n", bootid);
    write_text("/run/lumen/lsudo/1000-tty2", text, 0600);
    CHECK(!lumen_ts_valid(ROOT_DIR, 1000, "tty2"));
    write_text("/run/lumen/lsudo/1000-tty2", "00000000-0000-0000-0000-000000000000 1\n", 0600);
    CHECK(!lumen_ts_valid(ROOT_DIR, 1000, "tty2"));
    // A stamp anyone else could have written is not trusted.
    CHECK_EQ(lumen_ts_touch(ROOT_DIR, 1000, "tty2"), 0);
    char path[256];
    snprintf(path, sizeof(path), "%s/run/lumen/lsudo/1000-tty2", ROOT_DIR);
    chmod(path, 0666);
    CHECK(!lumen_ts_valid(ROOT_DIR, 1000, "tty2"));
    CHECK_EQ(lumen_ts_touch(ROOT_DIR, 1000, "tty2"), 0);
    CHECK(lumen_ts_valid(ROOT_DIR, 1000, "tty2"));
    snprintf(path, sizeof(path), "%s/run/lumen/lsudo", ROOT_DIR);
    chmod(path, 0777);
    CHECK(!lumen_ts_valid(ROOT_DIR, 1000, "tty2"));
    chmod(path, 0700);
    CHECK_EQ(lumen_ts_touch(ROOT_DIR, 1000, "seat0-1"), 0);
    CHECK_EQ(lumen_ts_touch(ROOT_DIR, 1001, "tty2"), 0);
    CHECK_EQ(lumen_ts_clear(ROOT_DIR, 1000), 0);
    CHECK(!lumen_ts_valid(ROOT_DIR, 1000, "tty2") && !lumen_ts_valid(ROOT_DIR, 1000, "seat0-1"));
    CHECK(lumen_ts_valid(ROOT_DIR, 1001, "tty2")); // others untouched
}

int main(void)
{
    RUN(rfc9106_vectors);
    RUN(reference_hashes);
    RUN(phc_rejects);
    RUN(base64);
    RUN(hashing);
    RUN(parse_and_format);
    RUN(parse_rejects);
    RUN(edits);
    RUN(load_save);
    RUN(login);
    RUN(timestamps);
    return check_report("unit.auth");
}
