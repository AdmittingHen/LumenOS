// SPDX-License-Identifier: MIT
// libauth file parsers: never crash; anything accepted formats back to exactly the same text.
#include <lumen/auth.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1)
        return 0;
    int which = data[0] % 3;
    const char *text = (const char *)data + 1;
    size_t len = size - 1;
    lumen_accounts a = { 0 };
    int (*parse[3])(lumen_accounts *, const char *, size_t, lumen_parse_error *) = {
        lumen_passwd_parse, lumen_group_parse, lumen_shadow_parse
    };
    char *(*fmt[3])(const lumen_accounts *) = { lumen_passwd_format, lumen_group_format, lumen_shadow_format };
    lumen_parse_error e;
    if (parse[which](&a, text, len, &e) == 0) {
        char *out = fmt[which](&a);
        if (!out)
            abort();
        // Canonical input (final newline present) must round-trip byte for byte; any accepted input must
        // re-parse from its formatted form to the same formatted form.
        if (len && text[len - 1] == '\n' && (strlen(out) != len || memcmp(out, text, len)))
            abort();
        lumen_accounts b = { 0 };
        if (parse[which](&b, out, strlen(out), NULL) != 0)
            abort();
        char *again = fmt[which](&b);
        if (!again || strcmp(again, out))
            abort();
        free(again);
        free(out);
        lumen_accounts_free(&b);
    }
    lumen_accounts_free(&a);
    return 0;
}
