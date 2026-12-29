/* SPDX-License-Identifier: MIT
 * An in-memory block device for LumenFS tests, with optional write logging for the crash-consistency test. */
#ifndef LUMEN_TEST_MEMDEV_H
#define LUMEN_TEST_MEMDEV_H
#include <lumen/lumenfs.h>
#include <stdlib.h>
#include <string.h>

typedef struct memdev_op {
    uint64_t block; /* UINT64_MAX marks a flush */
    uint8_t *data;
} memdev_op;

typedef struct memdev {
    uint8_t *mem;
    uint64_t blocks;
    int64_t clock;
    bool log;
    memdev_op *ops;
    size_t nops, capops;
    uint64_t reads, writes, flushes;
    int fail_after; /* >0: writes fail (-EIO) after this many more writes */
} memdev;

static int md_read(void *ctx, uint64_t blk, uint32_t n, void *buf)
{
    memdev *d = ctx;
    if (blk + n > d->blocks)
        return -5;
    memcpy(buf, d->mem + blk * LFS_BLOCK_SIZE, (size_t)n * LFS_BLOCK_SIZE);
    d->reads += n;
    return 0;
}

static void md_log(memdev *d, uint64_t blk, const void *data)
{
    if (d->nops == d->capops) {
        d->capops = d->capops ? d->capops * 2 : 1024;
        d->ops = realloc(d->ops, d->capops * sizeof(memdev_op));
    }
    memdev_op *op = &d->ops[d->nops++];
    op->block = blk;
    op->data = NULL;
    if (data) {
        op->data = malloc(LFS_BLOCK_SIZE);
        memcpy(op->data, data, LFS_BLOCK_SIZE);
    }
}

static int md_write(void *ctx, uint64_t blk, uint32_t n, const void *buf)
{
    memdev *d = ctx;
    if (blk + n > d->blocks)
        return -5;
    if (d->fail_after > 0 && --d->fail_after == 0) {
        d->fail_after = -1;
        return -5;
    }
    if (d->fail_after < 0)
        return -5;
    memcpy(d->mem + blk * LFS_BLOCK_SIZE, buf, (size_t)n * LFS_BLOCK_SIZE);
    if (d->log)
        for (uint32_t i = 0; i < n; i++)
            md_log(d, blk + i, (const uint8_t *)buf + (size_t)i * LFS_BLOCK_SIZE);
    d->writes += n;
    return 0;
}

static int md_flush(void *ctx)
{
    memdev *d = ctx;
    if (d->log)
        md_log(d, UINT64_MAX, NULL);
    d->flushes++;
    return 0;
}

static void md_now(void *ctx, int64_t *sec, uint32_t *nsec)
{
    memdev *d = ctx;
    *sec = 1700000000 + d->clock / 1000;
    *nsec = (uint32_t)(d->clock % 1000) * 1000000u;
    d->clock++;
}

static inline memdev *md_new(uint64_t blocks)
{
    memdev *d = calloc(1, sizeof(*d));
    d->blocks = blocks;
    d->mem = calloc(blocks, LFS_BLOCK_SIZE);
    return d;
}

static inline lfs_bdev md_bdev(memdev *d)
{
    lfs_bdev b = { d, d->blocks, md_read, md_write, md_flush, md_now };
    return b;
}

static inline void md_clear_log(memdev *d)
{
    for (size_t i = 0; i < d->nops; i++)
        free(d->ops[i].data);
    d->nops = 0;
}

static inline void md_free(memdev *d)
{
    md_clear_log(d);
    free(d->ops);
    free(d->mem);
    free(d);
}

static inline lfs_mkfs_opts md_mkfs_opts(void)
{
    lfs_mkfs_opts o;
    memset(&o, 0, sizeof(o));
    for (int i = 0; i < 16; i++) {
        o.uuid[i] = (uint8_t)(0x11 * (i + 1));
        o.hash_seed[i] = (uint8_t)(0x5A ^ i);
    }
    o.label = "test";
    return o;
}

#endif
