/* SPDX-License-Identifier: MIT
 * Minimal PNG writer (stored/uncompressed DEFLATE). Used by tests and screenshots until the
 * real image stack (stb_image_write via the screenshot app) arrives. No dependencies. */
#ifndef LUMEN_PNGW_H
#define LUMEN_PNGW_H
#include <stdint.h>
#include <stddef.h>

/* Writes 32-bit pixels laid out as 0xAARRGGBB words (LVGL ARGB8888 / XRGB8888) to an RGB PNG.
 * Returns 0 on success, -1 on I/O error. */
int pngw_write_xrgb8888(const char *path, const uint32_t *pixels, uint32_t width, uint32_t height,
                        size_t stride_bytes);
#endif
