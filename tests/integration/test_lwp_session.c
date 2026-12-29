// SPDX-License-Identifier: MIT
// End-to-end LWP test: a minimal compositor (this program) drives a real libui/LVGL app
// (lwp_demo_app) through windows, buffers, commits, pointer clicks, keyboard input, resizing and closing,
// checking the pixels the app commits.
// Usage: test_lwp_session <path-to-lwp_demo_app> <screenshot-dir>
#define _GNU_SOURCE
#include "unit/check.h"

#include <lumen/keys.h>
#include <lumen/lwp.h>
#include <lumen/pngw.h>

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BLUE    0x2E6BE6
#define ORANGE  0xE6A12E
#define GREEN   0x30A050
#define MAGENTA 0xA03070

typedef struct sbuf {
    uint32_t id, w, h, stride;
    uint8_t *map;
    size_t size;
    bool live;
} sbuf;

typedef struct swin {
    uint32_t id, req_w, req_h, cfg_w, cfg_h, acked, commits, bad_size_commits;
    uint32_t pend_serial[8], pend_w[8], pend_h[8];   /* configures sent, not yet acked */
    int npend;
    uint32_t *surface;
    char title[64];
    bool live;
} swin;

static lwp_conn *client;
static sbuf bufs[32];
static swin wins[8];
static uint32_t pongs, released, serial = 1;
static bool hello_seen;
static char app_id[64];

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static swin *win_by_id(uint32_t id)
{
    for (int i = 0; i < 8; i++)
        if (wins[i].live && wins[i].id == id)
            return &wins[i];
    return NULL;
}

static swin *win_by_title(const char *t)
{
    for (int i = 0; i < 8; i++)
        if (wins[i].live && strcmp(wins[i].title, t) == 0)
            return &wins[i];
    return NULL;
}

static sbuf *buf_by_id(uint32_t id)
{
    for (int i = 0; i < 32; i++)
        if (bufs[i].live && bufs[i].id == id)
            return &bufs[i];
    return NULL;
}

static void send_msg(lwp_msg *m)
{
    CHECK_EQ(lwp_conn_send(client, m), 0);
    lwp_msg_free(m);
}

static void configure(swin *w, uint32_t width, uint32_t height, uint32_t states)
{
    lwp_msg m;
    if (w->npend < 8) {
        w->pend_serial[w->npend] = serial;
        w->pend_w[w->npend] = width;
        w->pend_h[w->npend] = height;
        w->npend++;
    }
    lwp_msg_build(&m, LWP_CONFIGURE, w->id, serial++, width, height, states, 1000u);
    send_msg(&m);
}

/* The window's size changes when the client acknowledges a configure (docs/lwp.md §5). */
static void apply_ack(swin *w, uint32_t acked_serial)
{
    for (int i = 0; i < w->npend; i++) {
        if (w->pend_serial[i] != acked_serial)
            continue;
        if (w->pend_w[i] != w->cfg_w || w->pend_h[i] != w->cfg_h || !w->surface) {
            w->cfg_w = w->pend_w[i];
            w->cfg_h = w->pend_h[i];
            free(w->surface);
            w->surface = calloc((size_t)w->cfg_w * w->cfg_h, 4);
        }
        // drop this and every older pending configure
        memmove(w->pend_serial, w->pend_serial + i + 1, sizeof(uint32_t) * (size_t)(w->npend - i - 1));
        memmove(w->pend_w, w->pend_w + i + 1, sizeof(uint32_t) * (size_t)(w->npend - i - 1));
        memmove(w->pend_h, w->pend_h + i + 1, sizeof(uint32_t) * (size_t)(w->npend - i - 1));
        w->npend -= i + 1;
        w->acked = acked_serial;
        return;
    }
    CHECK_MSG(false, "ack for unknown configure serial %u", acked_serial);
}

static void handle(lwp_msg *m)
{
    swin *w;
    sbuf *b;
    switch (m->op) {
    case LWP_HELLO: {
        hello_seen = true;
        snprintf(app_id, sizeof(app_id), "%s", m->str);
        CHECK_EQ(m->num[0], LWP_VERSION);
        lwp_msg r;
        lwp_msg_build(&r, LWP_WELCOME, (uint32_t)LWP_VERSION, 1000u, "test-session");
        send_msg(&r);
        break;
    }
    case LWP_CREATE_WINDOW:
        for (int i = 0; i < 8; i++) {
            if (wins[i].live)
                continue;
            wins[i] = (swin){ .id = m->num[0], .req_w = m->num[1], .req_h = m->num[2], .live = true };
            snprintf(wins[i].title, sizeof(wins[i].title), "%s", m->str);
            configure(&wins[i], m->num[1], m->num[2], LWP_STATE_ACTIVATED);
            break;
        }
        break;
    case LWP_DESTROY_WINDOW:
        if ((w = win_by_id(m->num[0]))) {
            w->live = false;
            free(w->surface);
            w->surface = NULL;
        }
        break;
    case LWP_SET_TITLE:
        if ((w = win_by_id(m->num[0])))
            snprintf(w->title, sizeof(w->title), "%s", m->str);
        break;
    case LWP_CREATE_BUFFER: {
        uint32_t width = m->num[1], height = m->num[2], stride = m->num[3];
        CHECK_EQ(m->num[4], LWP_FORMAT_ARGB8888);
        CHECK(stride >= width * 4);
        CHECK_EQ(lwp_shm_check(m->fd, (size_t)stride * height), 0);
        for (int i = 0; i < 32; i++) {
            if (bufs[i].live)
                continue;
            bufs[i] = (sbuf){ .id = m->num[0], .w = width, .h = height, .stride = stride, .size = (size_t)stride * height, .live = true };
            bufs[i].map = mmap(NULL, bufs[i].size, PROT_READ, MAP_SHARED, m->fd, 0);
            CHECK(bufs[i].map != MAP_FAILED);
            break;
        }
        break;
    }
    case LWP_DESTROY_BUFFER:
        if ((b = buf_by_id(m->num[0]))) {
            munmap(b->map, b->size);
            b->live = false;
        }
        break;
    case LWP_COMMIT: {
        w = win_by_id(m->num[0]);
        b = buf_by_id(m->num[1]);
        CHECK(w && b);
        if (!w || !b)
            break;
        if (!w->surface || b->w != w->cfg_w || b->h != w->cfg_h) {
            w->bad_size_commits++;
        } else {
            for (uint32_t r = 0; r < m->nrects; r++) {
                lwp_rect rc = m->rects[r];
                int32_t x0 = rc.x < 0 ? 0 : rc.x, y0 = rc.y < 0 ? 0 : rc.y;
                int32_t x1 = rc.x + rc.w > (int32_t)b->w ? (int32_t)b->w : rc.x + rc.w;
                int32_t y1 = rc.y + rc.h > (int32_t)b->h ? (int32_t)b->h : rc.y + rc.h;
                for (int32_t y = y0; y < y1; y++)
                    memcpy(&w->surface[(size_t)y * w->cfg_w + (size_t)x0], b->map + (size_t)y * b->stride + (size_t)x0 * 4,
                           (size_t)(x1 - x0) * 4);
            }
            w->commits++;
        }
        lwp_msg r;
        lwp_msg_build(&r, LWP_BUFFER_RELEASE, b->id);
        send_msg(&r);
        released++;
        lwp_msg_build(&r, LWP_FRAME_DONE, w->id, (uint32_t)now_ms());
        send_msg(&r);
        break;
    }
    case LWP_ACK_CONFIGURE:
        if ((w = win_by_id(m->num[0])))
            apply_ack(w, m->num[1]);
        break;
    case LWP_PONG:
        pongs++;
        break;
    default:
        break;
    }
}

static int pump(int timeout_ms)
{
    struct pollfd pfd = { lwp_conn_fd(client), POLLIN | (lwp_conn_wants_write(client) ? POLLOUT : 0), 0 };
    lwp_conn_flush(client);
    if (poll(&pfd, 1, timeout_ms) <= 0)
        return 0;
    int rc = lwp_conn_read(client);
    lwp_msg m;
    int t;
    while ((t = lwp_conn_next(client, &m)) == 1) {
        handle(&m);
        lwp_msg_free(&m);
    }
    CHECK(t == 0);
    return rc == -ECONNRESET ? -1 : 0;
}

typedef bool (*cond_fn)(void *);
static bool wait_until(cond_fn fn, void *arg, int timeout_ms)
{
    uint64_t end = now_ms() + (uint64_t)timeout_ms;
    while (!fn(arg)) {
        if (now_ms() > end || pump(20) < 0)
            return fn(arg);
    }
    return true;
}

static uint32_t px(swin *w, uint32_t x, uint32_t y)
{
    return w->surface && x < w->cfg_w && y < w->cfg_h ? w->surface[(size_t)y * w->cfg_w + x] & 0xFFFFFF : 0xDEAD;
}

typedef struct pixel_wait {
    const char *title;
    uint32_t x, y, rgb;
} pixel_wait;

static bool pixel_is(void *arg)
{
    pixel_wait *p = arg;
    swin *w = win_by_title(p->title);
    return w && w->commits > 0 && px(w, p->x, p->y) == p->rgb;
}

static bool two_windows_drawn(void *arg)
{
    (void)arg;
    swin *a = win_by_title("Alpha"), *b = win_by_title("Beta");
    return a && b && a->commits && b->commits;
}

static bool all_closed(void *arg)
{
    (void)arg;
    for (int i = 0; i < 8; i++)
        if (wins[i].live)
            return false;
    return true;
}

static bool got_pong(void *arg) { return pongs >= *(uint32_t *)arg; }

static void click(swin *w, int32_t x, int32_t y)
{
    lwp_msg m;
    lwp_msg_build(&m, LWP_POINTER_ENTER, w->id, lwp_fixed_from_int(x), lwp_fixed_from_int(y));
    send_msg(&m);
    lwp_msg_build(&m, LWP_POINTER_MOTION, w->id, (uint32_t)now_ms(), lwp_fixed_from_int(x), lwp_fixed_from_int(y));
    send_msg(&m);
    pump(50);
    lwp_msg_build(&m, LWP_POINTER_BUTTON, w->id, (uint32_t)now_ms(), (uint32_t)LWP_BTN_LEFT, 1u);
    send_msg(&m);
    pump(80);
    lwp_msg_build(&m, LWP_POINTER_BUTTON, w->id, (uint32_t)now_ms(), (uint32_t)LWP_BTN_LEFT, 0u);
    send_msg(&m);
}

static void type_char(swin *w, uint32_t keycode, char c)
{
    char text[2] = { c, 0 };
    lwp_msg m;
    lwp_msg_build(&m, LWP_KEY, w->id, (uint32_t)now_ms(), keycode, (uint32_t)c, 0u, (uint32_t)LWP_KEY_PRESSED, text);
    send_msg(&m);
    pump(30);
    lwp_msg_build(&m, LWP_KEY, w->id, (uint32_t)now_ms(), keycode, (uint32_t)c, 0u, (uint32_t)LWP_KEY_RELEASED, "");
    send_msg(&m);
}

static void save(swin *w, const char *dir, const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.png", dir, name);
    if (w && w->surface)
        CHECK_EQ(pngw_write_xrgb8888(path, w->surface, w->cfg_w, w->cfg_h, (size_t)w->cfg_w * 4), 0);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s DEMO_APP SCREENSHOT_DIR\n", argv[0]);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    char dir[] = "/tmp/lwp-test-XXXXXX";
    if (!mkdtemp(dir))
        return 1;
    char sock_path[128];
    snprintf(sock_path, sizeof(sock_path), "%s/compositor.sock", dir);
    int lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    strcpy(sa.sun_path, sock_path);
    CHECK_EQ(bind(lfd, (struct sockaddr *)&sa, sizeof(sa)), 0);
    CHECK_EQ(listen(lfd, 4), 0);

    pid_t child = fork();
    if (child == 0) {
        setenv("LUMEN_DISPLAY", sock_path, 1);
        // BLOCKER-01: LeakSanitizer's exit-time scan gets the LVGL app SIGKILLed in this test (only
        // here; LVGL init/deinit alone is fine). Memory-error and UB checks stay on.
        setenv("ASAN_OPTIONS", "detect_leaks=0", 1);
        execl(argv[1], argv[1], (char *)NULL);
        _exit(127);
    }
    struct pollfd lp = { lfd, POLLIN, 0 };
    CHECK_EQ(poll(&lp, 1, 10000), 1);
    int cfd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
    CHECK(cfd >= 0);
    client = lwp_conn_new(cfd);
    uint32_t uid = 99999;
    CHECK_EQ(lwp_conn_peer(client, &uid, NULL), 0);
    CHECK_EQ(uid, getuid());

    // 1. Both windows appear and draw their initial colors at the configured size.
    check_current = "initial frames";
    CHECK(wait_until(two_windows_drawn, NULL, 10000));
    CHECK(hello_seen);
    CHECK_STR(app_id, "lumen.test.LwpDemo");
    swin *alpha = win_by_title("Alpha"), *beta = win_by_title("Beta");
    CHECK(alpha && beta);
    if (!alpha || !beta)
        goto done;
    CHECK_EQ(alpha->acked, 1u);
    pixel_wait p = { "Alpha", 10, 10, BLUE };
    CHECK(wait_until(pixel_is, &p, 3000));
    p = (pixel_wait){ "Beta", 10, 230, GREEN };
    CHECK(wait_until(pixel_is, &p, 3000));
    save(alpha, argv[2], "lwp-alpha-initial");
    save(beta, argv[2], "lwp-beta-initial");
    // The button is drawn in the middle (not background colored there).
    CHECK(px(alpha, 200, 150) != BLUE);

    // 2. Clicking the button turns Alpha orange.
    check_current = "click";
    click(alpha, 200, 150);
    p = (pixel_wait){ "Alpha", 10, 10, ORANGE };
    CHECK_MSG(wait_until(pixel_is, &p, 5000), "Alpha did not turn orange (pixel %06x)", px(alpha, 10, 10));
    save(alpha, argv[2], "lwp-alpha-clicked");

    // 3. Typing 'x' into Beta's focused text field turns it magenta.
    check_current = "keyboard";
    lwp_msg m;
    lwp_msg_build(&m, LWP_FOCUS, beta->id, 1u);
    send_msg(&m);
    type_char(beta, 30 /* KEY_A */, 'a');
    type_char(beta, 45 /* KEY_X */, 'x');
    p = (pixel_wait){ "Beta", 10, 230, MAGENTA };
    CHECK_MSG(wait_until(pixel_is, &p, 5000), "Beta did not turn magenta (pixel %06x)", px(beta, 10, 230));
    save(beta, argv[2], "lwp-beta-typed");

    // 4. Resize Alpha: the app acks, reallocates and commits at the new size.
    check_current = "resize";
    configure(alpha, 520, 360, LWP_STATE_ACTIVATED | LWP_STATE_MAXIMIZED);
    uint32_t before = alpha->commits;
    p = (pixel_wait){ "Alpha", 510, 350, ORANGE };
    CHECK_MSG(wait_until(pixel_is, &p, 5000), "no full frame at 520x360 (pixel %06x)", px(alpha, 510, 350));
    CHECK(alpha->commits > before);
    CHECK_EQ(alpha->acked, serial - 1);
    CHECK_EQ(alpha->bad_size_commits, 0u);
    CHECK(px(alpha, 260, 180) != ORANGE); // button re-centred in the new size
    save(alpha, argv[2], "lwp-alpha-resized");

    // 5. Ping/pong keeps the window responsive.
    check_current = "ping";
    lwp_msg_build(&m, LWP_PING, 77u);
    send_msg(&m);
    uint32_t want = 1;
    CHECK(wait_until(got_pong, &want, 3000));

    // 6. Closing both windows ends the app with status 0.
    check_current = "close";
    lwp_msg_build(&m, LWP_CLOSE_REQUEST, alpha->id);
    send_msg(&m);
    lwp_msg_build(&m, LWP_CLOSE_REQUEST, beta->id);
    send_msg(&m);
    CHECK(wait_until(all_closed, NULL, 5000));
    CHECK(released > 0);

done:;
    int status = -1;
    uint64_t t_close = now_ms();
    for (int i = 0; i < 500; i++) {
        pump(20);
        if (waitpid(child, &status, WNOHANG) == child)
            break;
    }
    (void)t_close;
    if (waitpid(child, &status, WNOHANG) == 0) {
        kill(child, SIGKILL);
        waitpid(child, &status, 0);
    }
    check_current = "exit";
    CHECK_MSG(WIFEXITED(status) && WEXITSTATUS(status) == 0, "demo app exit status %d", status);
    lwp_conn_free(client);
    close(lfd);
    unlink(sock_path);
    rmdir(dir);
    for (int i = 0; i < 8; i++)
        free(wins[i].surface);
    return check_report("integration.lwp_session");
}
