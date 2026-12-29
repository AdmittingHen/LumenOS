// SPDX-License-Identifier: MIT
// lbusd service activation (docs/lbus.md §5) and name-ownership policy (§6).
#include "lbusd.h"
#include <lumen/conf.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---------------- service files ---------------- */

static void services_free(void)
{
    while (g_bus.services) {
        service *s = g_bus.services;
        g_bus.services = s->next;
        free(s->name);
        free(s->exec);
        free(s->user);
        free(s->file);
        free(s);
    }
}

static bool has_suffix(const char *s, const char *suffix)
{
    size_t n = strlen(s), m = strlen(suffix);
    return n > m && strcmp(s + n - m, suffix) == 0;
}

static void load_service_file(const char *path)
{
    char *err = NULL;
    conf_doc *d = conf_parse_file(path, &err);
    if (!d) {
        log_msg("ignoring service file: %s", err ? err : path);
        free(err);
        return;
    }
    const char *name = conf_get(d, "Service", "Name");
    const char *exec = conf_get(d, "Service", "Exec");
    const char *user = conf_get(d, "Service", "User");
    if (!name || !lbus_valid_well_known_name(name) || !exec || exec[0] != '/') {
        log_msg("ignoring %s: needs [Service] Name (a well-known name) and an absolute Exec", path);
    } else if (service_find(name)) {
        log_msg("ignoring %s: %s is already provided by another service file", path, name);
    } else {
        service *s = calloc(1, sizeof(*s));
        if (s && (s->name = strdup(name)) && (s->exec = strdup(exec)) && (s->file = strdup(path)) &&
            (!user || (s->user = strdup(user)))) {
            s->next = g_bus.services;
            g_bus.services = s;
        } else if (s) {
            free(s->name);
            free(s->exec);
            free(s->file);
            free(s);
        }
    }
    conf_free(d);
}

void services_load(void)
{
    services_free();
    for (int i = 0; i < g_bus.nservice_dirs; i++) {
        DIR *dir = opendir(g_bus.service_dirs[i]);
        if (!dir)
            continue;
        struct dirent *e;
        while ((e = readdir(dir))) {
            if (e->d_name[0] == '.' || !has_suffix(e->d_name, ".service"))
                continue;
            char path[4096];
            if (snprintf(path, sizeof(path), "%s/%s", g_bus.service_dirs[i], e->d_name) < (int)sizeof(path))
                load_service_file(path);
        }
        closedir(dir);
    }
}

const service *service_find(const char *name)
{
    for (service *s = g_bus.services; s; s = s->next)
        if (strcmp(s->name, name) == 0)
            return s;
    return NULL;
}

/* ---------------- activation ---------------- */

static activation *activation_find(const char *name)
{
    for (activation *a = g_bus.activations; a; a = a->next)
        if (strcmp(a->name, name) == 0)
            return a;
    return NULL;
}

static pid_t spawn(const service *s)
{
    char **argv;
    if (conf_split_words(s->exec, &argv) <= 0) {
        conf_free_words(argv);
        return -1;
    }
    struct passwd *pw = NULL;
    if (s->user && g_bus.system) {
        pw = getpwnam(s->user);
        if (!pw) {
            log_msg("%s: unknown user %s", s->name, s->user);
            conf_free_words(argv);
            return -1;
        }
    }
    pid_t pid = fork();
    if (pid == 0) {
        sigset_t all;
        sigemptyset(&all);
        sigprocmask(SIG_SETMASK, &all, NULL);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (devnull > 2)
                close(devnull);
        }
        setsid();
        setenv("LUMEN_BUS_ADDRESS", g_bus.address, 1);
        if (pw && (initgroups(pw->pw_name, pw->pw_gid) < 0 || setgid(pw->pw_gid) < 0 || setuid(pw->pw_uid) < 0))
            _exit(126);
        execv(argv[0], argv);
        _exit(127);
    }
    conf_free_words(argv);
    return pid;
}

bool activation_start(const char *name, lbus_msg *m, uint64_t caller_id)
{
    activation *a = activation_find(name);
    if (!a) {
        const service *s = service_find(name);
        if (!s)
            return false;
        a = calloc(1, sizeof(*a));
        if (!a || !(a->name = strdup(name))) {
            free(a);
            return false;
        }
        a->pid = spawn(s);
        if (a->pid < 0) {
            free(a->name);
            free(a);
            return false;
        }
        a->deadline_ms = lbus_now_ms() + ACTIVATION_TIMEOUT_MS;
        a->next = g_bus.activations;
        g_bus.activations = a;
        if (g_bus.verbose)
            log_msg("activating %s (pid %d)", name, (int)a->pid);
    }
    queued_call *q = calloc(1, sizeof(*q));
    if (!q)
        return false;
    q->msg = m;
    q->caller_id = caller_id;
    // keep arrival order
    queued_call **tail = &a->calls;
    while (*tail)
        tail = &(*tail)->next;
    *tail = q;
    return true;
}

static void activation_remove(activation *a)
{
    for (activation **pp = &g_bus.activations; *pp; pp = &(*pp)->next) {
        if (*pp == a) {
            *pp = a->next;
            break;
        }
    }
    free(a->name);
    free(a);
}

static void activation_fail(activation *a, const char *why)
{
    log_msg("activation of %s failed: %s", a->name, why);
    while (a->calls) {
        queued_call *q = a->calls;
        a->calls = q->next;
        if (!(q->msg->flags & LBUS_FLAG_NO_REPLY))
            send_error(q->caller_id, q->msg->serial, LBUS_ERR_ACTIVATION_FAILED, "%s could not be started: %s",
                       a->name, why);
        lbus_msg_free(q->msg);
        free(q);
    }
    activation_remove(a);
}

void activation_name_acquired(const char *name)
{
    activation *a = activation_find(name);
    if (!a)
        return;
    queued_call *calls = a->calls;
    a->calls = NULL;
    activation_remove(a);
    while (calls) {
        queued_call *q = calls;
        calls = q->next;
        if (!q->msg->member) { // StartServiceByName request
            bconn *c = conn_by_id(q->caller_id);
            if (c)
                send_reply(c, q->msg->serial, lbus_pack("u", (uint64_t)1));
            lbus_msg_free(q->msg);
        } else {
            route_queued(q->msg, q->caller_id);
        }
        free(q);
    }
}

void activation_reap_children(void)
{
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for (activation *a = g_bus.activations; a; a = a->next) {
            if (a->pid != pid)
                continue;
            char why[64];
            if (WIFEXITED(status))
                snprintf(why, sizeof(why), "exited with status %d before owning its name", WEXITSTATUS(status));
            else
                snprintf(why, sizeof(why), "killed by signal %d", WTERMSIG(status));
            activation_fail(a, why);
            break;
        }
    }
}

void activation_check_timeouts(void)
{
    uint64_t now = lbus_now_ms();
    for (activation *a = g_bus.activations, *next; a; a = next) {
        next = a->next;
        if (a->deadline_ms <= now)
            activation_fail(a, "timed out");
    }
}

int activation_next_deadline_ms(void)
{
    uint64_t now = lbus_now_ms(), best = UINT64_MAX;
    for (activation *a = g_bus.activations; a; a = a->next)
        if (a->deadline_ms < best)
            best = a->deadline_ms;
    if (best == UINT64_MAX)
        return -1;
    return best <= now ? 0 : (int)(best - now);
}

/* ---------------- policy ---------------- */

static void policy_free(void)
{
    while (g_bus.policy) {
        policy_rule *p = g_bus.policy;
        g_bus.policy = p->next;
        free(p->name);
        free(p);
    }
}

static void load_policy_file(const char *path)
{
    char *err = NULL;
    conf_doc *d = conf_parse_file(path, &err);
    if (!d) {
        log_msg("ignoring policy file: %s", err ? err : path);
        free(err);
        return;
    }
    for (size_t i = 0; i < conf_section_count(d); i++) {
        const char *sec = conf_section_name(d, i);
        if (strncmp(sec, "Own ", 4) != 0 || !lbus_valid_well_known_name(sec + 4))
            continue;
        policy_rule *p = calloc(1, sizeof(*p));
        if (!p || !(p->name = strdup(sec + 4))) {
            free(p);
            break;
        }
        char **items;
        int n = conf_split_list(conf_get_default(d, sec, "Users", ""), &items);
        for (int k = 0; k < n && p->nuids < 32; k++) {
            struct passwd *pw = getpwnam(items[k]);
            char *end;
            long v = strtol(items[k], &end, 10);
            if (pw)
                p->uids[p->nuids++] = pw->pw_uid;
            else if (!*end && v >= 0)
                p->uids[p->nuids++] = (uid_t)v;
        }
        conf_free_words(items);
        n = conf_split_list(conf_get_default(d, sec, "Groups", ""), &items);
        for (int k = 0; k < n && p->ngids < 32; k++) {
            struct group *gr = getgrnam(items[k]);
            char *end;
            long v = strtol(items[k], &end, 10);
            if (gr)
                p->gids[p->ngids++] = gr->gr_gid;
            else if (!*end && v >= 0)
                p->gids[p->ngids++] = (gid_t)v;
        }
        conf_free_words(items);
        p->next = g_bus.policy;
        g_bus.policy = p;
    }
    conf_free(d);
}

void policy_load(void)
{
    policy_free();
    if (!g_bus.policy_dir)
        return;
    DIR *dir = opendir(g_bus.policy_dir);
    if (!dir)
        return;
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (e->d_name[0] == '.' || !has_suffix(e->d_name, ".conf"))
            continue;
        char path[4096];
        if (snprintf(path, sizeof(path), "%s/%s", g_bus.policy_dir, e->d_name) < (int)sizeof(path))
            load_policy_file(path);
    }
    closedir(dir);
}

bool policy_may_own(const bconn *c, const char *name)
{
    if (!g_bus.system || c->uid == 0)
        return true;
    for (const policy_rule *p = g_bus.policy; p; p = p->next) {
        if (strcmp(p->name, name) != 0)
            continue;
        for (int i = 0; i < p->nuids; i++)
            if (p->uids[i] == c->uid)
                return true;
        for (int i = 0; i < p->ngids; i++) {
            if (p->gids[i] == c->gid)
                return true;
            for (int k = 0; k < c->ngroups; k++)
                if (c->groups[k] == p->gids[i])
                    return true;
        }
    }
    return false;
}
