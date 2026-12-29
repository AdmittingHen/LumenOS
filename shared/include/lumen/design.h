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

/* ---- Roles ---- */
typedef struct lumen_palette {
    const char *name;
    uint32_t bg, surface, raised, sunken, border, control_border;
    uint32_t text, text2, text3;
    uint32_t accent, accent_hover, accent_pressed, accent_text, on_accent, accent_tint, focus;
    uint32_t danger, warning, success, info;
    uint32_t hover;        /* overlay tint for hover on neutral surfaces */
    uint32_t shadow;       /* shadow colour */
    uint8_t shadow_scale;  /* percent multiplier for shadow opacity (dark themes need more) */
} lumen_palette;

static const lumen_palette LUMEN_LIGHT = {
    .name = "Lumen Light",
    .bg = LD_PAPER_100, .surface = LD_PAPER_0, .raised = LD_PAPER_0, .sunken = LD_PAPER_200,
    .border = LD_PAPER_300, .control_border = 0x86827A,
    .text = 0x171A2B, .text2 = 0x575C74, .text3 = 0x7E8399,
    .accent = LD_AMBER_500, .accent_hover = LD_AMBER_400, .accent_pressed = LD_AMBER_600,
    .accent_text = LD_AMBER_800, .on_accent = 0x1C1405, .accent_tint = LD_AMBER_100, .focus = LD_AMBER_700,
    .danger = LD_EMBER, .warning = LD_COPPER, .success = LD_JADE, .info = LD_SKY,
    .hover = 0xEDE9E0, .shadow = LD_INK_950, .shadow_scale = 100,
};

static const lumen_palette LUMEN_DARK = {
    .name = "Lumen Dark",
    .bg = LD_INK_950, .surface = LD_INK_900, .raised = LD_INK_800, .sunken = 0x0C0F22,
    .border = LD_INK_700, .control_border = 0x6A729C,
    .text = 0xECEDF4, .text2 = 0xA3A9C6, .text3 = LD_INK_400,
    .accent = LD_AMBER_400, .accent_hover = LD_AMBER_300, .accent_pressed = LD_AMBER_500,
    .accent_text = 0xFFC56B, .on_accent = 0x1C1405, .accent_tint = 0x3A3021, .focus = LD_AMBER_400,
    .danger = 0xFF6B6F, .warning = 0xF28A4B, .success = 0x4CC48D, .info = 0x7AA7FF,
    .hover = 0x232945, .shadow = 0x05060F, .shadow_scale = 160,
};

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
