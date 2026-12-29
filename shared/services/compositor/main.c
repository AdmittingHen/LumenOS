// SPDX-License-Identifier: MIT
// lumen-compositor entry point and main loop.
//
//   lumen-compositor [--pal OPTIONS] [--socket PATH] [--control PATH] [--desktops N]
//                    [--ready-fd N] [--exec "COMMAND ARGS"]... [--verbose]
//
// --pal       backend options, e.g. "outputs=1280x800" or "outputs=1280x800,1024x768@1500"
// --socket    LWP socket (default $XDG_RUNTIME_DIR/lumen/compositor.sock)
// --control   test control socket (docs/compositor.md); never enabled by default
// --exec      start a client once the socket is up (LUMEN_DISPLAY is set for it)
#define _GNU_SOURCE
#include "comp.h"
#include <lumen/conf.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

comp_state C;
static volatile sig_atomic_t got_signal;

uint32_t comp_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000);
}

void comp_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("lumen-compositor: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

void comp_handle_pal_event(const pal_event *ev)
{
    switch (ev->type) {
    case PAL_EV_POINTER_MOTION: input_pointer_motion(ev->x, ev->y); break;
    case PAL_EV_POINTER_BUTTON: input_pointer_button(ev->button, ev->pressed); break;
    case PAL_EV_POINTER_AXIS: input_pointer_axis(ev->x, ev->y, ev->source); break;
    case PAL_EV_KEY: input_key(ev->keycode, ev->pressed, ev->repeat); break;
    case PAL_EV_QUIT: C.quit = true; break;
    default: break;
    }
}

static void on_signal(int s)
{
    got_signal = s;
}

static int open_socket(const char *path)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof(sa.sun_path))
        return -1;
    strcpy(sa.sun_path, path);
    char dir[256];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = '\0';
        mkdir(dir, 0700);
    }
    int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (probe >= 0 && connect(probe, (struct sockaddr *)&sa, sizeof(sa)) == 0) {
        close(probe);
        comp_log("another compositor is already running on %s", path);
        return -1;
    }
    if (probe >= 0)
        close(probe);
    unlink(path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    mode_t old = umask(0177);
    int rc = fd < 0 ? -1 : bind(fd, (struct sockaddr *)&sa, sizeof(sa));
    umask(old);
    if (rc < 0 || listen(fd, 32) < 0) {
        comp_log("cannot listen on %s: %s", path, strerror(errno));
        if (fd >= 0)
            close(fd);
        return -1;
    }
    return fd;
}

static void spawn(const char *cmdline)
{
    char **argv;
    if (conf_split_words(cmdline, &argv) <= 0) {
        conf_free_words(argv);
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        setenv("LUMEN_DISPLAY", C.socket_path, 1);
        signal(SIGPIPE, SIG_DFL);
        execvp(argv[0], argv);
        fprintf(stderr, "lumen-compositor: cannot run %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    conf_free_words(argv);
}

static void usage(void)
{
    fprintf(stderr, "usage: lumen-compositor [--pal OPTIONS] [--socket PATH] [--control PATH] [--desktops N]\n"
                    "                        [--ready-fd N] [--exec COMMAND]... [--verbose]\n");
}

int main(int argc, char **argv)
{
    const char *pal_opts = "outputs=1280x800", *control = NULL;
    const char *execs[16];
    int nexec = 0, ready_fd = -1;
    C.ndesktops = NDESKTOPS_DEFAULT;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--pal") && v)
            pal_opts = argv[++i];
        else if (!strcmp(a, "--socket") && v)
            snprintf(C.socket_path, sizeof(C.socket_path), "%s", argv[++i]);
        else if (!strcmp(a, "--control") && v)
            control = argv[++i];
        else if (!strcmp(a, "--desktops") && v)
            C.ndesktops = atoi(argv[++i]);
        else if (!strcmp(a, "--ready-fd") && v)
            ready_fd = atoi(argv[++i]);
        else if (!strcmp(a, "--exec") && v && nexec < 16)
            execs[nexec++] = argv[++i];
        else if (!strcmp(a, "--verbose"))
            C.verbose = true;
        else {
            usage();
            return 2;
        }
    }
    if (C.ndesktops < 1 || C.ndesktops > 20)
        C.ndesktops = NDESKTOPS_DEFAULT;
    if (!C.socket_path[0] && lwp_default_path(C.socket_path, sizeof(C.socket_path)) < 0) {
        comp_log("XDG_RUNTIME_DIR is not set; pass --socket");
        return 1;
    }
    C.session_uid = getuid();
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_DFL);
    struct sigaction sa = { .sa_handler = on_signal };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    int rc = pal_open(pal_opts);
    if (rc < 0) {
        comp_log("cannot open the %s platform (%s): %s", pal_backend_name(), pal_opts, strerror(-rc));
        return 1;
    }
    lv_init();
    lv_tick_set_cb(comp_now_ms);
    lumen_theme_init(NULL);
    lumen_theme_on_change(comp_theme_changed, NULL);
    if (outputs_init() <= 0) {
        comp_log("no outputs");
        return 1;
    }
    cursor_init();
    comp_output *p = output_primary();
    C.px = p->info.x + (int32_t)p->info.width / 2;
    C.py = p->info.y + (int32_t)p->info.height / 2;
    cursor_move(C.px, C.py);

    C.listen_fd = open_socket(C.socket_path);
    if (C.listen_fd < 0)
        return 1;
    if (control && control_open(control) < 0) {
        comp_log("cannot open the control socket %s", control);
        return 1;
    }
    if (C.verbose)
        comp_log("%s backend, %d output(s), socket %s", pal_backend_name(), C.noutputs, C.socket_path);
    if (ready_fd >= 0) {
        if (write(ready_fd, "ready\n", 6) != 6)
            comp_log("could not signal readiness");
        close(ready_fd);
    }
    for (int i = 0; i < nexec; i++)
        spawn(execs[i]);

    struct pollfd pfds[256];
    comp_client *pc[256];
    uint32_t last_ping = comp_now_ms();
    while (!C.quit && !got_signal) {
        int n = 0;
        pfds[n++] = (struct pollfd){ C.listen_fd, POLLIN, 0 };
        int pal_fd = pal_event_fd();
        if (pal_fd >= 0)
            pfds[n++] = (struct pollfd){ pal_fd, POLLIN, 0 };
        int first_client = n;
        for (comp_client *c = C.clients; c && n < 200; c = c->next) {
            if (c->dead)
                continue;
            pc[n] = c;
            pfds[n++] = (struct pollfd){ lwp_conn_fd(c->conn), (short)(POLLIN | (lwp_conn_wants_write(c->conn) ? POLLOUT : 0)), 0 };
        }
        int first_ctl = n;
        control_poll_fds(pfds, &n, 256);

        uint32_t next = lv_timer_handler();
        int timeout = (int)(next < 16 ? next : 16); // 16 ms keeps SDL input and animations smooth
        if (poll(pfds, (nfds_t)n, timeout) > 0) {
            for (int i = first_client; i < first_ctl; i++) {
                comp_client *c = pc[i];
                if (pfds[i].revents & POLLOUT)
                    lwp_conn_flush(c->conn);
                if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR))
                    client_read(c);
            }
            if (pfds[0].revents & POLLIN)
                clients_accept(C.listen_fd);
            control_handle(pfds + first_ctl, n - first_ctl);
        }
        pal_event ev;
        while (pal_next_event(&ev) == 1)
            comp_handle_pal_event(&ev);
        clients_reap();
        uint32_t now = comp_now_ms();
        if (now - last_ping > 1000) {
            clients_ping();
            last_ping = now;
        }
        while (waitpid(-1, NULL, WNOHANG) > 0)
            ;
    }
    for (comp_client *c = C.clients; c; c = c->next)
        client_kill(c, NULL);
    clients_reap();
    close(C.listen_fd);
    unlink(C.socket_path);
    lv_deinit();
    pal_close();
    return 0;
}
