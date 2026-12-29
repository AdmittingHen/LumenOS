// SPDX-License-Identifier: MIT
// Unit tests for liblbus values, binary codec, text form, messages, names and fd passing.
#define _GNU_SOURCE
#include "unit/check.h"

#include <lumen/lbus.h>
#include "../../shared/lib/liblbus/lbus_internal.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

static lbus_val *sample(void)
{
    lbus_val *m = lbus_map();
    lbus_map_set(m, "name", lbus_string("Lumen \xc3\xa9\xe2\x82\xac")); // UTF-8 é and €
    lbus_map_set(m, "neg", lbus_int(INT64_MIN));
    lbus_map_set(m, "big", lbus_uint(UINT64_MAX));
    lbus_map_set(m, "pi", lbus_double(3.141592653589793));
    lbus_map_set(m, "yes", lbus_bool(true));
    lbus_map_set(m, "none", lbus_nil());
    lbus_map_set(m, "raw", lbus_bytes("\x00\x01\xff", 3));
    lbus_val *a = lbus_array();
    lbus_array_append(a, lbus_string("quote\" back\\slash\nnewline\ttab"));
    lbus_array_append(a, lbus_array());
    lbus_array_append(a, lbus_map());
    lbus_array_append(a, lbus_int(-7));
    lbus_map_set(m, "list", a);
    return m;
}

static void test_roundtrip_binary(void)
{
    lbus_val *v = sample();
    lbus_buf b = { 0 };
    CHECK_EQ(lbus_encode(v, &b, NULL, NULL), 0);
    lbus_val *out = NULL;
    size_t used = 0;
    CHECK_EQ(lbus_decode(b.data, b.len, &used, NULL, 0, NULL, &out), 0);
    CHECK_EQ(used, b.len);
    CHECK(lbus_val_equal(v, out));
    lbus_val *dup = lbus_val_dup(out);
    CHECK(lbus_val_equal(dup, v));
    lbus_val_free(dup);
    lbus_val_free(out);
    lbus_val_free(v);
    lbus_buf_free(&b);
}

static void test_text(void)
{
    lbus_val *v = sample();
    char *t = lbus_val_to_text(v);
    CHECK(t != NULL);
    lbus_val *back = NULL;
    const char *err = NULL;
    CHECK_EQ(lbus_val_from_text(t, &back, &err), 0);
    CHECK(lbus_val_equal(v, back));
    free(t);
    lbus_val_free(back);
    lbus_val_free(v);

    struct { const char *in, *out; } cases[] = {
        { "42", "42" }, { "42u", "42u" }, { "-3", "-3" }, { "1.5", "1.5" }, { "2.0", "2.0" },
        { "true", "true" }, { " nil ", "nil" }, { "\"a\\u00e9\"", "\"a\xc3\xa9\"" },
        { "bytes:00ff", "bytes:00ff" }, { "[1, \"x\", [ ]]", "[1, \"x\", []]" },
        { "{\"k\": {\"n\": 1u}}", "{\"k\": {\"n\": 1u}}" }, { "1e3", "1000.0" }, { "-inf", "-inf" }, { "+inf", "inf" }, { "inf", "inf" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        lbus_val *p = NULL;
        int rc = lbus_val_from_text(cases[i].in, &p, &err);
        CHECK_MSG(rc == 0, "parse '%s' failed (%d)", cases[i].in, rc);
        if (rc == 0) {
            char *s = lbus_val_to_text(p);
            CHECK_STR(s, cases[i].out);
            free(s);
        }
        lbus_val_free(p);
    }
    const char *bad[] = { "", "[1,", "{\"a\" 1}", "{\"a\":1,\"a\":2}", "\"unterminated", "bytes:0", "fd:3",
                          "1 2", "\"\\u0000\"", "\"\\ud800\"", "-5u", "99999999999999999999", "tru", "{1: 2}" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        lbus_val *p = NULL;
        CHECK_MSG(lbus_val_from_text(bad[i], &p, &err) < 0, "'%s' should not parse", bad[i]);
        CHECK(p == NULL);
    }
    lbus_val *n = NULL;
    CHECK_EQ(lbus_val_from_text("nan", &n, &err), 0);
    CHECK(n && n->type == LBUS_DOUBLE && isnan(n->d));
    lbus_val_free(n);
}

static int decode_bytes(const void *p, size_t n)
{
    lbus_val *v = NULL;
    int rc = lbus_decode(p, n, NULL, NULL, 0, NULL, &v);
    lbus_val_free(v);
    return rc;
}

static void test_invalid_binary(void)
{
    CHECK_EQ(decode_bytes("", 0), -EBADMSG);
    CHECK_EQ(decode_bytes("x", 1), -EBADMSG);                           // unknown tag
    CHECK_EQ(decode_bytes("b\x02", 2), -EBADMSG);                       // bool must be 0/1
    CHECK_EQ(decode_bytes("i\x01\x02", 3), -EBADMSG);                   // truncated int
    CHECK_EQ(decode_bytes("s\x05\x00\x00\x00" "ab", 7), -EBADMSG);      // truncated string
    CHECK_EQ(decode_bytes("s\x01\x00\x00\x00\xff", 6), -EBADMSG);       // invalid UTF-8
    CHECK_EQ(decode_bytes("s\x01\x00\x00\x00\x00", 6), -EBADMSG);       // NUL inside string
    CHECK_EQ(decode_bytes("a\xff\xff\xff\x7f", 5), -EBADMSG);           // absurd count
    CHECK_EQ(decode_bytes("h\x00\x00\x00\x00", 5), -EBADMSG);           // fd without fds
    // duplicate map keys
    CHECK_EQ(decode_bytes("m\x02\x00\x00\x00" "\x01\x00\x00\x00k" "n" "\x01\x00\x00\x00k" "n", 25), -EBADMSG);
    // depth limit: 33 nested arrays
    uint8_t deep[40 * 5];
    size_t n = 0;
    for (int i = 0; i < 34; i++) {
        deep[n++] = 'a';
        deep[n++] = (i == 33) ? 0 : 1;
        deep[n++] = 0;
        deep[n++] = 0;
        deep[n++] = 0;
    }
    CHECK_EQ(decode_bytes(deep, n), -EBADMSG);
    // encoder rejects invalid UTF-8 and over-deep values
    lbus_val *s = lbus_string_n("\xc3", 1);
    lbus_buf b = { 0 };
    CHECK_EQ(lbus_encode(s, &b, NULL, NULL), -EILSEQ);
    CHECK_EQ(b.len, 0u);
    lbus_val_free(s);
    lbus_val *root = lbus_array(), *cur = root;
    for (int i = 0; i < 40; i++) {
        lbus_val *nx = lbus_array();
        lbus_array_append(cur, nx);
        cur = nx;
    }
    CHECK_EQ(lbus_encode(root, &b, NULL, NULL), -ELOOP);
    lbus_val_free(root);
    lbus_buf_free(&b);
}

static void test_mutation_robustness(void)
{
    lbus_val *v = sample();
    lbus_buf b = { 0 };
    CHECK_EQ(lbus_encode(v, &b, NULL, NULL), 0);
    uint8_t *copy = malloc(b.len);
    srand(12345);
    int decoded = 0;
    for (int iter = 0; iter < 20000; iter++) {
        memcpy(copy, b.data, b.len);
        int flips = 1 + rand() % 4;
        for (int k = 0; k < flips; k++)
            copy[rand() % b.len] = (uint8_t)rand();
        size_t len = (size_t)(rand() % 8 == 0 ? rand() % (int)b.len : (int)b.len);
        lbus_val *out = NULL;
        if (lbus_decode(copy, len, NULL, NULL, 0, NULL, &out) == 0) {
            decoded++;
            lbus_buf again = { 0 };
            CHECK_EQ(lbus_encode(out, &again, NULL, NULL), 0); // anything we accept, we can re-encode
            lbus_buf_free(&again);
        }
        lbus_val_free(out);
    }
    CHECK(decoded > 0);
    free(copy);
    lbus_buf_free(&b);
    lbus_val_free(v);
}

static void test_pack_unpack(void)
{
    lbus_val *extra = lbus_map();
    lbus_map_set(extra, "k", lbus_bool(true));
    lbus_val *args = lbus_pack("siubdm", "hello", (int64_t)-5, (uint64_t)9, 1, 2.5, extra);
    CHECK(args != NULL);
    CHECK(lbus_sig_match(args, "siubdm"));
    CHECK(lbus_sig_match(args, "vvvvvv"));
    CHECK(!lbus_sig_match(args, "siubd"));
    CHECK(!lbus_sig_match(args, "siubdi"));
    const char *s;
    int64_t i;
    uint64_t u;
    bool bo;
    double d;
    const lbus_val *mm;
    CHECK_EQ(lbus_unpack(args, "siubdm", &s, &i, &u, &bo, &d, &mm), 0);
    CHECK_STR(s, "hello");
    CHECK_EQ(i, -5);
    CHECK_EQ(u, 9u);
    CHECK(bo);
    CHECK(d == 2.5);
    CHECK(lbus_val_bool(lbus_map_get(mm, "k"), false));
    CHECK_EQ(lbus_unpack(args, "s", &s), -EINVAL);
    lbus_val_free(args);
    CHECK(lbus_sig_match(NULL, ""));
    CHECK(lbus_pack("m", lbus_array()) == NULL); // type mismatch is rejected
    CHECK_EQ(lbus_val_int(NULL, 7), 7);
    lbus_val *uv = lbus_uint(5);
    CHECK_EQ(lbus_val_int(uv, 0), 5);
    lbus_val_free(uv);
}

static void test_names(void)
{
    CHECK(lbus_valid_well_known_name("lumen.Notifications"));
    CHECK(lbus_valid_well_known_name("org.example.my-app"));
    CHECK(!lbus_valid_well_known_name("lumen"));
    CHECK(!lbus_valid_well_known_name("lumen..x"));
    CHECK(!lbus_valid_well_known_name("1umen.x"));
    CHECK(!lbus_valid_well_known_name(":1.2"));
    CHECK(lbus_valid_unique_name(":1.42"));
    CHECK(!lbus_valid_unique_name(":1"));
    CHECK(!lbus_valid_unique_name(":1.x"));
    CHECK(lbus_valid_path("/"));
    CHECK(lbus_valid_path("/lumen/Bus"));
    CHECK(!lbus_valid_path("/lumen/"));
    CHECK(!lbus_valid_path("lumen"));
    CHECK(!lbus_valid_path("/a//b"));
    CHECK(lbus_valid_member("PropertiesChanged"));
    CHECK(!lbus_valid_member("Bad-Name"));
    CHECK(lbus_valid_interface("lumen.Bus"));
    CHECK(!lbus_valid_interface("lumen.my-iface"));
}

static void test_messages(void)
{
    lbus_msg *m = lbus_msg_new(LBUS_MSG_CALL);
    m->serial = 7;
    m->flags = LBUS_FLAG_NO_AUTO_START;
    lbus_msg_set(&m->dest, "lumen.Example");
    lbus_msg_set(&m->path, "/lumen/Example");
    lbus_msg_set(&m->iface, "lumen.Example");
    lbus_msg_set(&m->member, "DoThing");
    m->uid = 1000;
    lbus_array_append(m->body, lbus_string("arg"));
    CHECK_EQ(lbus_msg_validate(m), 0);
    lbus_buf b = { 0 };
    int fds[LBUS_MAX_FDS], nfds = 0;
    CHECK_EQ(lbus_msg_encode(m, &b, fds, &nfds), 0);
    uint32_t plen;
    int hfds;
    CHECK_EQ(lbus_msg_peek_header(b.data, &plen, &hfds), 0);
    CHECK_EQ(plen + LBUS_HEADER_SIZE, b.len);
    lbus_msg *d = NULL;
    CHECK_EQ(lbus_msg_decode(b.data, b.len, NULL, 0, &d), 0);
    CHECK(d != NULL);
    if (d) {
        CHECK_EQ(d->type, LBUS_MSG_CALL);
        CHECK_EQ(d->flags, LBUS_FLAG_NO_AUTO_START);
        CHECK_EQ(d->serial, 7u);
        CHECK_STR(d->dest, "lumen.Example");
        CHECK_STR(d->member, "DoThing");
        CHECK_EQ(d->uid, 1000u);
        CHECK_STR(lbus_msg_body_str(d, 0), "arg");
    }
    lbus_msg_free(d);
    b.data[0] = 'X';
    CHECK_EQ(lbus_msg_peek_header(b.data, &plen, &hfds), -EBADMSG);
    lbus_buf_free(&b);

    lbus_msg *bad = lbus_msg_new(LBUS_MSG_SIGNAL);
    bad->serial = 1;
    lbus_msg_set(&bad->path, "/x");
    lbus_msg_set(&bad->member, "Changed");
    CHECK_EQ(lbus_msg_validate(bad), -EINVAL); // signals need an interface
    lbus_msg_free(bad);
    lbus_msg_free(m);
}

static void test_fd_passing(void)
{
    int sv[2];
    CHECK_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv), 0);
    int mfd = memfd_create("lbus-test", MFD_CLOEXEC);
    CHECK(mfd >= 0);
    CHECK_EQ(write(mfd, "shared!", 7), 7);

    lbus_msg *m = lbus_msg_new(LBUS_MSG_SIGNAL);
    m->serial = 1;
    lbus_msg_set(&m->path, "/t");
    lbus_msg_set(&m->iface, "lumen.Test");
    lbus_msg_set(&m->member, "Share");
    lbus_array_append(m->body, lbus_fd(mfd));
    lbus_array_append(m->body, lbus_string("after"));
    lbus_buf b = { 0 };
    int fds[LBUS_MAX_FDS], nfds = 0;
    CHECK_EQ(lbus_msg_encode(m, &b, fds, &nfds), 0);
    CHECK_EQ(nfds, 1);
    // Send twice so framing across two messages with fds is exercised.
    CHECK_EQ(lbus_sock_send_all(sv[0], b.data, b.len, fds, nfds), 0);
    CHECK_EQ(lbus_sock_send_all(sv[0], b.data, b.len, fds, nfds), 0);
    lbus_buf_free(&b);
    lbus_msg_free(m); // closes our copy of mfd

    lbus_inbuf in = { 0 };
    int got = 0;
    for (int tries = 0; tries < 100 && got < 2; tries++) {
        lbus_inbuf_fill(&in, sv[1]);
        lbus_msg *r;
        while (lbus_inbuf_take(&in, &r) == 1) {
            got++;
            lbus_val *fdv = lbus_array_get(r->body, 0);
            CHECK(fdv && fdv->type == LBUS_FD && fdv->fd >= 0);
            if (fdv && fdv->type == LBUS_FD) {
                char buf[8] = { 0 };
                CHECK_EQ(pread(fdv->fd, buf, 7, 0), 7);
                CHECK_STR(buf, "shared!");
            }
            CHECK_STR(lbus_msg_body_str(r, 1), "after");
            lbus_msg_free(r);
        }
    }
    CHECK_EQ(got, 2);
    lbus_inbuf_free(&in);
    close(sv[0]);
    close(sv[1]);
}

int main(void)
{
    RUN(test_roundtrip_binary);
    RUN(test_text);
    RUN(test_invalid_binary);
    RUN(test_mutation_robustness);
    RUN(test_pack_unpack);
    RUN(test_names);
    RUN(test_messages);
    RUN(test_fd_passing);
    return check_report("unit.lbus_codec");
}
