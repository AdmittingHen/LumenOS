/* SPDX-License-Identifier: MIT */
#ifndef LUMEN_BOOT_REQUESTS_H
#define LUMEN_BOOT_REQUESTS_H
#include <limine.h>
extern volatile uint64_t limine_base_revision[];
extern volatile struct limine_framebuffer_request fb_request;
extern volatile struct limine_executable_cmdline_request cmdline_request;
extern volatile struct limine_bootloader_info_request bootinfo_request;
extern volatile struct limine_firmware_type_request fwtype_request;
#endif
