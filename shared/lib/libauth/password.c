// SPDX-License-Identifier: MIT
// Argon2 password hashing (Monocypher) in PHC string format, constant-time verification.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <lumen/auth.h>
#include "monocypher.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

const lumen_argon2_params LUMEN_ARGON2_DEFAULT = { 65536, 3, 1 };

#define SALT_LEN 16
#define HASH_LEN 32

static const char *ALG_NAME[3] = { "argon2d", "argon2i", "argon2id" };

void lumen_wipe(void *p, size_t n) { crypto_wipe(p, n); }

bool lumen_ct_equal(const void *a, const void *b, size_t n)
{
    const volatile uint8_t *x = a, *y = b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++)
        d |= (uint8_t)(x[i] ^ y[i]);
    return d == 0;
}

/* ---------------- base64 (standard alphabet, unpadded, as PHC requires) ---------------- */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t lumen_b64_encode(const uint8_t *in, size_t n, char *out, size_t cap)
{
    size_t need = n / 3 * 4 + (n % 3 ? n % 3 + 1 : 0);
    if (need + 1 > cap)
        return 0;
    size_t o = 0, i = 0;
    for (; i + 3 <= n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (uint32_t)in[i + 1] << 8 | in[i + 2];
        out[o++] = B64[v >> 18 & 63];
        out[o++] = B64[v >> 12 & 63];
        out[o++] = B64[v >> 6 & 63];
        out[o++] = B64[v & 63];
    }
    if (n - i == 1) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = B64[v >> 18 & 63];
        out[o++] = B64[v >> 12 & 63];
    } else if (n - i == 2) {
        uint32_t v = (uint32_t)in[i] << 16 | (uint32_t)in[i + 1] << 8;
        out[o++] = B64[v >> 18 & 63];
        out[o++] = B64[v >> 12 & 63];
        out[o++] = B64[v >> 6 & 63];
    }
    out[o] = 0;
    return o;
}

static int b64_val(char c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

int lumen_b64_decode(const char *in, size_t n, uint8_t *out, size_t cap)
{
    if (n % 4 == 1)
        return -EINVAL;
    size_t o = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        int v = b64_val(in[i]);
        if (v < 0)
            return -EINVAL;
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= cap)
                return -EINVAL;
            out[o++] = (uint8_t)(acc >> bits);
        }
    }
    if (bits && (acc & ((1u << bits) - 1))) // canonical encoding: leftover bits must be zero
        return -EINVAL;
    return (int)o;
}

/* ---------------- PHC ---------------- */

/* Parse a decimal uint32 with no leading zeros (except "0"), advancing *s. */
static int parse_u32(const char **s, uint32_t *v)
{
    const char *p = *s;
    if (*p < '0' || *p > '9' || (p[0] == '0' && p[1] >= '0' && p[1] <= '9'))
        return -EINVAL;
    uint64_t x = 0;
    while (*p >= '0' && *p <= '9') {
        x = x * 10 + (uint64_t)(*p - '0');
        if (x > UINT32_MAX)
            return -EINVAL;
        p++;
    }
    *v = (uint32_t)x;
    *s = p;
    return 0;
}

static int expect(const char **s, const char *lit)
{
    size_t n = strlen(lit);
    if (strncmp(*s, lit, n))
        return -EINVAL;
    *s += n;
    return 0;
}

int lumen_phc_parse(const char *s, lumen_phc *out)
{
    if (!s || !out || strlen(s) >= LUMEN_PHC_MAX)
        return -EINVAL;
    memset(out, 0, sizeof(*out));
    const char *p = s;
    if (*p++ != '$')
        return -EINVAL;
    int alg = -1;
    for (int i = 2; i >= 0; i--) { // longest first: argon2id before argon2i
        size_t n = strlen(ALG_NAME[i]);
        if (!strncmp(p, ALG_NAME[i], n) && p[n] == '$') {
            alg = i;
            p += n + 1;
            break;
        }
    }
    if (alg < 0)
        return -EINVAL;
    out->algorithm = alg;
    if (expect(&p, "v=") || parse_u32(&p, &out->version) || out->version != 19 || expect(&p, "$m=") ||
        parse_u32(&p, &out->m_kib) || expect(&p, ",t=") || parse_u32(&p, &out->t) || expect(&p, ",p=") ||
        parse_u32(&p, &out->p) || expect(&p, "$"))
        return -EINVAL;
    if (out->p < 1 || out->p > LUMEN_ARGON2_MAX_P || out->t < 1 || out->t > LUMEN_ARGON2_MAX_T ||
        out->m_kib < 8 * out->p || out->m_kib > LUMEN_ARGON2_MAX_M_KIB)
        return -EINVAL;
    const char *salt = p, *dollar = strchr(p, '$');
    if (!dollar)
        return -EINVAL;
    int n = lumen_b64_decode(salt, (size_t)(dollar - salt), out->salt, sizeof(out->salt));
    if (n < 8)
        return -EINVAL;
    out->salt_len = (size_t)n;
    const char *hash = dollar + 1;
    n = lumen_b64_decode(hash, strlen(hash), out->hash, sizeof(out->hash));
    if (n < 16)
        return -EINVAL;
    out->hash_len = (size_t)n;
    return 0;
}

int lumen_phc_format(const lumen_phc *phc, char *out, size_t n)
{
    if (!phc || phc->algorithm < 0 || phc->algorithm > 2)
        return -EINVAL;
    char salt[96], hash[96];
    if (!lumen_b64_encode(phc->salt, phc->salt_len, salt, sizeof(salt)) ||
        !lumen_b64_encode(phc->hash, phc->hash_len, hash, sizeof(hash)))
        return -EINVAL;
    int r = snprintf(out, n, "$%s$v=19$m=%u,t=%u,p=%u$%s$%s", ALG_NAME[phc->algorithm], phc->m_kib, phc->t, phc->p,
                     salt, hash);
    return r < 0 || (size_t)r >= n ? -ENOSPC : 0;
}

/* ---------------- Argon2 ---------------- */

int lumen_argon2(int algorithm, const lumen_argon2_params *params, const void *pass, size_t pass_len,
                 const void *salt, size_t salt_len, const void *key, size_t key_len, const void *ad, size_t ad_len,
                 uint8_t *out, size_t out_len)
{
    if (algorithm < 0 || algorithm > 2 || !params || params->p < 1 || params->t < 1 ||
        params->m_kib < 8 * params->p || params->m_kib > LUMEN_ARGON2_MAX_M_KIB || out_len < 4 || out_len > 1024 ||
        pass_len > UINT32_MAX || salt_len < 8 || salt_len > UINT32_MAX || key_len > UINT32_MAX ||
        ad_len > UINT32_MAX)
        return -EINVAL;
    // Monocypher rounds memory down to a multiple of 4 * lanes blocks, as the reference implementation does.
    void *work = malloc((size_t)params->m_kib * 1024);
    if (!work)
        return -ENOMEM;
    crypto_argon2_config cfg = { .algorithm = (uint32_t)algorithm,
                                 .nb_blocks = params->m_kib,
                                 .nb_passes = params->t,
                                 .nb_lanes = params->p };
    crypto_argon2_inputs in = { .pass = pass, .salt = salt, .pass_size = (uint32_t)pass_len,
                                .salt_size = (uint32_t)salt_len };
    crypto_argon2_extras ex = { .key = key, .ad = ad, .key_size = (uint32_t)key_len, .ad_size = (uint32_t)ad_len };
    crypto_argon2(out, (uint32_t)out_len, work, cfg, in, ex);
    crypto_wipe(work, (size_t)params->m_kib * 1024);
    free(work);
    return 0;
}

int lumen_pw_hash_salt(const char *password, const lumen_argon2_params *params, const uint8_t *salt, size_t salt_len,
                       char *out, size_t n)
{
    if (!password || !salt || salt_len > sizeof(((lumen_phc *)0)->salt))
        return -EINVAL;
    if (!params)
        params = &LUMEN_ARGON2_DEFAULT;
    lumen_phc phc = { .algorithm = CRYPTO_ARGON2_ID, .version = 19, .m_kib = params->m_kib, .t = params->t,
                      .p = params->p, .salt_len = salt_len, .hash_len = HASH_LEN };
    memcpy(phc.salt, salt, salt_len);
    int r = lumen_argon2(CRYPTO_ARGON2_ID, params, password, strlen(password), salt, salt_len, NULL, 0, NULL, 0,
                         phc.hash, HASH_LEN);
    if (r == 0)
        r = lumen_phc_format(&phc, out, n);
    crypto_wipe(&phc, sizeof(phc));
    return r;
}

int lumen_pw_hash(const char *password, const lumen_argon2_params *params, char *out, size_t n)
{
    uint8_t salt[SALT_LEN];
    size_t got = 0;
    while (got < sizeof(salt)) {
        ssize_t r = getrandom(salt + got, sizeof(salt) - got, 0);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        got += (size_t)r;
    }
    return lumen_pw_hash_salt(password, params, salt, sizeof(salt), out, n);
}

int lumen_pw_verify(const char *password, const char *stored)
{
    lumen_phc phc;
    if (!password || lumen_phc_parse(stored, &phc) < 0)
        return -EINVAL;
    uint8_t calc[64];
    lumen_argon2_params p = { phc.m_kib, phc.t, phc.p };
    int r = lumen_argon2(phc.algorithm, &p, password, strlen(password), phc.salt, phc.salt_len, NULL, 0, NULL, 0, calc,
                         phc.hash_len);
    if (r == 0)
        r = lumen_ct_equal(calc, phc.hash, phc.hash_len) ? 0 : -EACCES;
    crypto_wipe(calc, sizeof(calc));
    crypto_wipe(&phc, sizeof(phc));
    return r;
}

bool lumen_pw_needs_rehash(const char *stored, const lumen_argon2_params *params)
{
    lumen_phc phc;
    if (!params)
        params = &LUMEN_ARGON2_DEFAULT;
    if (lumen_phc_parse(stored, &phc) < 0)
        return true;
    return phc.algorithm != CRYPTO_ARGON2_ID || phc.m_kib < params->m_kib || phc.t < params->t ||
           phc.hash_len < HASH_LEN || phc.salt_len < SALT_LEN;
}
