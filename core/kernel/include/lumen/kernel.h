/* SPDX-License-Identifier: MIT
 * Core kernel-wide declarations: logging, strings, panic, test reporting. */
#ifndef LUMEN_KERNEL_H
#define LUMEN_KERNEL_H
#include <lumen/types.h>

/* lib/string.c — the compiler may emit calls to these. Host unit tests use the C library's. */
#ifdef LUMEN_HOSTED_TEST
#include <string.h>
#else
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
const char *strstr(const char *hay, const char *needle);
#endif

/* lib/printk.c */
int vsnprintk(char *buf, size_t size, const char *fmt, va_list ap);
int snprintk(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void printk(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
__noreturn void panic(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* arch/x86_64/serial.c */
void serial_init(void);
void serial_write(const char *s, size_t n);

/* ktest: results go to serial as "[TEST] <name> PASS|FAIL" for tools/qemu-test.py */
void ktest_report(const char *name, bool pass);
__noreturn void ktest_exit(bool pass);
#endif
