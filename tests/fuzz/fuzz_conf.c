// SPDX-License-Identifier: MIT
// libFuzzer target: libconf parsing; anything accepted must serialise and parse back identically.
#include <lumen/conf.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char *s = malloc(size + 1);
    memcpy(s, data, size);
    s[size] = '\0';
    char *err = NULL;
    conf_doc *d = conf_parse_string(s, "fuzz", &err);
    free(err);
    if (d) {
        char *out = conf_to_string(d);
        conf_doc *back = out ? conf_parse_string(out, "fuzz-out", NULL) : NULL;
        if (!back)
            abort();
        for (size_t i = 0; i < conf_section_count(d); i++) {
            const char *sec = conf_section_name(d, i);
            for (size_t k = 0; k < conf_key_count(d, sec); k++) {
                const char *key = conf_key_name(d, sec, k);
                const char *a = conf_get(d, sec, key), *b = conf_get(back, sec, key);
                if (!b || strcmp(a, b) != 0)
                    abort();
            }
        }
        conf_free(back);
        free(out);
        conf_free(d);
    }
    char **words;
    if (conf_split_words(s, &words) >= 0)
        conf_free_words(words);
    free(s);
    return 0;
}
