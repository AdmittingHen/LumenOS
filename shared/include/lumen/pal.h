/* SPDX-License-Identifier: MIT
 * Lumen Platform Abstraction Layer (PLAN.md §5.2) — display and input part.
 *
 * The compositor is the only user of these functions. Backends:
 *   headless  in-memory outputs; events are injected with pal_inject() (tests, CI)
 *   host-sdl  one SDL window per output on the developer's machine
 *   linux     DRM/KMS + evdev (B4)          core      Lumen Core devices (A15)
 *
 * Coordinates: outputs are placed in one global space (pixels). Pointer events carry global
 * coordinates. Framebuffers are XRGB8888, written by the compositor and shown by pal_present().
 */
#ifndef LUMEN_PAL_H
#define LUMEN_PAL_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PAL_MAX_OUTPUTS 8

typedef struct pal_rect {
    int32_t x, y, w, h;
} pal_rect;

typedef struct pal_output {
    uint32_t id;
    char name[32];
    int32_t x, y;               /* position in the global space */
    uint32_t width, height;     /* pixels */
    uint32_t scale_x1000;       /* 1000 = 100% */
    uint32_t refresh_mhz;
    bool primary;
} pal_output;

enum pal_event_type {
    PAL_EV_NONE = 0,
    PAL_EV_POINTER_MOTION,      /* x, y absolute (global) */
    PAL_EV_POINTER_BUTTON,      /* button (evdev code), pressed */
    PAL_EV_POINTER_AXIS,        /* dx, dy (24.8 fixed), source (LWP_AXIS_*) */
    PAL_EV_KEY,                 /* keycode (evdev), keysym (lumen/keys.h), pressed, repeat */
    PAL_EV_OUTPUTS_CHANGED,     /* query pal_outputs() again */
    PAL_EV_QUIT,                /* the platform asked us to stop (host window closed, SIGTERM) */
};

typedef struct pal_event {
    uint32_t type;
    uint32_t time_ms;
    int32_t x, y;               /* motion: global position; axis: dx, dy */
    uint32_t button;
    bool pressed;
    bool repeat;
    uint32_t keycode;
    uint32_t keysym;
    uint32_t source;
} pal_event;

/* Open the platform. options is backend-specific ("outputs=1280x800,1280x800" for headless and
 * host-sdl). Returns 0 or -errno. */
int pal_open(const char *options);
void pal_close(void);
const char *pal_backend_name(void);

int pal_outputs(pal_output *out, int max);
/* Framebuffer of an output (XRGB8888); stride in bytes. NULL if the output does not exist. */
uint32_t *pal_framebuffer(uint32_t output_id, uint32_t *stride);
/* Show the damaged parts of the framebuffer. */
int pal_present(uint32_t output_id, const pal_rect *damage, int ndamage);

/* A pollable fd that becomes readable when events may be pending, or -1 (then poll with a timeout). */
int pal_event_fd(void);
/* Next pending event: 1 = got one, 0 = none. */
int pal_next_event(pal_event *ev);
/* Headless backend only: queue an event as if the hardware produced it. -ENOTSUP elsewhere. */
int pal_inject(const pal_event *ev);

#ifdef __cplusplus
}
#endif
#endif
