// SPDX-License-Identifier: MIT
// 16550 UART on COM1 (0x3F8): 115200 8N1, polled output. Used for logs and test results.
#include <lumen/kernel.h>
#include <lumen/io.h>

#define COM1 0x3F8

static bool serial_ok;

void serial_init(void)
{
    outb(COM1 + 1, 0x00); // disable interrupts
    outb(COM1 + 3, 0x80); // DLAB on
    outb(COM1 + 0, 0x01); // divisor 1 = 115200 baud
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03); // 8N1, DLAB off
    outb(COM1 + 2, 0xC7); // FIFO on, clear, 14-byte threshold
    outb(COM1 + 4, 0x1E); // loopback for self-test
    outb(COM1 + 0, 0xAE);
    serial_ok = inb(COM1 + 0) == 0xAE;
    outb(COM1 + 4, 0x0F); // normal operation
}

static void serial_putc(char c)
{
    for (int spin = 0; spin < 100000 && !(inb(COM1 + 5) & 0x20); spin++)
        cpu_pause();
    outb(COM1, (uint8_t)c);
}

void serial_write(const char *s, size_t n)
{
    if (!serial_ok)
        return;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\n')
            serial_putc('\r');
        serial_putc(s[i]);
    }
}
