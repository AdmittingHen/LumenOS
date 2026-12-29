// SPDX-License-Identifier: MIT
// Integration test for the Lumen Bus: a real lbusd, services on threads, an activatable helper process.
// Usage: test_lbus_bus <path-to-lbusd> <path-to-lbus_test_service>
#define _GNU_SOURCE
#include "unit/check.h"

#include <lumen/lbus.h>
#include "../../shared/lib/liblbus/conn_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static char g_dir[256], g_addr[300];
static const char *g_lbusd, *g_helper;

/* ------------------------------------------------------------------------------------------ */
/* Daemon process                                                                              */
/* ------------------------------------------------------------------------------------------ */

static pid_t start_daemon(const char *mode, const char *addr, const char *services, const char *policy)
{
    int p[2];
    if (pipe(p) < 0)
        return -1;
    pid_t pid = fork();
    if (pid == 0) {
        close(p[0]);
        char fdbuf[16];
        snprintf(fdbuf, sizeof(fdbuf), "%d", p[1]);
        const char *argv[16] = { g_lbusd, mode, "--address", addr, "--services-dir", services, "--ready-fd", fdbuf };
        int n = 8;
        if (policy) {
            argv[n++] = "--policy-dir";
            argv[n++] = policy;
        }
        argv[n] = NULL;
        execv(g_lbusd, (char **)argv);
        _exit(127);
    }
    close(p[1]);
    char buf[8] = { 0 };
    ssize_t n = read(p[0], buf, sizeof(buf) - 1);
    close(p[0]);
    if (n <= 0 || strncmp(buf, "ready", 5) != 0) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return -1;
    }
    return pid;
}

static int stop_daemon(pid_t pid)
{
    kill(pid, SIGTERM);
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

/* ------------------------------------------------------------------------------------------ */
/* A test service running on its own thread                                                    */
/* ------------------------------------------------------------------------------------------ */

typedef struct service_state {
    lbus_conn *conn;
    atomic_int stop;
    atomic_int ready;
    uint64_t count;
    lbus_call_ctx *held;     /* a call we never answer (for timeout tests) */
    atomic_int drop_on_hang; /* close the connection when Hang is called */
} service_state;

static void m_echo(lbus_call_ctx *ctx, const lbus_val *args, void *ud)
{
    (void)ud;
    lbus_reply(ctx, lbus_pack("v", lbus_val_dup(lbus_array_get(args, 0))));
}

static void m_add(lbus_call_ctx *ctx, const lbus_val *args, void *ud)
{
    (void)ud;
    int64_t a, b;
    lbus_unpack(args, "ii", &a, &b);
    lbus_reply(ctx, lbus_pack("i", a + b));
}

static void m_fail(lbus_call_ctx *ctx, const lbus_val *args, void *ud)
{
    (void)args;
    (void)ud;
    lbus_reply_error(ctx, "lumen.Test.Error.Boom", "it broke (%d)", 42);
}

static void m_bad_return(lbus_call_ctx *ctx, const lbus_val *args, void *ud)
{
    (void)args;
    (void)ud;
    lbus_reply(ctx, lbus_pack("s", "declared to return an int")); // violates out_sig "i"
}

static void m_get_fd(lbus_call_ctx *ctx, const lbus_val *args, void *ud)
{
    (void)ud;
    const char *text = lbus_val_str(lbus_array_get(args, 0), "");
    int fd = memfd_create("lbus-test-fd", MFD_CLOEXEC);
    if (fd < 0 || write(fd, text, strlen(text)) != (ssize_t)strlen(text)) {
        lbus_reply_error(ctx, LBUS_ERR_FAILED, "memfd failed");
        return;
    }
    lbus_reply(ctx, lbus_pack("h", fd));
}

static void m_whoami(lbus_call_ctx *ctx, const lbus_val *args, void *ud)
{
    (void)args;
    (void)ud;
    const lbus_msg *m = lbus_ctx_msg(ctx);
    lbus_reply(ctx, lbus_pack("su", m->sender ? m->sender : "", m->uid));
}

static void m_hang(lbus_call_ctx *ctx, const lbus_val *args, void *ud)
{
    (void)args;
    service_state *s = ud;
    if (s->held)
        lbus_reply(s->held, NULL);
    s->held = ctx; // never answered (until the next Hang or shutdown)
    if (s->drop_on_hang)
        s->stop = 2; // the service loop closes its connection
}

static void m_tick(lbus_call_ctx *ctx, const lbus_val *args, void *ud)
{
    (void)ud;
    lbus_conn *c = lbus_ctx_conn(ctx);
    lbus_emit(c, NULL, "/test", "lumen.Test", "Ticked", lbus_pack("i", lbus_val_int(lbus_array_get(args, 0), 0)));
    lbus_reply(ctx, NULL);
}

static lbus_val *p_count_get(void *ud) { return lbus_uint(((service_state *)ud)->count); }
static int p_count_set(const lbus_val *v, void *ud)
{
    if (v->u > 1000)
        return -ERANGE;
    ((service_state *)ud)->count = v->u;
    return 0;
}
static lbus_val *p_name_get(void *ud) { (void)ud; return lbus_string("test service"); }

static const lbus_method_desc test_methods[] = {
    { "Echo", "v", "v", m_echo },
    { "Add", "ii", "i", m_add },
    { "Fail", "", "", m_fail },
    { "BadReturn", "", "i", m_bad_return },
    { "GetFd", "s", "h", m_get_fd },
    { "WhoAmI", "", "su", m_whoami },
    { "Hang", "", "", m_hang },
    { "Tick", "i", "", m_tick },
    { NULL, NULL, NULL, NULL },
};
static const lbus_signal_desc test_iface_signals[] = { { "Ticked", "i" }, { NULL, NULL } };
static const lbus_prop_desc test_props[] = {
    { "Count", "u", p_count_get, p_count_set },
    { "Name", "s", p_name_get, NULL },
    { NULL, NULL, NULL, NULL },
};
static const lbus_iface_desc test_iface = { "lumen.Test", test_methods, test_iface_signals, test_props };

static void *service_main(void *arg)
{
    service_state *s = arg;
    s->conn = lbus_open(g_addr);
    if (!s->conn || lbus_export(s->conn, "/test", &test_iface, s) < 0 ||
        lbus_request_name(s->conn, "lumen.Test", LBUS_NAME_ALLOW_REPLACEMENT) != LBUS_NAME_PRIMARY_OWNER) {
        s->ready = -1;
        return NULL;
    }
    s->ready = 1;
    while (!s->stop && lbus_dispatch(s->conn, 20) >= 0)
        ;
    if (s->held && s->stop != 2)
        lbus_reply(s->held, NULL);
    else if (s->held) {
        // drop the context without replying: the connection is going away
        lbus_msg_free(s->held->msg);
        free(s->held);
    }
    lbus_close(s->conn);
    s->conn = NULL;
    return NULL;
}

static pthread_t start_service(service_state *s)
{
    pthread_t t;
    memset(s, 0, sizeof(*s));
    pthread_create(&t, NULL, service_main, s);
    for (int i = 0; i < 500 && !s->ready; i++)
        usleep(10000);
    return t;
}

/* ------------------------------------------------------------------------------------------ */
/* Tests                                                                                        */
/* ------------------------------------------------------------------------------------------ */

static int call(lbus_conn *c, const char *member, lbus_val *args, lbus_result *r)
{
    return lbus_call(c, "lumen.Test", "/test", "lumen.Test", member, args, 3000, r);
}

static void test_basics(lbus_conn *c)
{
    CHECK(lbus_valid_unique_name(lbus_unique_name(c)));
    lbus_result r;
    CHECK_EQ(lbus_call(c, LBUS_BUS_NAME, LBUS_BUS_PATH, LBUS_BUS_IFACE, "ListNames", NULL, 2000, &r), 0);
    bool found_self = false, found_test = false;
    lbus_val *names = lbus_array_get(r.body, 0);
    for (uint32_t i = 0; names && i < names->arr.count; i++) {
        found_self |= strcmp(lbus_val_str(names->arr.items[i], ""), lbus_unique_name(c)) == 0;
        found_test |= strcmp(lbus_val_str(names->arr.items[i], ""), "lumen.Test") == 0;
    }
    CHECK(found_self && found_test);
    lbus_result_free(&r);

    CHECK_EQ(lbus_call(c, LBUS_BUS_NAME, LBUS_BUS_PATH, LBUS_BUS_IFACE, "GetConnectionCredentials",
                       lbus_pack("s", lbus_unique_name(c)), 2000, &r), 0);
    CHECK_EQ(lbus_val_uint(lbus_map_get(lbus_array_get(r.body, 0), "uid"), 999999), getuid());
    CHECK_EQ(lbus_val_uint(lbus_map_get(lbus_array_get(r.body, 0), "pid"), 0), getpid());
    lbus_result_free(&r);

    CHECK_EQ(lbus_call(c, LBUS_BUS_NAME, LBUS_BUS_PATH, LBUS_BUS_IFACE, "NoSuchMethod", NULL, 2000, &r), 0);
    CHECK_STR(r.error, LBUS_ERR_UNKNOWN_METHOD);
    lbus_result_free(&r);
}

static void test_calls(lbus_conn *c)
{
    lbus_result r;
    const char *text = "{\"list\": [1, 2u, -3.5, true, nil, \"\xc3\xa9\", bytes:00ff], \"nested\": {\"x\": [[], {}]}}";
    lbus_val *v;
    CHECK_EQ(lbus_val_from_text(text, &v, NULL), 0);
    lbus_val *expect = lbus_val_dup(v);
    CHECK_EQ(call(c, "Echo", lbus_pack("v", v), &r), 0);
    CHECK(r.error == NULL);
    CHECK(lbus_val_equal(lbus_array_get(r.body, 0), expect));
    lbus_val_free(expect);
    lbus_result_free(&r);

    CHECK_EQ(call(c, "Add", lbus_pack("ii", (int64_t)40, (int64_t)2), &r), 0);
    CHECK_EQ(lbus_val_int(lbus_array_get(r.body, 0), 0), 42);
    lbus_result_free(&r);

    CHECK_EQ(call(c, "Add", lbus_pack("is", (int64_t)1, "x"), &r), 0);
    CHECK_STR(r.error, LBUS_ERR_INVALID_ARGS);
    lbus_result_free(&r);

    CHECK_EQ(call(c, "Fail", NULL, &r), 0);
    CHECK_STR(r.error, "lumen.Test.Error.Boom");
    CHECK_STR(r.message, "it broke (42)");
    lbus_result_free(&r);

    CHECK_EQ(call(c, "BadReturn", NULL, &r), 0);
    CHECK_STR(r.error, LBUS_ERR_FAILED);
    lbus_result_free(&r);

    CHECK_EQ(call(c, "Nope", NULL, &r), 0);
    CHECK_STR(r.error, LBUS_ERR_UNKNOWN_METHOD);
    lbus_result_free(&r);

    CHECK_EQ(lbus_call(c, "lumen.Test", "/elsewhere", "lumen.Test", "Add", NULL, 2000, &r), 0);
    CHECK_STR(r.error, LBUS_ERR_UNKNOWN_OBJECT);
    lbus_result_free(&r);

    CHECK_EQ(lbus_call(c, "lumen.Test", "/test", "lumen.Other", "Add", NULL, 2000, &r), 0);
    CHECK_STR(r.error, LBUS_ERR_UNKNOWN_INTERFACE);
    lbus_result_free(&r);

    CHECK_EQ(lbus_call(c, "lumen.Test", "/anything", "lumen.Peer", "Ping", NULL, 2000, &r), 0);
    CHECK(r.error == NULL);
    lbus_result_free(&r);

    // The daemon stamps the real sender and uid; clients cannot forge them.
    CHECK_EQ(call(c, "WhoAmI", NULL, &r), 0);
    CHECK_STR(lbus_val_str(lbus_array_get(r.body, 0), ""), lbus_unique_name(c));
    CHECK_EQ(lbus_val_uint(lbus_array_get(r.body, 1), 0), getuid());
    lbus_result_free(&r);

    CHECK_EQ(lbus_call(c, "lumen.Missing", "/x", "lumen.Test", "Add", NULL, 2000, &r), 0);
    CHECK_STR(r.error, LBUS_ERR_SERVICE_UNKNOWN);
    lbus_result_free(&r);
}

static void test_fd(lbus_conn *c)
{
    lbus_result r;
    CHECK_EQ(call(c, "GetFd", lbus_pack("s", "bytes through a memfd"), &r), 0);
    lbus_val *fdv = lbus_array_get(r.body, 0);
    CHECK(fdv && fdv->type == LBUS_FD);
    if (fdv && fdv->type == LBUS_FD) {
        char buf[64] = { 0 };
        CHECK_EQ(pread(fdv->fd, buf, sizeof(buf) - 1, 0), 21);
        CHECK_STR(buf, "bytes through a memfd");
    }
    lbus_result_free(&r);
}

static void test_introspect_and_props(lbus_conn *c)
{
    lbus_result r;
    CHECK_EQ(lbus_call(c, "lumen.Test", "/test", "lumen.Introspectable", "Introspect", NULL, 2000, &r), 0);
    lbus_val *desc = lbus_map_get(lbus_array_get(r.body, 0), "lumen.Test");
    CHECK(desc != NULL);
    lbus_val *add = lbus_map_get(lbus_map_get(desc, "methods"), "Add");
    CHECK_STR(lbus_val_str(lbus_map_get(add, "in"), NULL), "ii");
    CHECK_STR(lbus_val_str(lbus_map_get(lbus_map_get(lbus_map_get(desc, "properties"), "Name"), "access"), NULL), "read");
    lbus_result_free(&r);

    CHECK_EQ(lbus_call(c, "lumen.Test", "/test", "lumen.Properties", "Get", lbus_pack("ss", "lumen.Test", "Name"), 2000, &r), 0);
    CHECK_STR(lbus_val_str(lbus_array_get(r.body, 0), NULL), "test service");
    lbus_result_free(&r);

    CHECK_EQ(lbus_call(c, "lumen.Test", "/test", "lumen.Properties", "Set",
                       lbus_pack("ssv", "lumen.Test", "Name", lbus_string("x")), 2000, &r), 0);
    CHECK_STR(r.error, LBUS_ERR_PROPERTY_READ_ONLY);
    lbus_result_free(&r);

    CHECK_EQ(lbus_call(c, "lumen.Test", "/test", "lumen.Properties", "Set",
                       lbus_pack("ssv", "lumen.Test", "Count", lbus_string("wrong type")), 2000, &r), 0);
    CHECK_STR(r.error, LBUS_ERR_INVALID_ARGS);
    lbus_result_free(&r);

    CHECK_EQ(lbus_call(c, "lumen.Test", "/test", "lumen.Properties", "Set",
                       lbus_pack("ssv", "lumen.Test", "Count", lbus_uint(5000)), 2000, &r), 0);
    CHECK_STR(r.error, LBUS_ERR_FAILED); // setter refused (-ERANGE)
    lbus_result_free(&r);
}

static int g_props_changed;
static uint64_t g_props_value;
static void on_props_changed(lbus_conn *c, const lbus_msg *m, void *ud)
{
    (void)c;
    (void)ud;
    g_props_changed++;
    g_props_value = lbus_val_uint(lbus_map_get(lbus_array_get(m->body, 1), "Count"), 0);
}

static int g_ticks, g_tick_value, g_foreign_ticks;
static void on_tick(lbus_conn *c, const lbus_msg *m, void *ud)
{
    (void)c;
    (void)ud;
    g_ticks++;
    g_tick_value = (int)lbus_val_int(lbus_array_get(m->body, 0), -1);
}
static void on_any_tick(lbus_conn *c, const lbus_msg *m, void *ud)
{
    (void)c;
    (void)ud;
    if (m->sender && strcmp(m->sender, (const char *)ud) == 0)
        g_foreign_ticks++;
}

static void pump_until(lbus_conn *c, int *counter, int want, int ms)
{
    for (int i = 0; i < ms / 20 && *counter < want; i++)
        lbus_dispatch(c, 20);
}

static void test_signals(lbus_conn *c)
{
    // Signals from the well-known name only (resolved to its current owner).
    int id = lbus_subscribe_signal(c, "lumen.Test", "/test", "lumen.Test", "Ticked", on_tick, NULL);
    CHECK(id > 0);
    lbus_result r;
    CHECK_EQ(call(c, "Tick", lbus_pack("i", (int64_t)7), &r), 0);
    lbus_result_free(&r);
    pump_until(c, &g_ticks, 1, 2000);
    CHECK_EQ(g_ticks, 1);
    CHECK_EQ(g_tick_value, 7);

    // Another connection emitting the same signal does not match the sender filter.
    lbus_conn *other = lbus_open(g_addr);
    CHECK(other != NULL);
    int any = lbus_subscribe_signal(c, NULL, "/test", "lumen.Test", "Ticked", on_any_tick, (void *)lbus_unique_name(other));
    CHECK(any > 0);
    CHECK_EQ(lbus_emit(other, NULL, "/test", "lumen.Test", "Ticked", lbus_pack("i", (int64_t)99)), 0);
    pump_until(c, &g_foreign_ticks, 1, 2000);
    CHECK_EQ(g_foreign_ticks, 1);   // seen by the catch-all subscription
    CHECK_EQ(g_ticks, 1);           // but not by the one filtered on lumen.Test
    lbus_close(other);

    CHECK_EQ(lbus_unsubscribe(c, id), 0);
    CHECK_EQ(lbus_unsubscribe(c, any), 0);
    CHECK_EQ(call(c, "Tick", lbus_pack("i", (int64_t)8), &r), 0);
    lbus_result_free(&r);
    for (int i = 0; i < 10; i++)
        lbus_dispatch(c, 20);
    CHECK_EQ(g_ticks, 1);

    // PropertiesChanged after a successful Set.
    int pid = lbus_subscribe_signal(c, "lumen.Test", "/test", "lumen.Properties", "PropertiesChanged", on_props_changed, NULL);
    CHECK_EQ(lbus_call(c, "lumen.Test", "/test", "lumen.Properties", "Set",
                       lbus_pack("ssv", "lumen.Test", "Count", lbus_uint(12)), 2000, &r), 0);
    CHECK(r.error == NULL);
    lbus_result_free(&r);
    pump_until(c, &g_props_changed, 1, 2000);
    CHECK_EQ(g_props_changed, 1);
    CHECK_EQ(g_props_value, 12u);
    lbus_unsubscribe(c, pid);
}

static int g_async_done;
static int64_t g_async_value;
static const char *g_async_error;
static void on_async(lbus_conn *c, const lbus_result *r, void *ud)
{
    (void)c;
    (void)ud;
    g_async_done++;
    g_async_error = r->error ? strdup(r->error) : NULL;
    g_async_value = lbus_val_int(lbus_array_get(r->body, 0), -1);
}

static void test_async_and_timeouts(lbus_conn *c)
{
    CHECK_EQ(lbus_call_async(c, "lumen.Test", "/test", "lumen.Test", "Add", lbus_pack("ii", (int64_t)2, (int64_t)3),
                             2000, on_async, NULL), 0);
    pump_until(c, &g_async_done, 1, 3000);
    CHECK_EQ(g_async_done, 1);
    CHECK(g_async_error == NULL);
    CHECK_EQ(g_async_value, 5);

    lbus_result r;
    CHECK_EQ(lbus_call(c, "lumen.Test", "/test", "lumen.Test", "Hang", NULL, 200, &r), -ETIMEDOUT);

    g_async_done = 0;
    CHECK_EQ(lbus_call_async(c, "lumen.Test", "/test", "lumen.Test", "Hang", NULL, 200, on_async, NULL), 0);
    pump_until(c, &g_async_done, 1, 3000);
    CHECK_EQ(g_async_done, 1);
    CHECK_STR(g_async_error, LBUS_ERR_NO_REPLY);
    free((void *)g_async_error);
}

static int g_owner_changes;
static char g_last_owner[64];
static void on_owner_changed(lbus_conn *c, const lbus_msg *m, void *ud)
{
    (void)c;
    (void)ud;
    if (strcmp(lbus_msg_body_str(m, 0) ? lbus_msg_body_str(m, 0) : "", "lumen.Test") == 0) {
        g_owner_changes++;
        snprintf(g_last_owner, sizeof(g_last_owner), "%s", lbus_msg_body_str(m, 2));
    }
}

static void test_name_queue(lbus_conn *c, service_state *svc)
{
    lbus_val *rule = lbus_map();
    lbus_map_set(rule, "sender", lbus_string(LBUS_BUS_NAME));
    lbus_map_set(rule, "member", lbus_string("NameOwnerChanged"));
    lbus_map_set(rule, "arg0", lbus_string("lumen.Test"));
    CHECK(lbus_subscribe(c, rule, on_owner_changed, NULL) > 0);

    lbus_conn *b = lbus_open(g_addr);
    CHECK(b != NULL);
    CHECK_EQ(lbus_request_name(b, "lumen.Test", LBUS_NAME_DO_NOT_QUEUE), LBUS_NAME_EXISTS);
    CHECK_EQ(lbus_request_name(b, "lumen.Test", 0), LBUS_NAME_IN_QUEUE);
    CHECK_EQ(lbus_request_name(b, "lumen.Bus.Mine", 0), -EINVAL);   // reserved
    CHECK_EQ(lbus_request_name(b, "notvalid", 0), -EINVAL);

    // Take over: the service allowed replacement.
    lbus_conn *d = lbus_open(g_addr);
    CHECK_EQ(lbus_request_name(d, "lumen.Test", LBUS_NAME_REPLACE_EXISTING | LBUS_NAME_DO_NOT_QUEUE), LBUS_NAME_PRIMARY_OWNER);
    pump_until(c, &g_owner_changes, 1, 2000);
    CHECK_EQ(g_owner_changes, 1);
    CHECK_STR(g_last_owner, lbus_unique_name(d));

    // When d goes away, the queue promotes the replaced service (it queued itself back), then b.
    lbus_close(d);
    pump_until(c, &g_owner_changes, 2, 2000);
    CHECK_EQ(g_owner_changes, 2);
    CHECK_STR(g_last_owner, lbus_unique_name(svc->conn));

    // The service connection drops while a call is pending: the caller gets NoReply right away.
    svc->drop_on_hang = 1;
    lbus_result r;
    uint64_t t0 = lbus_now_ms();
    CHECK_EQ(lbus_call(c, "lumen.Test", "/test", "lumen.Test", "Hang", NULL, 5000, &r), 0);
    CHECK_STR(r.error, LBUS_ERR_NO_REPLY);
    CHECK(lbus_now_ms() - t0 < 4000);
    lbus_result_free(&r);
    pump_until(c, &g_owner_changes, 3, 2000);
    CHECK_STR(g_last_owner, lbus_unique_name(b)); // b was next in the queue
    lbus_close(b);
}

static int g_forged;
static void count_raw(lbus_conn *c, const lbus_msg *m, void *ud)
{
    (void)c;
    (void)ud;
    if (m->type == LBUS_MSG_REPLY && m->reply_serial == 4242)
        g_forged++;
}

static void test_forged_reply(void)
{
    lbus_conn *victim = lbus_open(g_addr), *attacker = lbus_open(g_addr);
    CHECK(victim && attacker);
    lbus_set_raw_handler(victim, count_raw, NULL);
    lbus_msg *m = lbus_msg_new(LBUS_MSG_REPLY);
    m->reply_serial = 4242;
    lbus_msg_set(&m->dest, lbus_unique_name(victim));
    lbus_msg_set(&m->sender, "lumen.Bus"); // also tries to forge the sender
    CHECK_EQ(lbus_conn_send(attacker, m), 0);
    lbus_msg_free(m);
    lbus_result r; // round trip so the daemon has processed the forged message
    CHECK_EQ(lbus_call(attacker, LBUS_BUS_NAME, LBUS_BUS_PATH, "lumen.Peer", "Ping", NULL, 2000, &r), 0);
    lbus_result_free(&r);
    for (int i = 0; i < 10; i++)
        lbus_dispatch(victim, 20);
    CHECK_EQ(g_forged, 0);
    lbus_close(victim);
    lbus_close(attacker);
}

static void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static void test_activation(lbus_conn *c)
{
    lbus_result r;
    CHECK_EQ(lbus_call(c, "lumen.Activated", "/", "lumen.Activated", "Hello", lbus_pack("s", "world"), 10000, &r), 0);
    CHECK(r.error == NULL);
    CHECK_STR(lbus_val_str(lbus_array_get(r.body, 0), NULL), "hello, world");
    lbus_result_free(&r);

    CHECK_EQ(lbus_call(c, LBUS_BUS_NAME, LBUS_BUS_PATH, LBUS_BUS_IFACE, "StartServiceByName",
                       lbus_pack("s", "lumen.Activated"), 2000, &r), 0);
    CHECK_EQ(lbus_val_uint(lbus_array_get(r.body, 0), 0), 2u); // already running
    lbus_result_free(&r);
    CHECK_EQ(lbus_call(c, "lumen.Activated", "/", "lumen.Activated", "Quit", NULL, 2000, &r), 0);
    lbus_result_free(&r);

    // Start explicitly by name (a second instance, under another name).
    CHECK_EQ(lbus_call(c, LBUS_BUS_NAME, LBUS_BUS_PATH, LBUS_BUS_IFACE, "StartServiceByName",
                       lbus_pack("s", "lumen.Activated2"), 10000, &r), 0);
    CHECK(r.error == NULL);
    CHECK_EQ(lbus_val_uint(lbus_array_get(r.body, 0), 0), 1u);
    lbus_result_free(&r);
    CHECK_EQ(lbus_call(c, "lumen.Activated2", "/", "lumen.Activated", "Quit", NULL, 2000, &r), 0);
    lbus_result_free(&r);

    // A service whose program exits without taking its name fails cleanly.
    CHECK_EQ(lbus_call(c, "lumen.Broken", "/", "lumen.Activated", "Hello", lbus_pack("s", "x"), 10000, &r), 0);
    CHECK_STR(r.error, LBUS_ERR_ACTIVATION_FAILED);
    lbus_result_free(&r);

    CHECK_EQ(lbus_call(c, LBUS_BUS_NAME, LBUS_BUS_PATH, LBUS_BUS_IFACE, "ListActivatableNames", NULL, 2000, &r), 0);
    CHECK_EQ(lbus_array_get(r.body, 0)->arr.count, 3u);
    lbus_result_free(&r);
}

static int raw_connect(void)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    strcpy(sa.sun_path, g_addr);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* The daemon must survive hostile or broken clients and keep serving everyone else. */
static void test_garbage_clients(lbus_conn *c)
{
    srand(777);
    for (int round = 0; round < 50; round++) {
        int fd = raw_connect();
        CHECK(fd >= 0);
        uint8_t junk[512];
        size_t n = (size_t)(1 + rand() % (int)sizeof(junk));
        for (size_t i = 0; i < n; i++)
            junk[i] = (uint8_t)rand();
        if (round % 3 == 0)
            memcpy(junk, "LBS1", 4); // valid magic, garbage after
        ssize_t w = write(fd, junk, n);
        (void)w;
        close(fd);
    }
    // A header that announces 16 MiB and then stalls, and one that claims too many fds.
    uint8_t hdr[LBUS_HEADER_SIZE] = { 'L', 'B', 'S', '1', LBUS_MSG_CALL, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
                                      0, 0, 0, 1, 0, 0, 0, 0 };
    int stall = raw_connect();
    CHECK_EQ(write(stall, hdr, sizeof(hdr)), (ssize_t)sizeof(hdr));
    uint8_t hdr2[LBUS_HEADER_SIZE];
    memcpy(hdr2, hdr, sizeof(hdr2));
    hdr2[6] = 200; // fd count above the limit
    int badfds = raw_connect();
    CHECK_EQ(write(badfds, hdr2, sizeof(hdr2)), (ssize_t)sizeof(hdr2));

    // A well-formed message that is not Hello as the first message gets the connection closed.
    lbus_msg *m = lbus_msg_new(LBUS_MSG_CALL);
    m->serial = 1;
    lbus_msg_set(&m->path, "/x");
    lbus_msg_set(&m->member, "NotHello");
    lbus_buf b = { 0 };
    int fds[LBUS_MAX_FDS], nfds = 0;
    CHECK_EQ(lbus_msg_encode(m, &b, fds, &nfds), 0);
    int early = raw_connect();
    CHECK_EQ(write(early, b.data, b.len), (ssize_t)b.len);
    char tmp[16];
    struct timeval tv = { 2, 0 };
    setsockopt(early, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    CHECK_EQ(read(early, tmp, sizeof(tmp)), 0); // EOF: the daemon hung up
    close(early);
    lbus_buf_free(&b);
    lbus_msg_free(m);

    // Everyone else is unaffected.
    lbus_result r;
    CHECK_EQ(call(c, "Add", lbus_pack("ii", (int64_t)1, (int64_t)1), &r), 0);
    CHECK_EQ(lbus_val_int(lbus_array_get(r.body, 0), 0), 2);
    lbus_result_free(&r);
    lbus_conn *fresh = lbus_open(g_addr);
    CHECK(fresh != NULL);
    lbus_close(fresh);
    close(stall);
    close(badfds);
}

static void test_system_policy(void)
{
    char sys_addr[320], policy_dir[300], services_dir[300];
    snprintf(sys_addr, sizeof(sys_addr), "%s/system.bus", g_dir);
    snprintf(policy_dir, sizeof(policy_dir), "%s/policy", g_dir);
    snprintf(services_dir, sizeof(services_dir), "%s/none", g_dir);
    mkdir(policy_dir, 0755);
    char rule[256];
    snprintf(rule, sizeof(rule), "[Own lumen.Allowed]\nUsers = %u\n", (unsigned)getuid());
    char path[400];
    snprintf(path, sizeof(path), "%s/test.conf", policy_dir);
    write_file(path, rule);
    pid_t pid = start_daemon("--system", sys_addr, services_dir, policy_dir);
    CHECK(pid > 0);
    lbus_conn *c = lbus_open(sys_addr);
    CHECK(c != NULL);
    if (c) {
        CHECK_EQ(lbus_request_name(c, "lumen.Allowed", 0), LBUS_NAME_PRIMARY_OWNER);
        int rc = lbus_request_name(c, "lumen.NotAllowed", 0);
        if (getuid() == 0)
            CHECK_EQ(rc, LBUS_NAME_PRIMARY_OWNER); // root may own anything
        else
            CHECK_EQ(rc, -EACCES);
        lbus_close(c);
    }
    if (pid > 0)
        CHECK_EQ(stop_daemon(pid), 0);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s LBUSD TEST_SERVICE\n", argv[0]);
        return 2;
    }
    static char lbusd_abs[4096], helper_abs[4096];
    if (!realpath(argv[1], lbusd_abs) || !realpath(argv[2], helper_abs)) {
        fprintf(stderr, "cannot resolve %s / %s\n", argv[1], argv[2]);
        return 2;
    }
    g_lbusd = lbusd_abs;
    g_helper = helper_abs;
    signal(SIGPIPE, SIG_IGN);
    snprintf(g_dir, sizeof(g_dir), "/tmp/lbus-test-XXXXXX");
    if (!mkdtemp(g_dir))
        return 1;
    snprintf(g_addr, sizeof(g_addr), "%s/session.bus", g_dir);
    char services[300], path[400], text[600];
    snprintf(services, sizeof(services), "%s/services", g_dir);
    mkdir(services, 0755);
    snprintf(path, sizeof(path), "%s/activated.service", services);
    snprintf(text, sizeof(text), "[Service]\nName = lumen.Activated\nExec = %s lumen.Activated\n", g_helper);
    write_file(path, text);
    snprintf(path, sizeof(path), "%s/activated2.service", services);
    snprintf(text, sizeof(text), "[Service]\nName = lumen.Activated2\nExec = %s lumen.Activated2\n", g_helper);
    write_file(path, text);
    snprintf(path, sizeof(path), "%s/broken.service", services);
    snprintf(text, sizeof(text), "[Service]\nName = lumen.Broken\nExec = %s\n", g_helper); // no name arg: exits 2
    write_file(path, text);
    snprintf(path, sizeof(path), "%s/bad.service", services);
    write_file(path, "[Service]\nName = not-valid\nExec = relative/path\n");

    pid_t daemon = start_daemon("--session", g_addr, services, NULL);
    if (daemon < 0) {
        fprintf(stderr, "could not start %s\n", g_lbusd);
        return 1;
    }
    service_state svc;
    pthread_t thread = start_service(&svc);
    CHECK_EQ(svc.ready, 1);
    lbus_conn *c = lbus_open(g_addr);
    CHECK(c != NULL);
    if (c && svc.ready == 1) {
        RUN_ARG(test_basics, c);
        RUN_ARG(test_calls, c);
        RUN_ARG(test_fd, c);
        RUN_ARG(test_introspect_and_props, c);
        RUN_ARG(test_signals, c);
        RUN_ARG(test_async_and_timeouts, c);
        RUN(test_forged_reply);
        RUN_ARG(test_garbage_clients, c);
        RUN_ARG(test_activation, c);
        check_current = "test_name_queue";
        test_name_queue(c, &svc);
    }
    svc.stop = 1;
    pthread_join(thread, NULL);
    lbus_close(c);
    CHECK_EQ(stop_daemon(daemon), 0);
    RUN(test_system_policy);

    char cmd[400];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
    if (system(cmd) != 0)
        fprintf(stderr, "warning: could not remove %s\n", g_dir);
    return check_report("integration.lbus_bus");
}
