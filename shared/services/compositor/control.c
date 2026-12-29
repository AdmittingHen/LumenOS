// SPDX-License-Identifier: MIT
// Test control socket (only with --control PATH): a line protocol for scripted tests and debugging.
//
//   outputs                      -> JSON list of outputs
//   windows                      -> JSON list of windows, bottom to top
//   state                        -> {"desktop":N,"focused":gid,"pointer":[x,y],"grab":N,"menu":bool}
//   pointer X Y                  move the pointer (global coordinates)
//   button left|right|middle down|up
//   scroll DX DY                 wheel notches (positive DY = down)
//   key NAME down|up             NAME: keysym name (Return, F4, Left, Super, Alt, a, ...)
//   chord Mod+Mod+Key            press modifiers, tap the key, release modifiers
//   type TEXT                    type printable ASCII (shift is added where needed)
//   sync                         render every output now
//   screenshot PATH [OUTPUT_ID]  write an output to PNG (after rendering)
//   appearance [THEME [ACCENT]]   switch theme/accent live (warm|light|dark, amber|sky|...); no args: report
//   quit
// Every command answers one line: "ok", "error <reason>", or JSON.
#define _GNU_SOURCE
#include "comp.h"
#include <lumen/keymap.h>
#include <lumen/keys.h>
#include <lumen/pngw.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define MAX_CTL 8

static int ctl_listen = -1;
static struct {
    int fd;
    char buf[4096];
    size_t len;
} ctl[MAX_CTL];
static int nctl;

int control_open(const char *path)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof(sa.sun_path))
        return -ENAMETOOLONG;
    strcpy(sa.sun_path, path);
    unlink(path);
    ctl_listen = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (ctl_listen < 0 || bind(ctl_listen, (struct sockaddr *)&sa, sizeof(sa)) < 0 || listen(ctl_listen, 4) < 0)
        return -errno;
    return 0;
}

void control_poll_fds(struct pollfd *pfds, int *n, int max)
{
    if (ctl_listen < 0)
        return;
    if (*n < max)
        pfds[(*n)++] = (struct pollfd){ ctl_listen, POLLIN, 0 };
    for (int i = 0; i < nctl && *n < max; i++)
        pfds[(*n)++] = (struct pollfd){ ctl[i].fd, POLLIN, 0 };
}

static void reply(int fd, const char *text)
{
    size_t n = strlen(text);
    while (n) {
        ssize_t w = write(fd, text, n);
        if (w <= 0)
            return;
        text += w;
        n -= (size_t)w;
    }
    if (write(fd, "\n", 1) != 1)
        return;
}

static void json_str(FILE *f, const char *s)
{
    fputc('"', f);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\')
            fprintf(f, "\\%c", *s);
        else if ((unsigned char)*s < 0x20)
            fprintf(f, "\\u%04x", *s);
        else
            fputc(*s, f);
    }
    fputc('"', f);
}

static void inject(pal_event ev)
{
    ev.time_ms = comp_now_ms();
    comp_handle_pal_event(&ev);
}

static void key_event(uint32_t keysym, bool down)
{
    uint32_t kc = keymap_keycode_for(keysym);
    if (kc)
        inject((pal_event){ .type = PAL_EV_KEY, .keycode = kc, .pressed = down });
}

static int chord(char *spec)
{
    uint32_t keys[8];
    int n = 0;
    for (char *tok = strtok(spec, "+"); tok && n < 8; tok = strtok(NULL, "+")) {
        uint32_t k = keymap_keysym_from_name(tok);
        if (!k)
            return -1;
        keys[n++] = k;
    }
    if (n == 0)
        return -1;
    for (int i = 0; i < n; i++)
        key_event(keys[i], true);
    for (int i = n - 1; i >= 0; i--)
        key_event(keys[i], false);
    return 0;
}

static const char SHIFTED[] = "~!@#$%^&*()_+{}|:\"<>?";
static const char UNSHIFTED[] = "`1234567890-=[]\\;',./";

static void type_text(const char *s)
{
    for (; *s; s++) {
        char c = *s;
        bool shift = false;
        if (c >= 'A' && c <= 'Z') {
            shift = true;
            c = (char)(c - 'A' + 'a');
        } else {
            const char *p = strchr(SHIFTED, c);
            if (p && c != ' ') {
                shift = true;
                c = UNSHIFTED[p - SHIFTED];
            }
        }
        if (shift)
            key_event(LK_SHIFT_L, true);
        key_event((uint32_t)(unsigned char)c, true);
        key_event((uint32_t)(unsigned char)c, false);
        if (shift)
            key_event(LK_SHIFT_L, false);
    }
}

static void render_all(void)
{
    lv_timer_handler();
    for (int i = 0; i < C.noutputs; i++)
        lv_refr_now(C.outputs[i].disp);
}

static void run(int fd, char *line)
{
    char *save = NULL;
    char *cmd = strtok_r(line, " ", &save);
    if (!cmd)
        return reply(fd, "error empty command");
    char *a1 = strtok_r(NULL, " ", &save), *a2 = strtok_r(NULL, " ", &save);
    char *out = NULL;
    size_t outlen = 0;

    if (!strcmp(cmd, "pointer") && a1 && a2) {
        inject((pal_event){ .type = PAL_EV_POINTER_MOTION, .x = atoi(a1), .y = atoi(a2) });
        return reply(fd, "ok");
    }
    if (!strcmp(cmd, "button") && a1 && a2) {
        uint32_t b = !strcmp(a1, "left") ? LWP_BTN_LEFT : !strcmp(a1, "right") ? LWP_BTN_RIGHT : LWP_BTN_MIDDLE;
        inject((pal_event){ .type = PAL_EV_POINTER_BUTTON, .button = b, .pressed = !strcmp(a2, "down") });
        return reply(fd, "ok");
    }
    if (!strcmp(cmd, "scroll") && a1 && a2) {
        inject((pal_event){ .type = PAL_EV_POINTER_AXIS, .x = atoi(a1) * 2560, .y = atoi(a2) * 2560, .source = LWP_AXIS_WHEEL });
        return reply(fd, "ok");
    }
    if (!strcmp(cmd, "key") && a1 && a2) {
        uint32_t k = keymap_keysym_from_name(a1);
        if (!k || !keymap_keycode_for(k))
            return reply(fd, "error unknown key");
        key_event(k, !strcmp(a2, "down"));
        return reply(fd, "ok");
    }
    if (!strcmp(cmd, "chord") && a1)
        return reply(fd, chord(a1) == 0 ? "ok" : "error bad chord");
    if (!strcmp(cmd, "type") && a1) {
        // re-join the rest of the line (TEXT may contain spaces)
        char text[1024];
        snprintf(text, sizeof(text), "%s%s%s%s%s", a1, a2 ? " " : "", a2 ? a2 : "", save && *save ? " " : "",
                 save ? save : "");
        type_text(text);
        return reply(fd, "ok");
    }
    if (!strcmp(cmd, "sync")) {
        render_all();
        return reply(fd, "ok");
    }
    if (!strcmp(cmd, "screenshot") && a1) {
        render_all();
        uint32_t id = a2 ? (uint32_t)atoi(a2) : C.outputs[0].info.id;
        for (int i = 0; i < C.noutputs; i++) {
            comp_output *o = &C.outputs[i];
            if (o->info.id != id)
                continue;
            int rc = pngw_write_xrgb8888(a1, o->fb, o->info.width, o->info.height, o->stride);
            return reply(fd, rc == 0 ? "ok" : "error write failed");
        }
        return reply(fd, "error no such output");
    }
    if (!strcmp(cmd, "appearance")) {
        lumen_appearance a = lumen_theme_appearance();
        if (a1) {
            int t = lumen_theme_from_id(a1), c = a2 ? lumen_accent_from_id(a2) : (int)a.accent;
            if (t < 0 || c < 0)
                return reply(fd, "error unknown theme or accent");
            a.theme = (lumen_theme_id)t;
            a.accent = (lumen_accent_id)c;
            lumen_theme_set(&a);
            return reply(fd, "ok");
        }
        char j[128];
        snprintf(j, sizeof(j), "{\"theme\":\"%s\",\"accent\":\"%s\"}", LUMEN_THEME_IDS[a.theme],
                 LUMEN_ACCENTS[a.accent].id);
        return reply(fd, j);
    }
    if (!strcmp(cmd, "quit")) {
        C.quit = true;
        return reply(fd, "ok");
    }

    FILE *f = open_memstream(&out, &outlen);
    if (!f)
        return reply(fd, "error out of memory");
    if (!strcmp(cmd, "outputs")) {
        fputc('[', f);
        for (int i = 0; i < C.noutputs; i++) {
            pal_output *o = &C.outputs[i].info;
            fprintf(f, "%s{\"id\":%u,\"name\":", i ? "," : "", o->id);
            json_str(f, o->name);
            fprintf(f, ",\"x\":%d,\"y\":%d,\"width\":%u,\"height\":%u,\"scale\":%u}", o->x, o->y, o->width, o->height,
                    o->scale_x1000);
        }
        fputc(']', f);
    } else if (!strcmp(cmd, "windows")) {
        fputc('[', f);
        for (int i = 0; i < C.nstack; i++) {
            comp_window *w = C.stack[i];
            fprintf(f, "%s{\"gid\":%u,\"app\":", i ? "," : "", w->gid);
            json_str(f, w->client->app_id);
            fputs(",\"title\":", f);
            json_str(f, w->title);
            fprintf(f, ",\"x\":%d,\"y\":%d,\"w\":%u,\"h\":%u,\"desktop\":%d,\"states\":%u,\"tile\":%d,"
                       "\"focused\":%s,\"visible\":%s,\"mapped\":%s,\"minimized\":%s,\"keep_above\":%s,"
                       "\"fullscreen\":%s,\"output\":%u,\"pending\":%d,\"unresponsive\":%s}",
                    w->x, w->y, w->w, w->h, w->desktop, w->states, w->tile, C.focused == w ? "true" : "false",
                    window_visible(w) ? "true" : "false", w->mapped ? "true" : "false", w->minimized ? "true" : "false",
                    w->keep_above ? "true" : "false", w->fullscreen ? "true" : "false", w->output->info.id,
                    window_settled(w) ? 0 : 1,
                    w->client->unresponsive ? "true" : "false");
        }
        fputc(']', f);
    } else if (!strcmp(cmd, "state")) {
        fprintf(f, "{\"desktop\":%d,\"desktops\":%d,\"focused\":%u,\"pointer\":[%d,%d],\"grab\":%d,\"menu\":%s,\"cursor\":%u,\"title_h\":%d}",
                C.desktop, C.ndesktops, C.focused ? C.focused->gid : 0, C.px, C.py, C.grab, C.menu ? "true" : "false",
                C.cursor_shape, TITLE_H);
    } else {
        fclose(f);
        free(out);
        return reply(fd, "error unknown command");
    }
    fclose(f);
    reply(fd, out);
    free(out);
}

void control_handle(struct pollfd *pfds, int n)
{
    if (ctl_listen < 0)
        return;
    for (int i = 0; i < n; i++) {
        if (!(pfds[i].revents & (POLLIN | POLLHUP | POLLERR)))
            continue;
        if (pfds[i].fd == ctl_listen) {
            int fd = accept4(ctl_listen, NULL, NULL, SOCK_CLOEXEC);
            if (fd >= 0 && nctl < MAX_CTL) {
                ctl[nctl].fd = fd;
                ctl[nctl].len = 0;
                nctl++;
            } else if (fd >= 0) {
                close(fd);
            }
            continue;
        }
        for (int k = 0; k < nctl; k++) {
            if (ctl[k].fd != pfds[i].fd)
                continue;
            ssize_t r = read(ctl[k].fd, ctl[k].buf + ctl[k].len, sizeof(ctl[k].buf) - 1 - ctl[k].len);
            if (r <= 0) {
                close(ctl[k].fd);
                ctl[k] = ctl[--nctl];
                break;
            }
            ctl[k].len += (size_t)r;
            ctl[k].buf[ctl[k].len] = '\0';
            char *nl;
            while ((nl = strchr(ctl[k].buf, '\n'))) {
                *nl = '\0';
                char line[4096];
                snprintf(line, sizeof(line), "%s", ctl[k].buf);
                size_t consumed = (size_t)(nl - ctl[k].buf) + 1;
                memmove(ctl[k].buf, nl + 1, ctl[k].len - consumed + 1);
                ctl[k].len -= consumed;
                run(ctl[k].fd, line);
            }
            if (ctl[k].len >= sizeof(ctl[k].buf) - 1)
                ctl[k].len = 0; // overlong line: drop it
            break;
        }
    }
}
