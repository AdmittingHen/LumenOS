// SPDX-License-Identifier: MIT
// mkfs.lumenfs — create a LumenFS volume.
#include "bdev_file.h"

#include <getopt.h>
#include <sys/random.h>

static void usage(void)
{
    fprintf(stderr, "usage: mkfs.lumenfs [-L label] [-U uuid] [-S seed] [-i bytes-per-inode] [-J journal-blocks]\n"
                    "                    [-R uid:gid] [-j] [-q] device|image [size]\n"
                    "  -R uid:gid  owner of the root directory (default 0:0)\n"
                    "  -j        data=journal by default (ordered otherwise)\n"
                    "  -S 0      fixed hash seed and timestamps (reproducible images, tests and docs)\n"
                    "  size      create or extend an image file (K/M/G/T suffixes)\n");
    exit(2);
}

static int parse_uuid(const char *s, uint8_t out[16])
{
    int n = 0;
    for (const char *p = s; *p && n < 32; p++) {
        if (*p == '-')
            continue;
        int v = *p >= '0' && *p <= '9' ? *p - '0' : *p >= 'a' && *p <= 'f' ? *p - 'a' + 10
                : *p >= 'A' && *p <= 'F' ? *p - 'A' + 10 : -1;
        if (v < 0)
            return -1;
        out[n / 2] = (uint8_t)(n % 2 ? out[n / 2] | v : v << 4);
        n++;
    }
    return n == 32 ? 0 : -1;
}

int main(int argc, char **argv)
{
    lfs_mkfs_opts o;
    memset(&o, 0, sizeof(o));
    bool have_uuid = false, fixed = false, quiet = false;
    int c;
    while ((c = getopt(argc, argv, "L:U:S:i:J:R:jqh")) != -1) {
        switch (c) {
        case 'L':
            if (strlen(optarg) >= 64) {
                fprintf(stderr, "mkfs.lumenfs: label longer than 63 bytes\n");
                return 2;
            }
            o.label = optarg;
            break;
        case 'U':
            if (parse_uuid(optarg, o.uuid) < 0) {
                fprintf(stderr, "mkfs.lumenfs: bad UUID\n");
                return 2;
            }
            have_uuid = true;
            break;
        case 'S':
            if (strcmp(optarg, "0")) {
                fprintf(stderr, "mkfs.lumenfs: only -S 0 is supported\n");
                return 2;
            }
            fixed = true;
            break;
        case 'i': o.bytes_per_inode = (uint32_t)parse_size(optarg); break;
        case 'J': o.journal_blocks = (uint32_t)strtoul(optarg, NULL, 10); break;
        case 'j': o.data_mode = LFS_DATA_JOURNAL; break;
        case 'R':
            if (sscanf(optarg, "%u:%u", &o.root_uid, &o.root_gid) != 2) {
                fprintf(stderr, "mkfs.lumenfs: -R wants uid:gid\n");
                return 2;
            }
            break;
        case 'q': quiet = true; break;
        default: usage();
        }
    }
    if (optind >= argc)
        usage();
    const char *path = argv[optind];
    uint64_t size = optind + 1 < argc ? parse_size(argv[optind + 1]) : 0;
    if (!have_uuid && getrandom(o.uuid, 16, 0) != 16)
        return 8;
    if (!have_uuid) {
        o.uuid[6] = (uint8_t)((o.uuid[6] & 0x0F) | 0x40); // RFC 4122 version 4
        o.uuid[8] = (uint8_t)((o.uuid[8] & 0x3F) | 0x80);
    }
    if (fixed) {
        memset(o.hash_seed, 0, 16);
        o.time = 1735689600; // 2025-01-01
    } else if (getrandom(o.hash_seed, 16, 0) != 16)
        return 8;
    fdev d;
    int r = fdev_open(&d, path, true, size);
    if (r < 0) {
        fprintf(stderr, "mkfs.lumenfs: %s: %s\n", path, strerror(-r));
        return 8;
    }
    lfs_bdev b = fdev_bdev(&d);
    if ((r = lfs_mkfs(&b, &o)) < 0) {
        fprintf(stderr, "mkfs.lumenfs: %s: %s\n", path, lfs_strerror(r));
        return 8;
    }
    if (!quiet) {
        lfs_fs *fs;
        if (lfs_mount(&b, LFS_MOUNT_RDONLY, &fs, NULL) == 0) {
            const lfs_super *sb = lfs_superblock(fs);
            lfs_statfs st;
            lfs_stat_fs(fs, &st);
            printf("LumenFS %u.%u on %s: %llu blocks (%llu MiB), %u groups, %llu inodes, journal %u blocks\n",
                   sb->version_major, sb->version_minor, path, (unsigned long long)sb->block_count,
                   (unsigned long long)(sb->block_count * LFS_BLOCK_SIZE >> 20), sb->group_count,
                   (unsigned long long)sb->inode_count, sb->journal_blocks);
            printf("UUID ");
            for (int i = 0; i < 16; i++)
                printf("%02x%s", sb->uuid[i], i == 3 || i == 5 || i == 7 || i == 9 ? "-" : "");
            printf("  label \"%s\"  data=%s\n", sb->label, sb->default_data_mode ? "journal" : "ordered");
            lfs_unmount(fs);
        }
    }
    close(d.fd);
    return 0;
}
