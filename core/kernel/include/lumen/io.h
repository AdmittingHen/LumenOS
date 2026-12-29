/* SPDX-License-Identifier: MIT
 * x86 port I/O helpers. */
#ifndef LUMEN_IO_H
#define LUMEN_IO_H
#include <lumen/types.h>

static inline void outb(uint16_t port, uint8_t v) { __asm__ volatile("outb %0, %1" ::"a"(v), "Nd"(port)); }
static inline void outw(uint16_t port, uint16_t v) { __asm__ volatile("outw %0, %1" ::"a"(v), "Nd"(port)); }
static inline void outl(uint16_t port, uint32_t v) { __asm__ volatile("outl %0, %1" ::"a"(v), "Nd"(port)); }
static inline uint8_t inb(uint16_t port) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline void cpu_pause(void) { __asm__ volatile("pause"); }
static inline __noreturn void cpu_halt_forever(void)
{
    for (;;) __asm__ volatile("cli; hlt");
}
#endif
