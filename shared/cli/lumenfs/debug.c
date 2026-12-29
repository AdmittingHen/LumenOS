// SPDX-License-Identifier: MIT
// lumenfs-debug — inspect a LumenFS volume: summary, inodes, directories, extents, raw blocks, and --annotate (the
// annotated hexdump used by docs/lumenfs-format.md §12).
#include "bdev_file.h"

#include <inttypes.h>

static fdev D;
static lfs_bdev B;

static void hexdump(const uint8_t *p, size_t len, uint64_t base)
{
    for (size_t i = 0; i < len; i += 16) {
        printf("%08" PRIx64 "  ", base + i);
        for (size_t k = 0; k < 16; k++) {
            if (k < len - i)
                printf("%02x", p[i + k]);
            else
                printf("  ");
            printf(k == 7 ? "  " : " ");
        }
        printf(" |");
        for (size_t k = 0; k < 16 && i + k < len; k++)
            putchar(p[i + k] >= 32 && p[i + k] < 127 ? p[i + k] : '.');
        printf("|\n");
    }
}

typedef struct field {
    unsigned off, size;
    const char *name;
} field;

static void annotate(const uint8_t *p, const field *f, size_t n, uint64_t base)
{
    for (size_t i = 0; i < n; i++) {
        printf("  %04x  %-22s ", f[i].off, f[i].name);
        for (unsigned k = 0; k < f[i].size && k < 16; k++)
            printf("%02x", p[f[i].off + k]);
        if (f[i].size > 16)
            printf("…");
        uint64_t v = 0;
        if (f[i].size <= 8) {
            for (unsigned k = 0; k < f[i].size; k++)
                v |= (uint64_t)p[f[i].off + k] << (8 * k);
            printf("  = %" PRIu64, v);
        }
        printf("\n");
    }
    (void)base;
}

static int read_block(uint64_t b, uint8_t *buf) { return B.read(B.ctx, b, 1, buf); }

static void cmd_annotate(void)
{
    uint8_t blk[LFS_BLOCK_SIZE];
    read_block(0, blk);
    lfs_super sb;
    memcpy(&sb, blk + LFS_SUPER_OFFSET, sizeof(sb));
    printf("== Superblock: block 0, bytes 1024..2047 (backup: block %" PRIu64 ") ==\n", sb.block_count - 1);
    hexdump(blk + LFS_SUPER_OFFSET, 256, LFS_SUPER_OFFSET);
    printf("  …(bytes 256..1019 of the superblock are reserved, zero)\n");
    hexdump(blk + LFS_SUPER_OFFSET + 1008, 16, LFS_SUPER_OFFSET + 1008);
    static const field sf[] = {
        { 0, 8, "magic \"LUMENFS\\0\"" }, { 8, 2, "version_major" }, { 10, 2, "version_minor" },
        { 12, 4, "block_size" }, { 16, 8, "block_count" }, { 24, 8, "inode_count" }, { 32, 8, "free_blocks" },
        { 40, 8, "free_inodes" }, { 48, 4, "blocks_per_group" }, { 52, 4, "inodes_per_group" },
        { 56, 4, "group_count" }, { 60, 4, "gdt_blocks" }, { 64, 8, "journal_start" }, { 72, 4, "journal_blocks" },
        { 76, 4, "feature_compat" }, { 80, 4, "feature_ro_compat" }, { 84, 4, "feature_incompat" },
        { 88, 16, "uuid" }, { 104, 64, "label" }, { 168, 16, "hash_seed" }, { 184, 8, "mkfs_time" },
        { 192, 8, "mount_time" }, { 200, 8, "write_time" }, { 208, 4, "mount_count" }, { 212, 4, "state" },
        { 216, 4, "default_data_mode" }, { 220, 4, "next_generation" }, { 224, 8, "root_ino" },
        { 232, 8, "orphan_ino" }, { 1020, 4, "csum (crc32c)" },
    };
    annotate(blk + LFS_SUPER_OFFSET, sf, sizeof(sf) / sizeof(sf[0]), LFS_SUPER_OFFSET);

    read_block(1, blk);
    printf("\n== Group descriptor 0: block 1, bytes 0..63 ==\n");
    hexdump(blk, 64, LFS_BLOCK_SIZE);
    static const field gf[] = {
        { 0, 8, "block_bitmap" }, { 8, 8, "inode_bitmap" }, { 16, 8, "inode_table" }, { 24, 4, "free_blocks" },
        { 28, 4, "free_inodes" }, { 32, 4, "dirs" }, { 36, 4, "flags" }, { 40, 4, "block_bitmap_csum" },
        { 44, 4, "inode_bitmap_csum" }, { 60, 4, "csum" },
    };
    annotate(blk, gf, sizeof(gf) / sizeof(gf[0]), 0);
    lfs_group_desc gd;
    memcpy(&gd, blk, sizeof(gd));

    read_block(gd.block_bitmap, blk);
    printf("\n== Block bitmap of group 0: block %" PRIu64 " (first 32 bytes; bit i = block i) ==\n", gd.block_bitmap);
    hexdump(blk, 32, gd.block_bitmap * LFS_BLOCK_SIZE);
    read_block(gd.inode_bitmap, blk);
    printf("\n== Inode bitmap of group 0: block %" PRIu64 " (first 16 bytes: inodes 1-10 reserved) ==\n",
           gd.inode_bitmap);
    hexdump(blk, 16, gd.inode_bitmap * LFS_BLOCK_SIZE);

    read_block(gd.inode_table, blk);
    printf("\n== Inode 2 (root directory): block %" PRIu64 ", bytes 256..511 ==\n", gd.inode_table);
    hexdump(blk + 256, 256, gd.inode_table * LFS_BLOCK_SIZE + 256);
    static const field inf[] = {
        { 0, 2, "mode (040755)" }, { 2, 2, "links" }, { 4, 4, "uid" }, { 8, 4, "gid" },
        { 12, 4, "flags (4 = DIR_BTREE)" }, { 16, 8, "size" }, { 24, 8, "blocks" }, { 32, 8, "atime" },
        { 40, 8, "mtime" }, { 48, 8, "ctime" }, { 56, 8, "btime" }, { 80, 4, "generation" }, { 84, 4, "rdev" },
        { 88, 8, "xattr_block" }, { 96, 8, "data: dir root block (0 = empty)" }, { 104, 8, "data: parent (..)" },
        { 112, 8, "data: entries" }, { 120, 4, "data: depth" }, { 252, 4, "csum" },
    };
    annotate(blk + 256, inf, sizeof(inf) / sizeof(inf[0]), 0);

    read_block(sb.journal_start, blk);
    printf("\n== Journal superblock: block %" PRIu64 " ==\n", sb.journal_start);
    hexdump(blk, 32, sb.journal_start * LFS_BLOCK_SIZE);
    hexdump(blk + 4080, 16, sb.journal_start * LFS_BLOCK_SIZE + 4080);
    static const field jf[] = {
        { 0, 4, "magic \"LJSB\"" }, { 4, 4, "version" }, { 8, 8, "tail_seq" }, { 16, 4, "tail" },
        { 20, 4, "blocks" }, { 4092, 4, "csum" },
    };
    annotate(blk, jf, sizeof(jf) / sizeof(jf[0]), 0);
}

static void print_inode(lfs_fs *fs, uint64_t ino)
{
    lfs_stat st;
    int r = lfs_getattr(fs, ino, &st);
    if (r < 0) {
        printf("inode %" PRIu64 ": %s\n", ino, lfs_strerror(r));
        return;
    }
    printf("inode %" PRIu64 "  mode %06o  links %u  uid %u  gid %u  size %" PRIu64 "  blocks(512) %" PRIu64
           "  generation %u\n  atime %" PRId64 ".%09u  mtime %" PRId64 ".%09u  ctime %" PRId64 ".%09u  btime %" PRId64
           ".%09u\n",
           ino, st.mode, st.links, st.uid, st.gid, st.size, st.blocks, st.generation, st.atime, st.atime_ns, st.mtime,
           st.mtime_ns, st.ctime, st.ctime_ns, st.btime, st.btime_ns);
    char list[4096];
    long long n = lfs_listxattr(fs, ino, list, sizeof(list));
    for (long long o = 0; n > 0 && o < n; o += (long long)strlen(list + o) + 1)
        printf("  xattr %s\n", list + o);
}

static int ls_cb(void *ctx, const char *name, size_t len, uint64_t ino, unsigned type, uint64_t next)
{
    (void)ctx;
    static const char t[] = "?pc?d?b?-?l?s";
    printf("  %c %10" PRIu64 "  %.*s   (cookie %016" PRIx64 ")\n", type < sizeof(t) ? t[type] : '?', ino, (int)len,
           name, next);
    return 0;
}

static int resolve(lfs_fs *fs, const char *arg, uint64_t *ino)
{
    if (arg[0] == '#') {
        *ino = strtoull(arg + 1, NULL, 10);
        return 0;
    }
    return lfs_resolve(fs, arg, ino);
}

int main(int argc, char **argv)
{
    bool ann = argc > 1 && !strcmp(argv[1], "--annotate");
    int a = ann ? 2 : 1;
    if (argc <= a) {
        fprintf(stderr, "usage: lumenfs-debug [--annotate] image [stat|ls PATH|#INO] [block N]\n");
        return 2;
    }
    int r = fdev_open(&D, argv[a], false, 0);
    if (r < 0) {
        fprintf(stderr, "lumenfs-debug: %s: %s\n", argv[a], strerror(-r));
        return 1;
    }
    B = fdev_bdev(&D);
    if (ann) {
        cmd_annotate();
        return 0;
    }
    if (argc > a + 2 && !strcmp(argv[a + 1], "block")) {
        uint8_t blk[LFS_BLOCK_SIZE];
        uint64_t n = strtoull(argv[a + 2], NULL, 10);
        if (n >= D.blocks || read_block(n, blk) < 0)
            return 1;
        hexdump(blk, LFS_BLOCK_SIZE, n * LFS_BLOCK_SIZE);
        return 0;
    }
    lfs_fs *fs;
    if ((r = lfs_mount(&B, LFS_MOUNT_RDONLY, &fs, NULL)) < 0) {
        fprintf(stderr, "lumenfs-debug: %s: %s (fsck.lumenfs may help)\n", argv[a], lfs_strerror(r));
        return 1;
    }
    const lfs_super *sb = lfs_superblock(fs);
    if (argc == a + 1) {
        lfs_statfs st;
        lfs_stat_fs(fs, &st);
        printf("LumenFS %u.%u \"%s\": %" PRIu64 " blocks (%" PRIu64 " free), %" PRIu64 " inodes (%" PRIu64
               " free), %u groups of %u blocks / %u inodes, journal %u blocks at %" PRIu64 "\n",
               sb->version_major, sb->version_minor, sb->label, sb->block_count, st.free_blocks, sb->inode_count,
               st.free_inodes, sb->group_count, sb->blocks_per_group, sb->inodes_per_group, sb->journal_blocks,
               sb->journal_start);
        for (uint32_t g = 0; g < sb->group_count && g < 64; g++) {
            lfs_layout l = lfs_group_layout(sb, g);
            printf("  group %u: blocks %" PRIu64 "-%" PRIu64 ", bitmaps %" PRIu64 "/%" PRIu64 ", inode table %" PRIu64
                   " (+%u), data from %" PRIu64 "\n",
                   g, l.start, l.start + l.blocks - 1, l.block_bitmap, l.inode_bitmap, l.inode_table,
                   l.inode_table_blocks, l.data_start);
        }
    } else {
        const char *cmd = argv[a + 1], *arg = argc > a + 2 ? argv[a + 2] : "/";
        uint64_t ino;
        if ((r = resolve(fs, arg, &ino)) < 0)
            fprintf(stderr, "lumenfs-debug: %s: %s\n", arg, lfs_strerror(r));
        else if (!strcmp(cmd, "stat"))
            print_inode(fs, ino);
        else if (!strcmp(cmd, "ls")) {
            print_inode(fs, ino);
            lfs_readdir(fs, ino, 0, ls_cb, NULL);
        } else
            fprintf(stderr, "lumenfs-debug: unknown command %s\n", cmd);
    }
    lfs_unmount(fs);
    return r < 0 ? 1 : 0;
}
