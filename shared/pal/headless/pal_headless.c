// SPDX-License-Identifier: MIT
// PAL headless backend: in-memory outputs and an injected event queue (tests and CI).
#include "../pal_options.h"
#include <lumen/pal.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define QUEUE 4096

static struct {
    pal_output outputs[PAL_MAX_OUTPUTS];
    uint32_t *fb[PAL_MAX_OUTPUTS];
    int noutputs;
    pal_event queue[QUEUE];
    int head, count;
    uint64_t presents;
} hl;

const char *pal_backend_name(void) { return "headless"; }

int pal_open(const char *options)
{
    hl.noutputs = pal_parse_outputs(options, hl.outputs, PAL_MAX_OUTPUTS);
    if (hl.noutputs <= 0)
        return -EINVAL;
    for (int i = 0; i < hl.noutputs; i++) {
        hl.fb[i] = calloc((size_t)hl.outputs[i].width * hl.outputs[i].height, 4);
        if (!hl.fb[i])
            return -ENOMEM;
    }
    return 0;
}

void pal_close(void)
{
    for (int i = 0; i < hl.noutputs; i++)
        free(hl.fb[i]);
    memset(&hl, 0, sizeof(hl));
}

int pal_outputs(pal_output *out, int max)
{
    int n = hl.noutputs < max ? hl.noutputs : max;
    memcpy(out, hl.outputs, sizeof(pal_output) * (size_t)n);
    return n;
}

uint32_t *pal_framebuffer(uint32_t id, uint32_t *stride)
{
    if (id == 0 || (int)id > hl.noutputs)
        return NULL;
    if (stride)
        *stride = hl.outputs[id - 1].width * 4;
    return hl.fb[id - 1];
}

int pal_present(uint32_t id, const pal_rect *damage, int n)
{
    (void)damage;
    (void)n;
    if (id == 0 || (int)id > hl.noutputs)
        return -ENOENT;
    hl.presents++;
    return 0;
}

int pal_event_fd(void) { return -1; }

int pal_next_event(pal_event *ev)
{
    if (!hl.count)
        return 0;
    *ev = hl.queue[hl.head];
    hl.head = (hl.head + 1) % QUEUE;
    hl.count--;
    return 1;
}

int pal_inject(const pal_event *ev)
{
    if (hl.count == QUEUE)
        return -ENOSPC;
    hl.queue[(hl.head + hl.count) % QUEUE] = *ev;
    hl.count++;
    return 0;
}
