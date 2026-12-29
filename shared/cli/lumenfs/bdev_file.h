/* SPDX-License-Identifier: MIT
 * A LumenFS block device backed by a file or a block device (POSIX), shared by the lumenfs tools. */
#ifndef LUMENFS_BDEV_FILE_H
#define LUMENFS_BDEV_FILE_H
#define _GNU_SOURCE
#include <lumen/lumenfs.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct fdev {
    int fd;
    uint64_t blocks;
} fdev;

static inline int fd_read(void *ctx, uint64_t blk, uint32_t n, void *buf)
{
    fdev *d = ctx;
    size_t len = (size_t)n * LFS_BLOCK_SIZE, done = 0;
    while (done < len) {
        ssize_t r = pread(d->fd, (char *)buf + done, len - done, (off_t)(blk * LFS_BLOCK_SIZE + done));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return r < 0 ? -errno : -EIO;
        done += (size_t)r;
    }
    return 0;
}

static inline int fd_write(void *ctx, uint64_t blk, uint32_t n, const void *buf)
{
    fdev *d = ctx;
    size_t len = (size_t)n * LFS_BLOCK_SIZE, done = 0;
    while (done < len) {
        ssize_t r = pwrite(d->fd, (const char *)buf + done, len - done, (off_t)(blk * LFS_BLOCK_SIZE + done));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return r < 0 ? -errno : -EIO;
        done += (size_t)r;
    }
    return 0;
}

static inline int fd_flush(void *ctx)
{
    fdev *d = ctx;
    return fdatasync(d->fd) < 0 ? -errno : 0;
}

static inline void fd_now(void *ctx, int64_t *sec, uint32_t *nsec)
{
    (void)ctx;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    *sec = ts.tv_sec;
    *nsec = (uint32_t)ts.tv_nsec;
}

/* Open path (creating/extending a regular file to `size` bytes when size > 0). */
static inline int fdev_open(fdev *d, const char *path, bool writable, uint64_t size)
{
    d->fd = open(path, (writable ? O_RDWR : O_RDONLY) | O_CLOEXEC | (size ? O_CREAT : 0), 0644);
    if (d->fd < 0)
        return -errno;
    struct stat st;
    if (fstat(d->fd, &st) < 0)
        return -errno;
    if (size && S_ISREG(st.st_mode) && (uint64_t)st.st_size < size && ftruncate(d->fd, (off_t)size) < 0)
        return -errno;
    off_t end = lseek(d->fd, 0, SEEK_END);
    if (end < 0)
        return -errno;
    d->blocks = (uint64_t)end / LFS_BLOCK_SIZE;
    return 0;
}

static inline lfs_bdev fdev_bdev(fdev *d)
{
    lfs_bdev b = { d, d->blocks, fd_read, fd_write, fd_flush, fd_now };
    return b;
}

static inline uint64_t parse_size(const char *s)
{
    char *end;
    unsigned long long v = strtoull(s, &end, 10);
    switch (*end) {
    case 'k': case 'K': v <<= 10; break;
    case 'm': case 'M': v <<= 20; break;
    case 'g': case 'G': v <<= 30; break;
    case 't': case 'T': v <<= 40; break;
    }
    return v;
}

#endif
