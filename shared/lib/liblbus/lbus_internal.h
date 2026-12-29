/* SPDX-License-Identifier: MIT
 * liblbus private helpers shared by the library and lbusd. */
#ifndef LUMEN_LBUS_INTERNAL_H
#define LUMEN_LBUS_INTERNAL_H
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <lumen/lbus.h>
#include <fcntl.h>
#include <sys/types.h>

int lbus_buf_reserve(lbus_buf *b, size_t extra);
int lbus_buf_append(lbus_buf *b, const void *p, size_t n);
bool lbus_utf8_valid(const uint8_t *s, size_t n);

static inline int fcntl_dupfd_cloexec(int fd) { return fcntl(fd, F_DUPFD_CLOEXEC, 3); }

/* Socket I/O with fd passing. send_all blocks (polling for POLLOUT) until the whole buffer is sent;
 * fds go with the first chunk. recv_some returns bytes read (0 = EOF) and appends received fds. */
int lbus_sock_send_all(int sock, const uint8_t *data, size_t len, const int *fds, int nfds);
ssize_t lbus_sock_recv(int sock, uint8_t *buf, size_t cap, int *fds, int *nfds, int fds_cap);

/* Framing: an input buffer accumulating bytes and fds until a whole message is available. */
typedef struct lbus_inbuf {
    lbus_buf data;
    int fds[LBUS_MAX_FDS * 4];
    int nfds;
} lbus_inbuf;
/* Read from sock into in. 0 on progress, -EAGAIN when nothing to read, -ECONNRESET on EOF. */
int lbus_inbuf_fill(lbus_inbuf *in, int sock);
/* Extract one complete message: 1 = got one, 0 = need more, -EBADMSG = protocol violation. */
int lbus_inbuf_take(lbus_inbuf *in, lbus_msg **out);
void lbus_inbuf_free(lbus_inbuf *in);

uint64_t lbus_now_ms(void);
#endif
