// SPDX-License-Identifier: MIT
// liblwp shared-memory buffers: sealed memfds, so a server can map client memory safely.
#define _GNU_SOURCE
#include <lumen/lwp.h>

#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define REQUIRED_SEALS (F_SEAL_SHRINK | F_SEAL_SEAL)

int lwp_shm_create(size_t size)
{
    if (size == 0 || size > (size_t)LWP_MAX_DIM * LWP_MAX_DIM * 4)
        return -EINVAL;
    int fd = memfd_create("lumen-buffer", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0)
        return -errno;
    if (ftruncate(fd, (off_t)size) < 0 || fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) < 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    return fd;
}

int lwp_shm_check(int fd, size_t min_size)
{
    int seals = fcntl(fd, F_GET_SEALS);
    if (seals < 0)
        return -EINVAL; // not a memfd
    if ((seals & REQUIRED_SEALS) != REQUIRED_SEALS)
        return -EPERM;
    struct stat st;
    if (fstat(fd, &st) < 0)
        return -errno;
    if ((size_t)st.st_size < min_size)
        return -EINVAL;
    return 0;
}
