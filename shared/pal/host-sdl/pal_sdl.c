// SPDX-License-Identifier: MIT
// PAL host-sdl backend: one SDL window per output on the developer's machine. Keys are reported as
// evdev keycodes (SDL scancodes are USB HID usages); the compositor's keymap does the rest.
#include "../pal_options.h"
#include <lumen/keymap.h>
#include <lumen/lwp.h>
#include <lumen/pal.h>

#include <SDL2/SDL.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static struct {
    pal_output outputs[PAL_MAX_OUTPUTS];
    uint32_t *fb[PAL_MAX_OUTPUTS];
    SDL_Window *win[PAL_MAX_OUTPUTS];
    SDL_Renderer *ren[PAL_MAX_OUTPUTS];
    SDL_Texture *tex[PAL_MAX_OUTPUTS];
    int noutputs;
} sd;

const char *pal_backend_name(void) { return "host-sdl"; }

int pal_open(const char *options)
{
    sd.noutputs = pal_parse_outputs(options, sd.outputs, PAL_MAX_OUTPUTS);
    if (sd.noutputs <= 0)
        return -EINVAL;
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0)
        return -ENODEV;
    SDL_ShowCursor(SDL_DISABLE); // the compositor draws its own cursor
    for (int i = 0; i < sd.noutputs; i++) {
        pal_output *o = &sd.outputs[i];
        char title[64];
        snprintf(title, sizeof(title), "Lumen OS — %s", o->name);
        sd.win[i] = SDL_CreateWindow(title, SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, (int)o->width,
                                     (int)o->height, 0);
        sd.ren[i] = sd.win[i] ? SDL_CreateRenderer(sd.win[i], -1, 0) : NULL;
        sd.tex[i] = sd.ren[i] ? SDL_CreateTexture(sd.ren[i], SDL_PIXELFORMAT_RGB888, SDL_TEXTUREACCESS_STREAMING,
                                                  (int)o->width, (int)o->height) : NULL;
        sd.fb[i] = calloc((size_t)o->width * o->height, 4);
        if (!sd.tex[i] || !sd.fb[i])
            return -ENODEV;
    }
    return 0;
}

void pal_close(void)
{
    for (int i = 0; i < sd.noutputs; i++) {
        if (sd.tex[i])
            SDL_DestroyTexture(sd.tex[i]);
        if (sd.ren[i])
            SDL_DestroyRenderer(sd.ren[i]);
        if (sd.win[i])
            SDL_DestroyWindow(sd.win[i]);
        free(sd.fb[i]);
    }
    SDL_Quit();
    memset(&sd, 0, sizeof(sd));
}

int pal_outputs(pal_output *out, int max)
{
    int n = sd.noutputs < max ? sd.noutputs : max;
    memcpy(out, sd.outputs, sizeof(pal_output) * (size_t)n);
    return n;
}

uint32_t *pal_framebuffer(uint32_t id, uint32_t *stride)
{
    if (id == 0 || (int)id > sd.noutputs)
        return NULL;
    if (stride)
        *stride = sd.outputs[id - 1].width * 4;
    return sd.fb[id - 1];
}

int pal_present(uint32_t id, const pal_rect *damage, int n)
{
    if (id == 0 || (int)id > sd.noutputs)
        return -ENOENT;
    int i = (int)id - 1;
    uint32_t stride = sd.outputs[i].width * 4;
    for (int k = 0; k < n; k++) {
        SDL_Rect r = { damage[k].x, damage[k].y, damage[k].w, damage[k].h };
        SDL_UpdateTexture(sd.tex[i], &r, (uint8_t *)sd.fb[i] + (size_t)r.y * stride + (size_t)r.x * 4, (int)stride);
    }
    SDL_RenderCopy(sd.ren[i], sd.tex[i], NULL, NULL);
    SDL_RenderPresent(sd.ren[i]);
    return 0;
}

int pal_event_fd(void) { return -1; }
int pal_inject(const pal_event *ev) { (void)ev; return -ENOTSUP; }

static int output_index_for_window(uint32_t window_id)
{
    for (int i = 0; i < sd.noutputs; i++)
        if (sd.win[i] && SDL_GetWindowID(sd.win[i]) == window_id)
            return i;
    return 0;
}

static uint32_t sdl_button(uint8_t b)
{
    switch (b) {
    case SDL_BUTTON_LEFT: return LWP_BTN_LEFT;
    case SDL_BUTTON_RIGHT: return LWP_BTN_RIGHT;
    case SDL_BUTTON_MIDDLE: return LWP_BTN_MIDDLE;
    default: return 0x113u + b; // side buttons
    }
}

int pal_next_event(pal_event *ev)
{
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        memset(ev, 0, sizeof(*ev));
        ev->time_ms = SDL_GetTicks();
        switch (e.type) {
        case SDL_QUIT:
            ev->type = PAL_EV_QUIT;
            return 1;
        case SDL_WINDOWEVENT:
            if (e.window.event == SDL_WINDOWEVENT_CLOSE) {
                ev->type = PAL_EV_QUIT;
                return 1;
            }
            break;
        case SDL_MOUSEMOTION: {
            pal_output *o = &sd.outputs[output_index_for_window(e.motion.windowID)];
            ev->type = PAL_EV_POINTER_MOTION;
            ev->x = o->x + e.motion.x;
            ev->y = o->y + e.motion.y;
            return 1;
        }
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
            ev->type = PAL_EV_POINTER_BUTTON;
            ev->button = sdl_button(e.button.button);
            ev->pressed = e.type == SDL_MOUSEBUTTONDOWN;
            return 1;
        case SDL_MOUSEWHEEL:
            ev->type = PAL_EV_POINTER_AXIS;
            ev->x = e.wheel.x * 10 * 256;
            ev->y = -e.wheel.y * 10 * 256; // positive = scroll down
            ev->source = LWP_AXIS_WHEEL;
            return 1;
        case SDL_KEYDOWN:
        case SDL_KEYUP: {
            uint32_t kc = keymap_hid_to_evdev((uint32_t)e.key.keysym.scancode);
            if (!kc)
                break;
            ev->type = PAL_EV_KEY;
            ev->keycode = kc;
            ev->pressed = e.type == SDL_KEYDOWN;
            ev->repeat = e.key.repeat != 0;
            return 1;
        }
        default:
            break;
        }
    }
    return 0;
}
