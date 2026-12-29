// SPDX-License-Identifier: MIT
// Limine boot protocol requests (PLAN.md §9.1). They live in .limine_requests so the
// bootloader can find them; the start/end markers bound the scan.
#include <lumen/types.h>
#include <limine.h>
#include "requests.h"

__used __section(".limine_requests_start") static volatile uint64_t requests_start[] = LIMINE_REQUESTS_START_MARKER;

__used __section(".limine_requests") volatile uint64_t limine_base_revision[] = LIMINE_BASE_REVISION(6);

__used __section(".limine_requests") volatile struct limine_framebuffer_request fb_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST_ID,
    .revision = 0,
};

__used __section(".limine_requests") volatile struct limine_executable_cmdline_request cmdline_request = {
    .id = LIMINE_EXECUTABLE_CMDLINE_REQUEST_ID,
    .revision = 0,
};

__used __section(".limine_requests") volatile struct limine_bootloader_info_request bootinfo_request = {
    .id = LIMINE_BOOTLOADER_INFO_REQUEST_ID,
    .revision = 0,
};

__used __section(".limine_requests") volatile struct limine_firmware_type_request fwtype_request = {
    .id = LIMINE_FIRMWARE_TYPE_REQUEST_ID,
    .revision = 0,
};

__used __section(".limine_requests_end") static volatile uint64_t requests_end[] = LIMINE_REQUESTS_END_MARKER;
