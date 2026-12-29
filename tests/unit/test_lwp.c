// SPDX-License-Identifier: MIT
// Unit tests for liblwp: codec round trips for every opcode, strict decoding, connections with fd
// passing and back-pressure, and sealed shared-memory buffers.
#define _GNU_SOURCE
#include "unit/check.h"
#include <lumen/lwp.h>

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

static const uint16_t ALL_OPS[] = {
    LWP_HELLO, LWP_CREATE_WINDOW, LWP_DESTROY_WINDOW, LWP_SET_TITLE, LWP_SET_SIZE_LIMITS, LWP_CREATE_BUFFER,
    LWP_DESTROY_BUFFER, LWP_COMMIT, LWP_ACK_CONFIGURE, LWP_REQUEST, LWP_SET_CURSOR, LWP_PONG, LWP_SET_APP_STATE,
    LWP_WELCOME, LWP_CONFIGURE, LWP_CLOSE_REQUEST, LWP_BUFFER_RELEASE, LWP_FRAME_DONE, LWP_POINTER_ENTER,
    LWP_POINTER_LEAVE, LWP_POINTER_MOTION, LWP_POINTER_BUTTON, LWP_POINTER_AXIS, LWP_KEY, LWP_FOCUS, LWP_PING,
    LWP_ERROR, LWP_TOUCH,
};

static void fill_random(lwp_msg *m, uint16_t op)
{
    lwp_msg_init(m, op);
    const char *schema = lwp_schema(op);
    int n = 0;
    for (const char *p = schema; *p; p++) {
        switch (*p) {
        case 'u': m->num[n++] = (uint32_t)rand() * 7u; break;
        case 'i': m->num[n++] = (uint32_t)(int32_t)(rand() - RAND_MAX / 2); break;
        case 's': m->str = strdup("caf\xc3\xa9 window \xe2\x9c\x93"); break;
        case 'r':
            m->nrects = 3;
            m->rects = calloc(3, sizeof(lwp_rect));
            for (int i = 0; i < 3; i++)
                m->rects[i] = (lwp_rect){ i, -i, 100 + i, 50 };
            break;
        case 'h': m->fd = memfd_create("t", MFD_CLOEXEC); break;
        }
    }
}

static void test_roundtrip_all(void)
{
    srand(1);
    for (size_t k = 0; k < sizeof(ALL_OPS) / sizeof(ALL_OPS[0]); k++) {
        lwp_msg m, d;
        fill_random(&m, ALL_OPS[k]);
        lwp_buf b = { 0 };
        CHECK_MSG(lwp_encode(&m, &b) == 0, "encode %s", lwp_op_name(ALL_OPS[k]));
        int fd = m.fd >= 0 ? dup(m.fd) : -1;
        CHECK_MSG(lwp_decode(b.data, b.len, fd, &d) == 0, "decode %s", lwp_op_name(ALL_OPS[k]));
        CHECK_EQ(d.op, m.op);
        CHECK(memcmp(d.num, m.num, sizeof(m.num)) == 0);
        if (m.str)
            CHECK_STR(d.str, m.str);
        CHECK_EQ(d.nrects, m.nrects);
        if (m.nrects)
            CHECK(memcmp(d.rects, m.rects, m.nrects * sizeof(lwp_rect)) == 0);
        CHECK_EQ(d.fd >= 0, m.fd >= 0);
        lwp_msg_free(&d);
        lwp_msg_free(&m);
        lwp_buf_free(&b);
    }
}

static void test_build(void)
{
    lwp_msg m;
    lwp_rect r[2] = { { 1, 2, 3, 4 }, { 5, 6, 7, 8 } };
    CHECK_EQ(lwp_msg_build(&m, LWP_COMMIT, 7u, 9u, r, 2u), 0);
    CHECK_EQ(m.num[0], 7u);
    CHECK_EQ(m.num[1], 9u);
    CHECK_EQ(m.nrects, 2u);
    CHECK_EQ(m.rects[1].w, 7);
    lwp_msg_free(&m);
    CHECK_EQ(lwp_msg_build(&m, LWP_POINTER_MOTION, 1u, 2u, (int32_t)-256, (int32_t)512), 0);
    CHECK_EQ((int32_t)m.num[2], -256);
    CHECK_EQ(lwp_fixed_to_int((int32_t)m.num[2]), -1);
    CHECK_EQ(lwp_fixed_to_int(lwp_fixed_from_int(37)), 37);
    CHECK_EQ(lwp_fixed_to_int(-1), -1); // rounds toward minus infinity
    lwp_msg_free(&m);
    CHECK_EQ(lwp_msg_build(&m, 999u), -EINVAL);
    char big[LWP_MAX_STRING + 2];
    memset(big, 'a', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    CHECK_EQ(lwp_msg_build(&m, LWP_SET_TITLE, 1u, big), -E2BIG);
}

static int decode_raw(const uint8_t *p, size_t n, int fd)
{
    lwp_msg m;
    int rc = lwp_decode(p, n, fd, &m);
    lwp_msg_free(&m);
    return rc;
}

static void test_invalid(void)
{
    lwp_msg m;
    lwp_buf b = { 0 };
    CHECK_EQ(lwp_msg_build(&m, LWP_SET_TITLE, 3u, "hi"), 0);
    CHECK_EQ(lwp_encode(&m, &b), 0);
    lwp_msg_free(&m);
    CHECK_EQ(decode_raw(b.data, b.len, -1), 0);
    CHECK_EQ(decode_raw(b.data, b.len - 1, -1), -EPROTO);            // truncated
    CHECK_EQ(decode_raw(b.data, b.len, memfd_create("x", MFD_CLOEXEC)), -EPROTO); // unexpected fd
    uint8_t copy[64];
    memcpy(copy, b.data, b.len);
    copy[0] = 0xEE;                                                   // unknown opcode
    CHECK_EQ(decode_raw(copy, b.len, -1), -EPROTO);
    memcpy(copy, b.data, b.len);
    copy[3] = 1;                                                      // reserved byte
    CHECK_EQ(decode_raw(copy, b.len, -1), -EPROTO);
    memcpy(copy, b.data, b.len);
    copy[12] = 0xFF;                                                  // invalid UTF-8 in the title
    CHECK_EQ(decode_raw(copy, b.len, -1), -EPROTO);
    memcpy(copy, b.data, b.len);
    copy[4] += 4;                                                     // payload longer than the fields
    uint8_t padded[64] = { 0 };
    memcpy(padded, copy, b.len);
    CHECK_EQ(decode_raw(padded, b.len + 4, -1), -EPROTO);
    lwp_buf_free(&b);

    // CREATE_BUFFER without its fd, and a header claiming an fd for an op that has none.
    CHECK_EQ(lwp_msg_build(&m, LWP_CREATE_BUFFER, 1u, 2u, 2u, 8u, 1u, memfd_create("x", MFD_CLOEXEC)), 0);
    CHECK_EQ(lwp_encode(&m, &b), 0);
    CHECK_EQ(decode_raw(b.data, b.len, -1), -EPROTO);
    lwp_msg_free(&m);
    lwp_buf_free(&b);
    uint8_t hdr[LWP_HEADER_SIZE] = { LWP_PING, 0, 1, 0, 4, 0, 0, 0 };
    uint16_t op;
    uint32_t len;
    int nfds;
    CHECK_EQ(lwp_peek_header(hdr, &op, &len, &nfds), -EPROTO);
    uint8_t huge[LWP_HEADER_SIZE] = { LWP_PING, 0, 0, 0, 0, 0, 0x10, 0 };
    CHECK_EQ(lwp_peek_header(huge, &op, &len, &nfds), -EPROTO);

    // Encoder refuses a message whose schema needs an fd that is missing.
    lwp_msg_init(&m, LWP_CREATE_BUFFER);
    CHECK_EQ(lwp_encode(&m, &b), -EBADF);
    CHECK_EQ(b.len, 0u);
    lwp_buf_free(&b);
}

static void test_mutations(void)
{
    lwp_msg m;
    lwp_rect r[4] = { { 0, 0, 10, 10 }, { 5, 5, 1, 1 }, { 0, 0, 1, 1 }, { 9, 9, 9, 9 } };
    lwp_buf b = { 0 };
    CHECK_EQ(lwp_msg_build(&m, LWP_COMMIT, 1u, 2u, r, 4u), 0);
    CHECK_EQ(lwp_encode(&m, &b), 0);
    lwp_msg_free(&m);
    lwp_buf_free(&b);
    CHECK_EQ(lwp_msg_build(&m, LWP_KEY, 1u, 2u, 30u, 97u, 0u, 1u, "a"), 0);
    CHECK_EQ(lwp_encode(&m, &b), 0);
    lwp_msg_free(&m);
    uint8_t *copy = malloc(b.len);
    srand(99);
    int ok = 0;
    for (int i = 0; i < 20000; i++) {
        memcpy(copy, b.data, b.len);
        copy[rand() % b.len] = (uint8_t)rand();
        lwp_msg d;
        if (lwp_decode(copy, b.len, -1, &d) == 0) {
            ok++;
            lwp_buf again = { 0 };
            CHECK_EQ(lwp_encode(&d, &again), 0);
            lwp_buf_free(&again);
        }
        lwp_msg_free(&d);
    }
    CHECK(ok > 0);
    free(copy);
    lwp_buf_free(&b);
}

static void test_shm(void)
{
    int fd = lwp_shm_create(4096);
    CHECK(fd >= 0);
    CHECK_EQ(lwp_shm_check(fd, 4096), 0);
    CHECK_EQ(lwp_shm_check(fd, 8192), -EINVAL);
    CHECK(ftruncate(fd, 100) < 0);           // sealed: cannot shrink
    uint32_t *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(p != MAP_FAILED);
    if (p != MAP_FAILED) {
        p[1023] = 0xFF00FF00u;
        munmap(p, 4096);
    }
    close(fd);
    int unsealed = memfd_create("plain", MFD_CLOEXEC);
    CHECK_EQ(ftruncate(unsealed, 4096), 0);
    CHECK_EQ(lwp_shm_check(unsealed, 4096), -EPERM); // not sealed against shrinking
    close(unsealed);
    int pfd[2];
    CHECK_EQ(pipe(pfd), 0);
    CHECK_EQ(lwp_shm_check(pfd[0], 1), -EINVAL);
    close(pfd[0]);
    close(pfd[1]);
    CHECK_EQ(lwp_shm_create(0), -EINVAL);
}

static void test_connection(void)
{
    int sv[2];
    CHECK_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv), 0);
    lwp_conn *a = lwp_conn_new(sv[0]), *b = lwp_conn_new(sv[1]);
    uint32_t uid;
    CHECK_EQ(lwp_conn_peer(a, &uid, NULL), 0);
    CHECK_EQ(uid, getuid());

    // Enough messages to overflow the socket buffer: sends must queue, not block or fail.
    const int N = 3000;
    int sent_buffers = 0;
    for (int i = 0; i < N; i++) {
        lwp_msg m;
        if (i % 100 == 0) {
            int fd = lwp_shm_create(4096);
            CHECK_EQ(lwp_msg_build(&m, LWP_CREATE_BUFFER, (uint32_t)i, 32u, 32u, 128u, LWP_FORMAT_ARGB8888, fd), 0);
            sent_buffers++;
        } else {
            char title[64];
            snprintf(title, sizeof(title), "message %d with some padding to fill buffers quickly....", i);
            CHECK_EQ(lwp_msg_build(&m, LWP_SET_TITLE, (uint32_t)i, title), 0);
        }
        CHECK_EQ(lwp_conn_send(a, &m), 0);
        lwp_msg_free(&m);
    }
    CHECK(lwp_conn_wants_write(a));
    int got = 0, got_buffers = 0, expect_seq = 0;
    for (int spin = 0; spin < 100000 && got < N; spin++) {
        lwp_conn_flush(a);
        lwp_conn_read(b);
        lwp_msg m;
        int rc;
        while ((rc = lwp_conn_next(b, &m)) == 1) {
            CHECK_EQ(m.num[0], (uint32_t)expect_seq);
            expect_seq++;
            if (m.op == LWP_CREATE_BUFFER) {
                got_buffers++;
                CHECK_EQ(lwp_shm_check(m.fd, 4096), 0);
            }
            got++;
            lwp_msg_free(&m);
        }
        CHECK(rc == 0);
    }
    CHECK_EQ(got, N);
    CHECK_EQ(got_buffers, sent_buffers);
    CHECK(!lwp_conn_wants_write(a));
    lwp_conn_free(a);
    CHECK_EQ(lwp_conn_read(b), -ECONNRESET);
    lwp_conn_free(b);
}

int main(void)
{
    RUN(test_roundtrip_all);
    RUN(test_build);
    RUN(test_invalid);
    RUN(test_mutations);
    RUN(test_shm);
    RUN(test_connection);
    return check_report("unit.lwp");
}
