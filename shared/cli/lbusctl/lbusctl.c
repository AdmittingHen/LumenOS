// SPDX-License-Identifier: MIT
// lbusctl — command-line client for the Lumen Bus (docs/lbus.md).
#define _GNU_SOURCE
#include <lumen/lbus.h>

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char USAGE[] =
    "usage: lbusctl [--system | --session | --address PATH] [--timeout MS] COMMAND\n"
    "\n"
    "commands:\n"
    "  list                                  names on the bus\n"
    "  activatable                           names that can be started on demand\n"
    "  owner NAME                            unique name owning NAME\n"
    "  creds NAME                            uid, gid and pid of NAME's owner\n"
    "  start NAME                            start the service providing NAME\n"
    "  call DEST PATH IFACE.METHOD [ARG...]  call a method; each ARG is one value in text form\n"
    "  emit PATH IFACE.SIGNAL [ARG...]       emit a signal\n"
    "  introspect DEST [PATH]                describe the interfaces of an object (default PATH /)\n"
    "  get DEST PATH IFACE PROPERTY          read a property\n"
    "  set DEST PATH IFACE PROPERTY VALUE    write a property\n"
    "  monitor                               print every message on the bus\n"
    "\n"
    "values: 42  42u  1.5  true  nil  \"text\"  bytes:0aff  [1, 2]  {\"key\": \"value\"}\n";

static int timeout_ms = 25000;

static int split_member(const char *spec, char **iface, char **member)
{
    const char *dot = strrchr(spec, '.');
    if (!dot || dot == spec) {
        fprintf(stderr, "lbusctl: expected IFACE.MEMBER, got '%s'\n", spec);
        return -1;
    }
    *iface = strndup(spec, (size_t)(dot - spec));
    *member = strdup(dot + 1);
    return 0;
}

static lbus_val *parse_args(int argc, char **argv)
{
    lbus_val *args = lbus_array();
    for (int i = 0; i < argc; i++) {
        lbus_val *v;
        const char *err = NULL;
        if (lbus_val_from_text(argv[i], &v, &err) < 0) {
            fprintf(stderr, "lbusctl: cannot parse argument %d: %s\n", i + 1, argv[i]);
            if (err)
                fprintf(stderr, "          near: %s\n", err);
            lbus_val_free(args);
            return NULL;
        }
        lbus_array_append(args, v);
    }
    return args;
}

static int print_result(int rc, lbus_result *r, bool unwrap_single)
{
    if (rc < 0) {
        fprintf(stderr, "lbusctl: %s\n", rc == -ETIMEDOUT ? "no reply (timed out)" : strerror(-rc));
        return 1;
    }
    if (r->error) {
        fprintf(stderr, "Error %s: %s\n", r->error, r->message);
        lbus_result_free(r);
        return 1;
    }
    const lbus_val *out = r->body;
    if (unwrap_single && r->body->arr.count == 1)
        out = r->body->arr.items[0];
    if (!(unwrap_single && r->body->arr.count == 0)) {
        char *t = lbus_val_to_text(out);
        printf("%s\n", t ? t : "(unprintable)");
        free(t);
    }
    lbus_result_free(r);
    return 0;
}

static int bus_call(lbus_conn *c, const char *member, lbus_val *args, bool unwrap)
{
    lbus_result r;
    int rc = lbus_call(c, LBUS_BUS_NAME, LBUS_BUS_PATH, LBUS_BUS_IFACE, member, args, timeout_ms, &r);
    return print_result(rc, &r, unwrap);
}

static volatile sig_atomic_t stop;
static void on_sigint(int s) { (void)s; stop = 1; }

static void print_raw(lbus_conn *c, const lbus_msg *m, void *ud)
{
    (void)c;
    (void)ud;
    static const char *const types[] = { "?", "call", "reply", "error", "signal" };
    char *body = lbus_val_to_text(m->body);
    printf("%-6s serial=%u", types[m->type], m->serial);
    if (m->reply_serial)
        printf(" reply_serial=%u", m->reply_serial);
    printf(" sender=%s", m->sender ? m->sender : "-");
    if (m->uid != UINT64_MAX)
        printf(" uid=%llu", (unsigned long long)m->uid);
    if (m->dest)
        printf(" dest=%s", m->dest);
    if (m->path)
        printf(" path=%s", m->path);
    if (m->iface || m->member)
        printf(" member=%s.%s", m->iface ? m->iface : "", m->member ? m->member : "");
    if (m->error)
        printf(" error=%s", m->error);
    printf("\n  %s\n", body ? body : "");
    fflush(stdout);
    free(body);
}

static int monitor(lbus_conn *c)
{
    lbus_result r;
    int rc = lbus_call(c, LBUS_BUS_NAME, LBUS_BUS_PATH, LBUS_BUS_IFACE, "BecomeMonitor", NULL, timeout_ms, &r);
    if (rc < 0 || r.error)
        return print_result(rc, &r, true);
    lbus_result_free(&r);
    lbus_set_raw_handler(c, print_raw, NULL);
    signal(SIGINT, on_sigint);
    signal(SIGTERM, on_sigint);
    setvbuf(stdout, NULL, _IOLBF, 0);
    while (!stop && lbus_dispatch(c, 500) >= 0)
        ;
    return 0;
}

int main(int argc, char **argv)
{
    const char *address = NULL;
    int which = 0; // 0 session, 1 system
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--system"))
            which = 1;
        else if (!strcmp(argv[i], "--session"))
            which = 0;
        else if (!strcmp(argv[i], "--address") && i + 1 < argc)
            address = argv[++i];
        else if (!strcmp(argv[i], "--timeout") && i + 1 < argc)
            timeout_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            fputs(USAGE, stdout);
            return 0;
        } else {
            fputs(USAGE, stderr);
            return 2;
        }
    }
    if (i >= argc) {
        fputs(USAGE, stderr);
        return 2;
    }
    const char *cmd = argv[i++];
    int nargs = argc - i;
    char **a = argv + i;

    lbus_conn *c = address ? lbus_open(address) : which ? lbus_open_system() : lbus_open_session();
    if (!c) {
        fprintf(stderr, "lbusctl: cannot connect to the %s bus: %s\n", address ? address : which ? "system" : "session",
                strerror(errno));
        return 1;
    }
    int rc = 2;
    char *iface = NULL, *member = NULL;
    if (!strcmp(cmd, "list") && nargs == 0) {
        rc = bus_call(c, "ListNames", NULL, true);
    } else if (!strcmp(cmd, "activatable") && nargs == 0) {
        rc = bus_call(c, "ListActivatableNames", NULL, true);
    } else if (!strcmp(cmd, "owner") && nargs == 1) {
        rc = bus_call(c, "GetNameOwner", lbus_pack("s", a[0]), true);
    } else if (!strcmp(cmd, "creds") && nargs == 1) {
        rc = bus_call(c, "GetConnectionCredentials", lbus_pack("s", a[0]), true);
    } else if (!strcmp(cmd, "start") && nargs == 1) {
        rc = bus_call(c, "StartServiceByName", lbus_pack("s", a[0]), true);
    } else if (!strcmp(cmd, "call") && nargs >= 3 && split_member(a[2], &iface, &member) == 0) {
        lbus_val *args = parse_args(nargs - 3, a + 3);
        if (args) {
            lbus_result r;
            rc = print_result(lbus_call(c, a[0], a[1], iface, member, args, timeout_ms, &r), &r, false);
        } else {
            rc = 2;
        }
    } else if (!strcmp(cmd, "emit") && nargs >= 2 && split_member(a[1], &iface, &member) == 0) {
        lbus_val *args = parse_args(nargs - 2, a + 2);
        rc = 2;
        if (args) {
            int e = lbus_emit(c, NULL, a[0], iface, member, args);
            if (e < 0)
                fprintf(stderr, "lbusctl: emit failed: %s\n", strerror(-e));
            // Round-trip to the daemon so the signal is routed before we disconnect.
            lbus_result r;
            if (e == 0 && lbus_call(c, LBUS_BUS_NAME, LBUS_BUS_PATH, "lumen.Peer", "Ping", NULL, timeout_ms, &r) == 0)
                lbus_result_free(&r);
            rc = e < 0 ? 1 : 0;
        }
    } else if (!strcmp(cmd, "introspect") && (nargs == 1 || nargs == 2)) {
        lbus_result r;
        rc = print_result(lbus_call(c, a[0], nargs == 2 ? a[1] : "/", "lumen.Introspectable", "Introspect", NULL,
                                    timeout_ms, &r), &r, true);
    } else if (!strcmp(cmd, "get") && nargs == 4) {
        lbus_result r;
        rc = print_result(lbus_call(c, a[0], a[1], "lumen.Properties", "Get", lbus_pack("ss", a[2], a[3]),
                                    timeout_ms, &r), &r, true);
    } else if (!strcmp(cmd, "set") && nargs == 5) {
        lbus_val *v = parse_args(1, a + 4);
        if (v) {
            lbus_val *value = lbus_val_dup(lbus_array_get(v, 0));
            lbus_val_free(v);
            lbus_result r;
            rc = print_result(lbus_call(c, a[0], a[1], "lumen.Properties", "Set",
                                        lbus_pack("ssv", a[2], a[3], value), timeout_ms, &r), &r, true);
        }
    } else if (!strcmp(cmd, "monitor") && nargs == 0) {
        rc = monitor(c);
    } else {
        fputs(USAGE, stderr);
    }
    free(iface);
    free(member);
    lbus_close(c);
    return rc;
}
