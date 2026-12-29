// SPDX-License-Identifier: MIT
// libFuzzer target: the text parser; anything it accepts must print and parse back to an equal value.
#include <lumen/lbus.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static bool has_nan(const lbus_val *v)
{
    if (v->type == LBUS_DOUBLE)
        return isnan(v->d);
    if (v->type == LBUS_ARRAY)
        for (uint32_t i = 0; i < v->arr.count; i++)
            if (has_nan(v->arr.items[i]))
                return true;
    if (v->type == LBUS_MAP)
        for (uint32_t i = 0; i < v->map.count; i++)
            if (has_nan(v->map.vals[i]))
                return true;
    return false;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char *s = malloc(size + 1);
    memcpy(s, data, size);
    s[size] = '\0';
    lbus_val *v = NULL;
    if (lbus_val_from_text(s, &v, NULL) == 0) {
        char *t = lbus_val_to_text(v);
        lbus_val *back = NULL;
        if (!t || lbus_val_from_text(t, &back, NULL) != 0)
            abort();
        if (!has_nan(v) && !lbus_val_equal(v, back)) // NaN != NaN
            abort();
        free(t);
        lbus_val_free(back);
        lbus_val_free(v);
    }
    free(s);
    return 0;
}
