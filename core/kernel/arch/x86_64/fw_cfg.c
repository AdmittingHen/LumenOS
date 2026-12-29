// SPDX-License-Identifier: MIT
// QEMU fw_cfg (legacy I/O interface: selector 0x510, data 0x511). Used to pass extra kernel
// arguments from the VM configuration without rebuilding the ISO, e.g.
//   qemu ... -fw_cfg name=opt/lumen/cmdline,string=lumen.test
// Absent on real hardware: fw_cfg_present() returns false and nothing else is touched.
#include <lumen/kernel.h>
#include <lumen/io.h>
#include "fw_cfg.h"

#define FW_CFG_PORT_SEL  0x510
#define FW_CFG_PORT_DATA 0x511
#define FW_CFG_SIGNATURE 0x0000
#define FW_CFG_FILE_DIR  0x0019

static void select_key(uint16_t key) { outw(FW_CFG_PORT_SEL, key); }

static void read_bytes(void *dst, size_t n)
{
    uint8_t *p = dst;
    for (size_t i = 0; i < n; i++)
        p[i] = inb(FW_CFG_PORT_DATA);
}

static uint32_t be32(uint32_t v) { return __builtin_bswap32(v); }
static uint16_t be16(uint16_t v) { return __builtin_bswap16(v); }

bool fw_cfg_present(void)
{
    char sig[4];
    select_key(FW_CFG_SIGNATURE);
    read_bytes(sig, sizeof(sig));
    return memcmp(sig, "QEMU", 4) == 0;
}

int fw_cfg_read_file(const char *name, char *buf, size_t bufsize)
{
    if (!fw_cfg_present() || bufsize == 0)
        return -1;
    uint32_t count;
    select_key(FW_CFG_FILE_DIR);
    read_bytes(&count, sizeof(count));
    count = be32(count);
    for (uint32_t i = 0; i < count; i++) {
        struct {
            uint32_t size;
            uint16_t select;
            uint16_t reserved;
            char name[56];
        } __attribute__((packed)) f;
        read_bytes(&f, sizeof(f));
        f.name[55] = '\0';
        if (strcmp(f.name, name) != 0)
            continue;
        uint32_t size = be32(f.size);
        size_t n = size < bufsize - 1 ? size : bufsize - 1;
        select_key(be16(f.select));
        read_bytes(buf, n);
        buf[n] = '\0';
        return (int)n;
    }
    return -1;
}
