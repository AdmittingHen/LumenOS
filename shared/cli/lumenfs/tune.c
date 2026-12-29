// SPDX-License-Identifier: MIT
// lumenfs-tune — show or change volume settings (label, default data mode).
#include "bdev_file.h"

#include <getopt.h>

int main(int argc, char **argv)
{
    const char *label = NULL;
    int data_mode = -1;
    bool list = false;
    int c;
    while ((c = getopt(argc, argv, "L:o:lh")) != -1) {
        switch (c) {
        case 'L': label = optarg; break;
        case 'o':
            if (!strcmp(optarg, "data=journal"))
                data_mode = LFS_DATA_JOURNAL;
            else if (!strcmp(optarg, "data=ordered"))
                data_mode = LFS_DATA_ORDERED;
            else {
                fprintf(stderr, "lumenfs-tune: unknown option %s\n", optarg);
                return 2;
            }
            break;
        case 'l': list = true; break;
        default:
            fprintf(stderr, "usage: lumenfs-tune [-l] [-L label] [-o data=ordered|data=journal] device|image\n");
            return 2;
        }
    }
    if (optind >= argc) {
        fprintf(stderr, "usage: lumenfs-tune [-l] [-L label] [-o data=ordered|data=journal] device|image\n");
        return 2;
    }
    bool change = label || data_mode >= 0;
    fdev d;
    int r = fdev_open(&d, argv[optind], change, 0);
    if (r < 0) {
        fprintf(stderr, "lumenfs-tune: %s: %s\n", argv[optind], strerror(-r));
        return 1;
    }
    lfs_bdev b = fdev_bdev(&d);
    lfs_fs *fs;
    if ((r = lfs_mount(&b, change ? 0 : LFS_MOUNT_RDONLY, &fs, NULL)) < 0) {
        fprintf(stderr, "lumenfs-tune: %s: %s\n", argv[optind], lfs_strerror(r));
        return 1;
    }
    if (label && (r = lfs_set_label(fs, label)) < 0) {
        fprintf(stderr, "lumenfs-tune: %s\n", lfs_strerror(r));
        lfs_unmount(fs);
        return 1;
    }
    if (data_mode >= 0 && (r = lfs_set_default_data_mode(fs, (uint32_t)data_mode)) < 0) {
        fprintf(stderr, "lumenfs-tune: %s\n", lfs_strerror(r));
        lfs_unmount(fs);
        return 1;
    }
    if (change) { // list what is now on disk, from a clean read-only mount
        if ((r = lfs_unmount(fs)) < 0 || (r = lfs_mount(&b, LFS_MOUNT_RDONLY, &fs, NULL)) < 0) {
            fprintf(stderr, "lumenfs-tune: %s\n", lfs_strerror(r));
            return 1;
        }
    }
    if (list || !change) {
        const lfs_super *sb = lfs_superblock(fs);
        lfs_statfs st;
        lfs_stat_fs(fs, &st);
        printf("Volume:          LumenFS %u.%u\nLabel:           %s\nUUID:            ", sb->version_major,
               sb->version_minor, sb->label);
        for (int i = 0; i < 16; i++)
            printf("%02x%s", sb->uuid[i], i == 3 || i == 5 || i == 7 || i == 9 ? "-" : "");
        printf("\nBlocks:          %llu (free %llu)\nInodes:          %llu (free %llu)\nGroups:          %u\n"
               "Journal:         %u blocks at %llu\nData mode:       %s\nState:           %s%s\n"
               "Features:        compat 0x%x  ro_compat 0x%x  incompat 0x%x\nMounts:          %u\n",
               (unsigned long long)sb->block_count, (unsigned long long)st.free_blocks,
               (unsigned long long)sb->inode_count, (unsigned long long)st.free_inodes, sb->group_count,
               sb->journal_blocks, (unsigned long long)sb->journal_start,
               sb->default_data_mode ? "journal" : "ordered", sb->state & LFS_STATE_CLEAN ? "clean" : "not clean",
               sb->state & LFS_STATE_ERRORS ? ", errors" : "", sb->feature_compat, sb->feature_ro_compat,
               sb->feature_incompat, sb->mount_count);
    }
    r = lfs_unmount(fs);
    close(d.fd);
    return r < 0 ? 1 : 0;
}
