// SPDX-License-Identifier: MIT
// Host unit test for the kernel's printk formatter (core/kernel/lib/printk.c).
#include <lumen/kernel.h>
#include <stdio.h>
#include <stdlib.h>

void serial_write(const char *s, size_t n) { fwrite(s, 1, n, stdout); }
__noreturn void ktest_exit(bool pass) { exit(pass ? 0 : 1); }

static int failures;

static void expect(const char *fmt_desc, const char *got, const char *want)
{
    if (strcmp(got, want) != 0) {
        printf("FAIL %s: got \"%s\", want \"%s\"\n", fmt_desc, got, want);
        failures++;
    }
}

#define CHECK(want, ...)                          \
    do {                                          \
        char b[128];                              \
        snprintk(b, sizeof(b), __VA_ARGS__);      \
        expect(#__VA_ARGS__, b, want);            \
    } while (0)

int main(void)
{
    CHECK("hello", "hello");
    CHECK("42", "%d", 42);
    CHECK("-42", "%d", -42);
    CHECK("-9223372036854775808", "%ld", (int64_t)INT64_MIN);
    CHECK("18446744073709551615", "%lu", UINT64_MAX);
    CHECK("    7", "%5u", 7u);
    CHECK("7    |", "%-5u|", 7u);
    CHECK("00ff", "%04x", 0xffu);
    CHECK("BEEF", "%X", 0xbeefu);
    CHECK("ab |", "%-3s|", "ab");
    CHECK("  ab", "%4s", "ab");
    CHECK("(null)", "%s", (char *)NULL);
    CHECK("100%", "%d%%", 100);
    CHECK("0x00000000deadbeef", "%p", (void *)0xdeadbeefUL);
    CHECK("c=Z", "c=%c", 'Z');

    // Truncation: output is cut to the buffer, return value is the full length.
    char small[6];
    int n = snprintk(small, sizeof(small), "%s", "abcdefgh");
    expect("truncate", small, "abcde");
    if (n != 8) {
        printf("FAIL truncate length: got %d, want 8\n", n);
        failures++;
    }

    printf("[TEST] unit.printk %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
