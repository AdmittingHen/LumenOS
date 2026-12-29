// SPDX-License-Identifier: MIT
// libFuzzer target: the bus message and value decoders must reject or accept any input safely, and
// anything accepted must re-encode.
#include <lumen/lbus.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    lbus_msg *m = NULL;
    if (lbus_msg_decode(data, size, NULL, 0, &m) == 0) {
        lbus_msg_validate(m);
        lbus_buf b = { 0 };
        int fds[LBUS_MAX_FDS], nfds = 0;
        if (lbus_msg_encode(m, &b, fds, &nfds) != 0)
            abort();
        lbus_buf_free(&b);
        lbus_msg_free(m);
    }
    lbus_val *v = NULL;
    size_t used = 0;
    if (lbus_decode(data, size, &used, NULL, 0, NULL, &v) == 0) {
        char *t = lbus_val_to_text(v);
        free(t);
        lbus_val_free(v);
    }
    return 0;
}
