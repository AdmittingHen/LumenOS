/* SPDX-License-Identifier: MIT
 * Lumen OS — LVGL configuration shared by every build profile (PLAN.md §10).
 * Values not set here fall back to LVGL's defaults in lv_conf_internal.h.
 * Profile switches come from the build: LUMEN_PAL_HOST_SDL (dev-machine SDL window).
 */
#ifndef LV_CONF_H
#define LV_CONF_H

/* ---- Color & rendering ---- */
#define LV_COLOR_DEPTH              32
#define LV_USE_DRAW_SW              1
#define LV_DEF_REFR_PERIOD          16          /* ~60 fps */
#define LV_DPI_DEF                  96

/* ---- OS / memory: both editions provide pthreads and a C library ---- */
#define LV_USE_OS                   LV_OS_PTHREAD
#define LV_USE_STDLIB_MALLOC        LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING        LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF       LV_STDLIB_CLIB
#define LV_DRAW_SW_DRAW_UNIT_CNT    1           /* raised per-CPU in the compositor later */

/* ---- Diagnostics ---- */
#define LV_USE_LOG                  1
#define LV_LOG_LEVEL                LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF               1
#define LV_USE_ASSERT_NULL          1
#define LV_USE_ASSERT_MALLOC        1

/* ---- Fonts (placeholder until the Lumen type system lands in S3) ---- */
#define LV_FONT_MONTSERRAT_14       1
#define LV_FONT_MONTSERRAT_16       1
#define LV_FONT_MONTSERRAT_20       1
#define LV_FONT_MONTSERRAT_28       1
#define LV_FONT_DEFAULT             &lv_font_montserrat_16
#define LV_USE_FONT_COMPRESSED      1
#define LV_USE_TINY_TTF             1

/* ---- Features ---- */
#define LV_USE_THEME_DEFAULT        1
#define LV_USE_SNAPSHOT             1
#define LV_USE_OBSERVER             1
#define LV_USE_FS_POSIX             1
#define LV_FS_POSIX_LETTER          'A'
#define LV_FS_POSIX_PATH            ""

/* ---- Build: no examples or demos in our build ---- */
#define LV_BUILD_EXAMPLES           0
#define LV_BUILD_DEMOS              0

/* ---- Host development profile ---- */
#ifdef LUMEN_PAL_HOST_SDL
  #define LV_USE_SDL                1
  #define LV_SDL_INCLUDE_PATH       <SDL2/SDL.h>
  #define LV_SDL_RENDER_MODE        LV_DISPLAY_RENDER_MODE_DIRECT
  #define LV_SDL_BUF_COUNT          1
  #define LV_SDL_ACCELERATED        0
  #define LV_SDL_FULLSCREEN         0
  #define LV_SDL_DIRECT_EXIT        1
#endif

#endif /* LV_CONF_H */
