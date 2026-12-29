/* SPDX-License-Identifier: MIT
 * Shared option parsing for PAL backends: "outputs=1280x800,1920x1080@1500" places outputs left to
 * right; "@NNNN" is the scale x1000. */
#ifndef LUMEN_PAL_OPTIONS_H
#define LUMEN_PAL_OPTIONS_H
#include <lumen/pal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline int pal_parse_outputs(const char *options, pal_output *out, int max)
{
    const char *spec = options ? strstr(options, "outputs=") : NULL;
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", spec ? spec + 8 : "1280x800");
    char *end = strpbrk(buf, " ;");
    if (end)
        *end = '\0';
    int n = 0;
    int32_t x = 0;
    for (char *tok = strtok(buf, ","); tok && n < max; tok = strtok(NULL, ",")) {
        unsigned w = 0, h = 0, scale = 1000;
        if (sscanf(tok, "%ux%u@%u", &w, &h, &scale) < 2 || w < 320 || h < 240 || w > 7680 || h > 4320 ||
            scale < 500 || scale > 4000)
            return -1;
        out[n] = (pal_output){ .id = (uint32_t)n + 1, .x = x, .y = 0, .width = w, .height = h,
                               .scale_x1000 = scale, .refresh_mhz = 60000, .primary = n == 0 };
        snprintf(out[n].name, sizeof(out[n].name), "OUT-%d", n + 1);
        x += (int32_t)w;
        n++;
    }
    return n;
}
#endif
