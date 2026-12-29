/* SPDX-License-Identifier: MIT
 * libui — run LVGL apps in Lumen windows (PLAN.md §5.1, docs/lwp.md).
 *
 * Each window is its own lv_display rendering into two shared-memory buffers that are committed to the
 * compositor. Pointer, keyboard and scroll input arrive as LWP events and are fed to LVGL input devices.
 *
 *   ui_init("lumen.Example");
 *   ui_window *w = ui_window_create("Example", 640, 480, LWP_ROLE_NORMAL, NULL);
 *   lv_obj_t *root = ui_window_root(w);       // build widgets here
 *   return ui_run();                          // returns when the last window closes or ui_quit()
 *
 * Keyboard focus: widgets created while a window is the "current" one join that window's focus group.
 * ui_window_create makes the new window current; ui_window_make_current switches explicitly.
 */
#ifndef LUMEN_UI_H
#define LUMEN_UI_H
#include <lumen/lwp.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_window ui_window;

/* Connect to the compositor (LUMEN_DISPLAY or the default socket) and initialise LVGL. 0 or -errno. */
int ui_init(const char *app_id);
void ui_shutdown(void);

ui_window *ui_window_create(const char *title, int32_t width, int32_t height, uint32_t role, ui_window *parent);
void ui_window_destroy(ui_window *w);
lv_obj_t *ui_window_root(ui_window *w);
lv_display_t *ui_window_display(ui_window *w);
lv_group_t *ui_window_group(ui_window *w);
void ui_window_make_current(ui_window *w);
uint32_t ui_window_id(const ui_window *w);
void ui_window_set_title(ui_window *w, const char *title);
void ui_window_set_size_limits(ui_window *w, uint32_t min_w, uint32_t min_h, uint32_t max_w, uint32_t max_h);
void ui_window_request(ui_window *w, uint32_t action, uint32_t arg);
void ui_window_set_cursor(ui_window *w, uint32_t shape);
uint32_t ui_window_states(const ui_window *w);       /* LWP_STATE_* bits from the last CONFIGURE */
bool ui_window_configured(const ui_window *w);       /* true once the compositor sized it */

/* Called when the user asks to close the window; return false to keep it open. Default: close. */
typedef bool (*ui_close_cb)(ui_window *w, void *userdata);
void ui_window_on_close(ui_window *w, ui_close_cb cb, void *userdata);
/* Called after a resize was applied. */
typedef void (*ui_resize_cb)(ui_window *w, int32_t width, int32_t height, void *userdata);
void ui_window_on_resize(ui_window *w, ui_resize_cb cb, void *userdata);

/* Main loop. ui_run returns the exit code given to ui_quit (0 when the last window closed). */
int ui_run(void);
void ui_quit(int code);
/* One loop iteration (render, wait up to timeout_ms for input, dispatch). Returns -1 once quitting. */
int ui_iterate(int timeout_ms);
/* Exit automatically when the last window is closed (default true). */
void ui_set_quit_on_last_window(bool on);

lwp_conn *ui_connection(void);
uint32_t ui_scale_x1000(void);                       /* from WELCOME / latest CONFIGURE */

#ifdef __cplusplus
}
#endif
#endif
