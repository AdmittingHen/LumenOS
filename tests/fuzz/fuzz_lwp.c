// SPDX-License-Identifier: MIT
// libFuzzer target: LWP decoding through a connection's framing (many messages per input).
#define _GNU_SOURCE
#include <lumen/lwp.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    lwp_msg m;
    if (lwp_decode(data, size, -1, &m) == 0) {
        lwp_buf b = { 0 };
        if (lwp_encode(&m, &b) != 0 && m.fd >= 0)
            abort();
        lwp_buf_free(&b);
    }
    lwp_msg_free(&m);

    int sv[2];
    if (size > 60000 || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0)
        return 0;
    if (write(sv[0], data, size) != (ssize_t)size) {
        close(sv[0]);
        close(sv[1]);
        return 0;
    }
    close(sv[0]);
    lwp_conn *c = lwp_conn_new(sv[1]);
    while (lwp_conn_read(c) == 0) {
        int rc;
        while ((rc = lwp_conn_next(c, &m)) == 1)
            lwp_msg_free(&m);
        if (rc < 0)
            break;
    }
    lwp_conn_free(c);
    return 0;
}
