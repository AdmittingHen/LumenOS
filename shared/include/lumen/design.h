/* SPDX-License-Identifier: MIT
 * Lumen design tokens (docs/design-system.md). The single source of truth for colours, type, spacing,
 * shape, elevation and motion. The style sheet renderer, libui's theme and the compositor all use these. */
#ifndef LUMEN_DESIGN_H
#define LUMEN_DESIGN_H
#include <stdint.h>

/* ---- Ramps ---- */
#define LD_INK_50   0xF4F4F8
#define LD_INK_100  0xE7E8F0
#define LD_INK_200  0xCFD2E1
#define LD_INK_300  0xA9AEC8
#define LD_INK_400  0x7C82A3
#define LD_INK_500  0x5A6084
#define LD_INK_600  0x424868
#define LD_INK_700  0x2C3256
#define LD_INK_800  0x1F2440
#define LD_INK_900  0x171B34
#define LD_INK_950  0x10132A

#define LD_PAPER_0   0xFFFFFF
#define LD_PAPER_50  0xFBFAF7
#define LD_PAPER_100 0xF7F5F0
#define LD_PAPER_200 0xEFECE5
#define LD_PAPER_300 0xE2DDD2
#define LD_PAPER_400 0xC9C2B4

#define LD_AMBER_100 0xFFF1D6
#define LD_AMBER_200 0xFFDFA3
#define LD_AMBER_300 0xFFD27A   /* the boot glow */
#define LD_AMBER_400 0xFFB84D
#define LD_AMBER_500 0xF2A12A
#define LD_AMBER_600 0xD98A0B
#define LD_AMBER_700 0xB86E00
#define LD_AMBER_800 0x9A5A00

#define LD_EMBER   0xD63E43
#define LD_COPPER  0xE0702A
#define LD_JADE    0x2E9466
#define LD_SKY     0x3B78E7

/* ---- Roles ----
 * A palette is a base theme (surfaces, text, signals) combined with an accent. Three themes ship: Warm (paper, the
 * default), Light (neutral cool grey) and Dark (ink). Six accents ship; Amber is the default. Every combination is
 * contrast-checked by tests/unit/test_design.c. */
typedef struct lumen_palette {
    const char *name;
    uint32_t bg, surface, raised, sunken, border, control_border;
    uint32_t text, text2, text3;
    uint32_t accent, accent_hover, accent_pressed, accent_text, on_accent, accent_tint, focus;
    uint32_t danger, warning, success, info, on_danger;
    uint32_t hover;        /* hover fill on neutral surfaces */
    uint32_t shadow;       /* shadow colour */
    uint8_t shadow_scale;  /* percent multiplier for shadow opacity (dark themes need more) */
    uint8_t dark;          /* 1 for dark themes */
} lumen_palette;

typedef enum lumen_theme_id { LUMEN_THEME_WARM, LUMEN_THEME_LIGHT, LUMEN_THEME_DARK, LUMEN_THEME_COUNT } lumen_theme_id;
typedef enum lumen_accent_id {
    LUMEN_ACCENT_AMBER, LUMEN_ACCENT_SKY, LUMEN_ACCENT_JADE, LUMEN_ACCENT_VIOLET, LUMEN_ACCENT_ROSE,
    LUMEN_ACCENT_GRAPHITE, LUMEN_ACCENT_COUNT
} lumen_accent_id;

typedef struct lumen_accent_tone {
    uint32_t accent, hover, pressed, text, on, focus;
} lumen_accent_tone; /* hover is darker than accent when on is white, lighter when on is dark */
typedef struct lumen_accent {
    const char *id, *name;
    lumen_accent_tone light, dark; /* tones for light-surface and dark-surface themes */
} lumen_accent;

static const lumen_accent LUMEN_ACCENTS[LUMEN_ACCENT_COUNT] = {
    { "amber", "Amber", { LD_AMBER_500, LD_AMBER_400, LD_AMBER_600, LD_AMBER_800, 0x1C1405, LD_AMBER_700 },
      { LD_AMBER_400, LD_AMBER_300, LD_AMBER_500, 0xFFC56B, 0x1C1405, LD_AMBER_400 } },
    { "sky", "Sky", { 0x2F6FDB, 0x2A64C9, 0x2459B8, 0x2459B8, 0xFFFFFF, 0x2F6FDB },
      { 0x7AA7FF, 0x9BBDFF, 0x5E8FEA, 0x8FB5FF, 0x0B1530, 0x7AA7FF } },
    { "jade", "Jade", { 0x1C7F55, 0x197450, 0x156443, 0x16704A, 0xFFFFFF, 0x1C7F55 },
      { 0x4CC48D, 0x6CD6A4, 0x37A874, 0x5FD39C, 0x06180F, 0x4CC48D } },
    { "violet", "Violet", { 0x6E4AD6, 0x6542CB, 0x5B3BBF, 0x5B3BBF, 0xFFFFFF, 0x6E4AD6 },
      { 0xA88BFF, 0xBDA6FF, 0x9070F0, 0xB49AFF, 0x150B33, 0xA88BFF } },
    { "rose", "Rose", { 0xC9356A, 0xBC3062, 0xAE2A59, 0xB02A5B, 0xFFFFFF, 0xC9356A },
      { 0xFF7FA8, 0xFF9DBD, 0xEE6690, 0xFF8FB3, 0x2B0714, 0xFF7FA8 } },
    { "graphite", "Graphite", { 0x3E4459, 0x51586F, 0x2C3142, 0x3E4459, 0xFFFFFF, 0x3E4459 },
      { 0xC9CDDD, 0xDDE0EA, 0xAEB3C7, 0xD3D6E4, 0x10132A, 0xC9CDDD } },
};

static const lumen_palette LUMEN_BASES[LUMEN_THEME_COUNT] = {
    [LUMEN_THEME_WARM] = {
        .name = "Lumen Warm",
        .bg = LD_PAPER_100, .surface = LD_PAPER_0, .raised = LD_PAPER_0, .sunken = LD_PAPER_200,
        .border = LD_PAPER_300, .control_border = 0x86827A,
        .text = 0x171A2B, .text2 = 0x575C74, .text3 = 0x7E8399,
        .danger = LD_EMBER, .warning = LD_COPPER, .success = LD_JADE, .info = LD_SKY, .on_danger = 0xFFFFFF,
        .hover = 0xEDE9E0, .shadow = LD_INK_950, .shadow_scale = 100, .dark = 0,
    },
    [LUMEN_THEME_LIGHT] = {
        .name = "Lumen Light",
        .bg = 0xF4F5F8, .surface = 0xFFFFFF, .raised = 0xFFFFFF, .sunken = 0xEBEDF2,
        .border = 0xDCDFE7, .control_border = 0x7E8396,
        .text = 0x171A2B, .text2 = 0x575C74, .text3 = 0x737891,
        .danger = LD_EMBER, .warning = LD_COPPER, .success = LD_JADE, .info = LD_SKY, .on_danger = 0xFFFFFF,
        .hover = 0xE8EAF0, .shadow = LD_INK_950, .shadow_scale = 100, .dark = 0,
    },
    [LUMEN_THEME_DARK] = {
        .name = "Lumen Dark",
        .bg = LD_INK_950, .surface = LD_INK_900, .raised = LD_INK_800, .sunken = 0x0C0F22,
        .border = LD_INK_700, .control_border = 0x6A729C,
        .text = 0xECEDF4, .text2 = 0xA3A9C6, .text3 = LD_INK_400,
        .danger = 0xFF6B6F, .warning = 0xF28A4B, .success = 0x4CC48D, .info = 0x7AA7FF, .on_danger = 0x1A0507,
        .hover = 0x232945, .shadow = 0x05060F, .shadow_scale = 160, .dark = 1,
    },
};

static const char *const LUMEN_THEME_IDS[LUMEN_THEME_COUNT] = { "warm", "light", "dark" };

/* a + (b - a) * pct / 100, per channel */
static inline uint32_t lumen_mix(uint32_t a, uint32_t b, unsigned pct)
{
    uint32_t r = 0;
    for (int sh = 16; sh >= 0; sh -= 8) {
        int ca = (int)((a >> sh) & 255), cb = (int)((b >> sh) & 255);
        r |= (uint32_t)(ca + (cb - ca) * (int)pct / 100) << sh;
    }
    return r;
}

static inline lumen_palette lumen_palette_make(lumen_theme_id theme, lumen_accent_id accent)
{
    if ((unsigned)theme >= LUMEN_THEME_COUNT)
        theme = LUMEN_THEME_WARM;
    if ((unsigned)accent >= LUMEN_ACCENT_COUNT)
        accent = LUMEN_ACCENT_AMBER;
    lumen_palette p = LUMEN_BASES[theme];
    const lumen_accent_tone *t = p.dark ? &LUMEN_ACCENTS[accent].dark : &LUMEN_ACCENTS[accent].light;
    p.accent = t->accent;
    p.accent_hover = t->hover;
    p.accent_pressed = t->pressed;
    p.accent_text = t->text;
    p.on_accent = t->on;
    p.focus = t->focus;
    p.accent_tint = lumen_mix(p.surface, t->accent, p.dark ? 22 : 16);
    return p;
}

#define LUMEN_THEME_DEFAULT  LUMEN_THEME_WARM
#define LUMEN_ACCENT_DEFAULT LUMEN_ACCENT_AMBER

/* ---- Type (px at 100 % scale) ---- */
#define LD_TYPE_DISPLAY   40
#define LD_TYPE_HEADLINE  28
#define LD_TYPE_TITLE     20
#define LD_TYPE_BODY      15
#define LD_TYPE_SMALL     13
#define LD_TYPE_CAPTION   11
#define LD_TYPE_MONO      14

/* ---- Space and shape ---- */
#define LD_SPACE_1 4
#define LD_SPACE_2 8
#define LD_SPACE_3 12
#define LD_SPACE_4 16
#define LD_SPACE_5 24
#define LD_SPACE_6 32
#define LD_SPACE_7 48
#define LD_SPACE_8 64
#define LD_CONTROL_H     36
#define LD_CONTROL_H_COMPACT 30
#define LD_RADIUS_WINDOW 12
#define LD_RADIUS_CARD   10
#define LD_RADIUS_CONTROL 8
#define LD_RADIUS_SMALL  6
#define LD_TITLEBAR_H    40
#define LD_WICK_W        36
#define LD_WICK_H        3
#define LD_FOCUS_RING    2
#define LD_FOCUS_GLOW    8

/* ---- Elevation: blur, y offset, opacity percent (before shadow_scale) ---- */
typedef struct lumen_elevation {
    uint8_t blur, y, opa;
} lumen_elevation;
static const lumen_elevation LUMEN_ELEVATION[5] = {
    { 0, 0, 0 }, { 8, 2, 10 }, { 24, 8, 18 }, { 40, 12, 28 }, { 56, 16, 36 },
};

/* ---- Motion (ms) ---- */
#define LD_MOTION_FAST   120
#define LD_MOTION_NORMAL 200
#define LD_MOTION_SLOW   320
#endif
