// SPDX-License-Identifier: MIT
// Test reporting for tools/qemu-test.py. In test mode QEMU has an isa-debug-exit device on
// port 0xF4: writing v makes QEMU exit with status (v << 1) | 1, so 0x10 -> 33 (pass), 0x11 -> 35 (fail).
#include <lumen/kernel.h>
#include <lumen/io.h>

#define DEBUG_EXIT_PORT 0xF4
#define DEBUG_EXIT_PASS 0x10
#define DEBUG_EXIT_FAIL 0x11

void ktest_report(const char *name, bool pass)
{
    printk("[TEST] %s %s\n", name, pass ? "PASS" : "FAIL");
}

__noreturn void ktest_exit(bool pass)
{
    printk("[TEST] done %s\n", pass ? "PASS" : "FAIL");
    outb(DEBUG_EXIT_PORT, pass ? DEBUG_EXIT_PASS : DEBUG_EXIT_FAIL);
    cpu_halt_forever(); // not under the test harness: just stop
}
