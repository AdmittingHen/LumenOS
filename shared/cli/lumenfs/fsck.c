// SPDX-License-Identifier: MIT
// fsck.lumenfs — check (and with -y repair) a LumenFS volume. Exit codes follow e2fsck: 0 clean, 1 errors fixed,
// 4 errors left, 8 operational error.
#include "bdev_file.h"

#include <getopt.h>

static void log_line(void *ctx, const char *line)
{
    (void)ctx;
    printf("  %s\n", line);
}

int main(int argc, char **argv)
{
    bool repair = false, verbose = false, quiet = false;
    int c;
    while ((c = getopt(argc, argv, "nypfvqh")) != -1) {
        switch (c) {
        case 'n': repair = false; break;
        case 'y': case 'p': repair = true; break;
        case 'f': break; // always a full check
        case 'v': verbose = true; break;
        case 'q': quiet = true; break;
        default:
            fprintf(stderr, "usage: fsck.lumenfs [-n|-y] [-v] [-q] device|image\n");
            return 8;
        }
    }
    if (optind >= argc) {
        fprintf(stderr, "usage: fsck.lumenfs [-n|-y] [-v] [-q] device|image\n");
        return 8;
    }
    const char *path = argv[optind];
    fdev d;
    int r = fdev_open(&d, path, repair, 0);
    if (r < 0) {
        fprintf(stderr, "fsck.lumenfs: %s: %s\n", path, strerror(-r));
        return 8;
    }
    lfs_bdev b = fdev_bdev(&d);
    lfs_fsck_report rep;
    r = lfs_fsck(&b, (repair ? LFS_FSCK_REPAIR : 0) | (verbose ? LFS_FSCK_VERBOSE : 0), quiet ? NULL : log_line, NULL,
                 &rep);
    close(d.fd);
    if (r < 0) {
        fprintf(stderr, "fsck.lumenfs: %s: %s\n", path, lfs_strerror(r));
        return 8;
    }
    if (!quiet)
        printf("%s: %s%llu files, %llu directories, %llu blocks and %llu inodes in use; %u errors%s, %u fixed\n", path,
               rep.replayed ? "journal replayed; " : "", (unsigned long long)rep.files, (unsigned long long)rep.dirs,
               (unsigned long long)rep.used_blocks, (unsigned long long)rep.used_inodes, rep.errors,
               rep.errors && !repair ? " (run with -y to repair)" : "", rep.fixed);
    if (rep.errors)
        return 4;
    return rep.fixed ? 1 : 0;
}
