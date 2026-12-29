// SPDX-License-Identifier: MIT
// Every theme × accent combination meets the contrast targets in docs/design-system.md (WCAG 2.x formula).
#include "unit/check.h"
#include <lumen/design.h>
#include <math.h>

static double channel(uint32_t c, int sh)
{
    double x = (double)((c >> sh) & 255) / 255.0;
    return x <= 0.04045 ? x / 12.92 : pow((x + 0.055) / 1.055, 2.4);
}

static double lum(uint32_t c) { return 0.2126 * channel(c, 16) + 0.7152 * channel(c, 8) + 0.0722 * channel(c, 0); }

static double ratio(uint32_t a, uint32_t b)
{
    double la = lum(a), lb = lum(b);
    if (la < lb) {
        double t = la;
        la = lb;
        lb = t;
    }
    return (la + 0.05) / (lb + 0.05);
}

#define NEED(fg, bg, min)                                                                                           \
    CHECK_MSG(ratio((fg), (bg)) >= (min), "%s / %s: %s vs %s = %.2f < %.1f", p.name, LUMEN_ACCENTS[a].id, #fg, #bg, \
              ratio((fg), (bg)), (double)(min))

static void contrast_all(void)
{
    for (int t = 0; t < LUMEN_THEME_COUNT; t++) {
        for (int a = 0; a < LUMEN_ACCENT_COUNT; a++) {
            lumen_palette p = lumen_palette_make((lumen_theme_id)t, (lumen_accent_id)a);
            const uint32_t surfaces[] = { p.bg, p.surface, p.raised };
            for (int i = 0; i < 3; i++) {
                NEED(p.text, surfaces[i], 7.0);
                NEED(p.text2, surfaces[i], 4.5);
                NEED(p.text3, surfaces[i], 3.0);
                NEED(p.accent_text, surfaces[i], 4.5);
                NEED(p.focus, surfaces[i], 3.0);
                NEED(p.control_border, surfaces[i], 3.0);
            }
            NEED(p.text, p.sunken, 7.0);
            NEED(p.text, p.hover, 7.0);
            NEED(p.text, p.accent_tint, 7.0);
            NEED(p.accent_text, p.accent_tint, 4.5);
            NEED(p.on_accent, p.accent, 4.5);
            NEED(p.on_accent, p.accent_hover, 4.5);
            NEED(p.on_accent, p.accent_pressed, 4.5);
            NEED(p.on_danger, p.danger, 4.5);
            NEED(p.on_danger, lumen_mix(p.danger, p.dark ? 0xFFFFFF : 0, 16), 4.5);
            NEED(p.danger, p.surface, 3.0);
        }
    }
}

static void make_clamps_and_defaults(void)
{
    lumen_palette d = lumen_palette_make((lumen_theme_id)99, (lumen_accent_id)99);
    CHECK_STR(d.name, "Lumen Warm");
    CHECK_EQ(d.accent, LD_AMBER_500);
    CHECK_EQ(lumen_mix(0x000000, 0xFFFFFF, 50), 0x7F7F7F);
    CHECK_EQ(lumen_mix(0x102030, 0x102030, 37), 0x102030);
    lumen_palette dk = lumen_palette_make(LUMEN_THEME_DARK, LUMEN_ACCENT_SKY);
    CHECK_EQ(dk.dark, 1);
    CHECK_EQ(dk.accent, 0x7AA7FF);
}

int main(void)
{
    RUN(contrast_all);
    RUN(make_clamps_and_defaults);
    return check_report("unit.design");
}
