// SPDX-License-Identifier: MIT
// lbusd entry point: arguments, listening socket, signals and the poll() loop.
//
//   lbusd --session | --system [--address PATH] [--services-dir DIR]... [--policy-dir DIR]
//         [--ready-fd N] [--verbose]
//
// --ready-fd N: write "ready\n" to fd N once the socket is listening (for init systems and tests).
// SIGHUP reloads service and policy files; SIGTERM/SIGINT shut down cleanly.
#include "lbusd.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

bus g_bus;

static int sig_pipe[2] = { -1, -1 };

static void on_signal(int sig)
{
    int saved = errno;
    unsigned char b = (unsigned char)sig;
    ssize_t n = write(sig_pipe[1], &b, 1);
    (void)n;
    errno = saved;
}

static int mkdir_p(const char *dir, mode_t mode)
{
    char tmp[4096];
    if (snprintf(tmp, sizeof(tmp), "%s", dir) >= (int)sizeof(tmp))
        return -1;
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (mkdir(tmp, mode) < 0 && errno != EEXIST)
            return -1;
        *p = '/';
    }
    return mkdir(tmp, mode) < 0 && errno != EEXIST ? -1 : 0;
}

static int open_listener(const char *path)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof(sa.sun_path)) {
        log_msg("socket path too long: %s", path);
        return -1;
    }
    strcpy(sa.sun_path, path);
    char dir[4096];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = '\0';
        if (mkdir_p(dir, g_bus.system ? 0755 : 0700) < 0) {
            log_msg("cannot create %s: %s", dir, strerror(errno));
            return -1;
        }
    }
    // A socket file that nobody answers on is stale; one that answers means another daemon runs.
    int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (probe >= 0) {
        if (connect(probe, (struct sockaddr *)&sa, sizeof(sa)) == 0) {
            close(probe);
            log_msg("another bus daemon is already listening on %s", path);
            return -1;
        }
        close(probe);
    }
    unlink(path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return -1;
    mode_t old = umask(g_bus.system ? 0111 : 0177);
    int rc = bind(fd, (struct sockaddr *)&sa, sizeof(sa));
    umask(old);
    if (rc < 0 || listen(fd, 128) < 0) {
        log_msg("cannot listen on %s: %s", path, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static void add_services_dir(const char *dir)
{
    char **n = realloc(g_bus.service_dirs, (size_t)(g_bus.nservice_dirs + 1) * sizeof(char *));
    if (!n)
        return;
    g_bus.service_dirs = n;
    g_bus.service_dirs[g_bus.nservice_dirs++] = strdup(dir);
}

static void usage(void)
{
    fprintf(stderr, "usage: lbusd --session|--system [--address PATH] [--services-dir DIR]... "
                    "[--policy-dir DIR] [--ready-fd N] [--verbose]\n");
}

int main(int argc, char **argv)
{
    int mode = -1, ready_fd = -1;
    bool custom_services = false, custom_policy = false;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *val = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--session"))
            mode = 0;
        else if (!strcmp(a, "--system"))
            mode = 1;
        else if (!strcmp(a, "--verbose"))
            g_bus.verbose = true;
        else if (!strcmp(a, "--address") && val)
            g_bus.address = strdup(argv[++i]);
        else if (!strcmp(a, "--services-dir") && val) {
            add_services_dir(argv[++i]);
            custom_services = true;
        } else if (!strcmp(a, "--policy-dir") && val) {
            g_bus.policy_dir = strdup(argv[++i]);
            custom_policy = true;
        } else if (!strcmp(a, "--ready-fd") && val)
            ready_fd = atoi(argv[++i]);
        else {
            usage();
            return 2;
        }
    }
    if (mode < 0) {
        usage();
        return 2;
    }
    g_bus.system = mode == 1;
    g_bus.owner_uid = getuid();
    g_bus.next_serial = 1;

    if (!g_bus.address) {
        if (g_bus.system) {
            g_bus.address = strdup("/run/lumen/system.bus");
        } else {
            const char *rt = getenv("XDG_RUNTIME_DIR");
            if (!rt || !*rt) {
                log_msg("XDG_RUNTIME_DIR is not set; pass --address");
                return 1;
            }
            char path[4096];
            snprintf(path, sizeof(path), "%s/lumen/session.bus", rt);
            g_bus.address = strdup(path);
        }
    }
    if (!custom_services) {
        add_services_dir(g_bus.system ? "/usr/share/lumen/bus-services/system" : "/usr/share/lumen/bus-services/session");
        const char *home = getenv("HOME");
        if (!g_bus.system && home) {
            char path[4096];
            snprintf(path, sizeof(path), "%s/.local/share/lumen/bus-services", home);
            add_services_dir(path);
        }
    }
    if (!custom_policy && g_bus.system)
        g_bus.policy_dir = strdup("/usr/share/lumen/bus-policy");

    if (pipe2(sig_pipe, O_CLOEXEC | O_NONBLOCK) < 0)
        return 1;
    struct sigaction sa = { .sa_handler = on_signal };
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGCHLD, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    services_load();
    policy_load();
    g_bus.listen_fd = open_listener(g_bus.address);
    if (g_bus.listen_fd < 0)
        return 1;
    if (g_bus.verbose)
        log_msg("listening on %s", g_bus.address);
    if (ready_fd >= 0) {
        ssize_t n = write(ready_fd, "ready\n", 6);
        (void)n;
        close(ready_fd);
    }

    struct pollfd *pfds = NULL;
    bconn **pconns = NULL;
    size_t pcap = 0;
    bool running = true;
    while (running) {
        size_t need = (size_t)g_bus.nconns + 2;
        if (need > pcap) {
            pcap = need * 2;
            pfds = realloc(pfds, pcap * sizeof(*pfds));
            pconns = realloc(pconns, pcap * sizeof(*pconns));
            if (!pfds || !pconns)
                return 1;
        }
        size_t n = 0;
        pfds[n++] = (struct pollfd){ g_bus.listen_fd, POLLIN, 0 };
        pfds[n++] = (struct pollfd){ sig_pipe[0], POLLIN, 0 };
        for (bconn *c = g_bus.conns; c; c = c->next) {
            if (c->dead)
                continue;
            pconns[n] = c;
            pfds[n++] = (struct pollfd){ c->fd, (short)(POLLIN | (c->out_head ? POLLOUT : 0)), 0 };
        }
        int timeout = activation_next_deadline_ms();
        if (timeout < 0 || timeout > 1000)
            timeout = 1000;
        int rc = poll(pfds, (nfds_t)n, timeout);
        if (rc < 0 && errno != EINTR)
            break;
        if (rc > 0) {
            if (pfds[1].revents & POLLIN) {
                unsigned char sigs[64];
                ssize_t k = read(sig_pipe[0], sigs, sizeof(sigs));
                for (ssize_t i = 0; i < k; i++) {
                    if (sigs[i] == SIGCHLD)
                        activation_reap_children();
                    else if (sigs[i] == SIGHUP) {
                        services_load();
                        policy_load();
                        log_msg("reloaded service and policy files");
                    } else if (sigs[i] == SIGTERM || sigs[i] == SIGINT)
                        running = false;
                }
            }
            for (size_t i = 2; i < n; i++) {
                bconn *c = pconns[i];
                if (c->dead)
                    continue;
                if (pfds[i].revents & POLLOUT)
                    conn_flush(c);
                if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR))
                    conn_read(c);
            }
            if (pfds[0].revents & POLLIN)
                conn_accept(g_bus.listen_fd);
        }
        activation_check_timeouts();
        expire_expected();
        conn_reap_dead();
    }
    if (g_bus.verbose)
        log_msg("shutting down");
    for (bconn *c = g_bus.conns; c; c = c->next)
        conn_kill(c, NULL);
    conn_reap_dead();
    close(g_bus.listen_fd);
    unlink(g_bus.address);
    free(pfds);
    free(pconns);
    return 0;
}
