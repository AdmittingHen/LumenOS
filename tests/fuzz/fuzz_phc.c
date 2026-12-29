// SPDX-License-Identifier: MIT
// PHC strings: never crash; accepted strings are canonical (format(parse(s)) == s); verify is safe on them.
#include <lumen/auth.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > 200)
        return 0;
    char s[201];
    memcpy(s, data, size);
    s[size] = 0;
    lumen_phc phc;
    if (lumen_phc_parse(s, &phc) != 0)
        return 0;
    if (phc.m_kib > LUMEN_ARGON2_MAX_M_KIB || phc.t > LUMEN_ARGON2_MAX_T || phc.p > LUMEN_ARGON2_MAX_P)
        abort();
    char out[LUMEN_PHC_MAX];
    if (lumen_phc_format(&phc, out, sizeof(out)) != 0 || strcmp(out, s))
        abort();
    if (phc.m_kib <= 64 && phc.t <= 2) { // keep the fuzzer fast: verify only cheap hashes
        int r = lumen_pw_verify("password", s);
        if (r != 0 && r != -13 /* EACCES */)
            abort();
    }
    return 0;
}
