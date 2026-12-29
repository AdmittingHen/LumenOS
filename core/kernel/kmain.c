// SPDX-License-Identifier: MIT
// Lumen Core kernel entry point. Phase 0: prove the boot path (Limine -> kmain), serial
// logging, framebuffer access and the test harness. Real subsystems start in Phase A1.
#include <lumen/kernel.h>
#include <lumen/io.h>
#include <limine.h>
#include "boot/requests.h"
#include "arch/x86_64/fw_cfg.h"

#define LUMEN_VERSION "0.0.1-phase0"

static struct limine_framebuffer *boot_fb;

static void fb_put(struct limine_framebuffer *fb, uint64_t x, uint64_t y, uint32_t rgb)
{
    uint8_t *row = (uint8_t *)fb->address + y * fb->pitch;
    uint32_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    uint32_t px = (r >> (8 - fb->red_mask_size)) << fb->red_mask_shift |
                  (g >> (8 - fb->green_mask_size)) << fb->green_mask_shift |
                  (b >> (8 - fb->blue_mask_size)) << fb->blue_mask_shift;
    ((uint32_t *)row)[x] = px;
}

static uint32_t lerp_rgb(uint32_t a, uint32_t b, uint32_t t, uint32_t tmax)
{
    uint32_t out = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        uint32_t ca = (a >> sh) & 0xFF, cb = (b >> sh) & 0xFF;
        out |= ((ca * (tmax - t) + cb * t) / tmax) << sh;
    }
    return out;
}

// Boot pattern: a deep night gradient with a soft glowing disc in the centre ("lumen" = light).
// Integer math only: the kernel is built with -mgeneral-regs-only.
static void draw_boot_pattern(struct limine_framebuffer *fb)
{
    const uint32_t top = 0x0B1020, bottom = 0x1A2142, glow = 0xFFD27A;
    const int64_t cx = (int64_t)fb->width / 2, cy = (int64_t)fb->height / 2;
    const int64_t radius = (int64_t)(fb->height < fb->width ? fb->height : fb->width) / 10;
    const int64_t core2 = radius * radius, halo2 = core2 * 9;

    for (uint64_t y = 0; y < fb->height; y++) {
        uint32_t bg = lerp_rgb(top, bottom, (uint32_t)y, (uint32_t)fb->height);
        for (uint64_t x = 0; x < fb->width; x++) {
            int64_t dx = (int64_t)x - cx, dy = (int64_t)y - cy;
            int64_t d2 = dx * dx + dy * dy;
            uint32_t c = bg;
            if (d2 <= core2)
                c = glow;
            else if (d2 < halo2)
                c = lerp_rgb(glow, bg, (uint32_t)(d2 - core2), (uint32_t)(halo2 - core2));
            fb_put(fb, x, y, c);
        }
    }
}

// Effective command line = Limine's cmdline + QEMU fw_cfg "opt/lumen/cmdline" (if any).
static char extra_cmdline[256];

static bool cmdline_has(const char *flag)
{
    struct limine_executable_cmdline_response *r = cmdline_request.response;
    if (r && r->cmdline && strstr(r->cmdline, flag))
        return true;
    return extra_cmdline[0] && strstr(extra_cmdline, flag);
}

static bool run_selftests(void)
{
    bool all = true;
    char buf[64];

    bool rev = LIMINE_BASE_REVISION_SUPPORTED(limine_base_revision);
    ktest_report("boot.base_revision", rev);
    all &= rev;

    bool fb = boot_fb != NULL && boot_fb->bpp == 32;
    ktest_report("boot.framebuffer", fb);
    all &= fb;

    snprintk(buf, sizeof(buf), "%d|%5u|%-3s|%x|%08lx", -42, 7u, "ab", 0xbeefu, 0x1234UL);
    bool fmt = strcmp(buf, "-42|    7|ab |beef|00001234") == 0;
    ktest_report("lib.printk_format", fmt);
    all &= fmt;

    char mm[] = "abcdef";
    memmove(mm + 2, mm, 4);
    bool mv = memcmp(mm, "ababcd", 6) == 0;
    ktest_report("lib.memmove_overlap", mv);
    all &= mv;

    ktest_report("boot", all);
    return all;
}

__noreturn void kmain(void)
{
    serial_init();
    printk("\nLumen Core %s\n", LUMEN_VERSION);

    if (!LIMINE_BASE_REVISION_SUPPORTED(limine_base_revision))
        panic("bootloader does not support Limine base revision 6");

    if (bootinfo_request.response)
        printk("bootloader: %s %s\n", bootinfo_request.response->name, bootinfo_request.response->version);
    if (fwtype_request.response)
        printk("firmware: %s\n", fwtype_request.response->firmware_type == LIMINE_FIRMWARE_TYPE_X86BIOS ? "BIOS" : "UEFI");
    if (cmdline_request.response && cmdline_request.response->cmdline)
        printk("cmdline: %s\n", cmdline_request.response->cmdline);
    if (fw_cfg_read_file("opt/lumen/cmdline", extra_cmdline, sizeof(extra_cmdline)) > 0)
        printk("fw_cfg cmdline: %s\n", extra_cmdline);

    if (fb_request.response && fb_request.response->framebuffer_count > 0) {
        boot_fb = fb_request.response->framebuffers[0];
        printk("framebuffer: %lux%lu, %u bpp, pitch %lu\n", boot_fb->width, boot_fb->height,
               boot_fb->bpp, boot_fb->pitch);
        if (boot_fb->bpp == 32)
            draw_boot_pattern(boot_fb);
    } else {
        printk("framebuffer: none\n");
    }

    if (cmdline_has("lumen.test")) {
        bool ok = run_selftests();
        if (cmdline_has("lumen.test=hold")) {
            printk("[TEST] hold\n"); // harness takes a screenshot, then quits QEMU itself
            cpu_halt_forever();
        }
        ktest_exit(ok);
    }

    printk("Phase 0 kernel: nothing more to do yet, halting.\n");
    cpu_halt_forever();
}
