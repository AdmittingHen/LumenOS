// SPDX-License-Identifier: MIT
// Helper for test_lbus_bus: an activatable service. Connects through LUMEN_BUS_ADDRESS, takes the
// name given in argv[1], answers lumen.Activated.Hello(s) -> s ("hello, <arg>") and exits on Quit().
#include <lumen/lbus.h>
#include <stdio.h>
#include <stdlib.h>

static int quit;

static void hello(lbus_call_ctx *ctx, const lbus_val *args, void *ud)
{
    (void)ud;
    char buf[256];
    snprintf(buf, sizeof(buf), "hello, %s", lbus_val_str(lbus_array_get(args, 0), "?"));
    lbus_reply(ctx, lbus_pack("s", buf));
}

static void do_quit(lbus_call_ctx *ctx, const lbus_val *args, void *ud)
{
    (void)args;
    (void)ud;
    quit = 1;
    lbus_reply(ctx, NULL);
}

static const lbus_method_desc methods[] = {
    { "Hello", "s", "s", hello },
    { "Quit", "", "", do_quit },
    { NULL, NULL, NULL, NULL },
};
static const lbus_iface_desc iface = { "lumen.Activated", methods, NULL, NULL };

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    lbus_conn *c = lbus_open_starter();
    if (!c)
        return 3;
    if (lbus_export(c, "/", &iface, NULL) < 0 || lbus_request_name(c, argv[1], 0) != LBUS_NAME_PRIMARY_OWNER)
        return 4;
    while (!quit && lbus_dispatch(c, 1000) >= 0)
        ;
    lbus_close(c);
    return 0;
}
