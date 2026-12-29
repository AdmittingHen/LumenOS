// SPDX-License-Identifier: MIT
// Corrupted LumenFS images (PLAN.md §5.8): fsck must never crash or hang, mounting and reading a damaged volume must
// never crash (the Core kernel driver uses this library), and fsck's repair must leave a volume that checks clean.
// Input: a list of 5-byte patches (le32 offset, value) applied to a populated 4 MiB seed image.
#include <lumen/lumenfs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOCKS 1024u
#define BS LFS_BLOCK_SIZE
#define S_IFREG_ 0100000u
#define S_IFCHR_ 0020000u

static uint8_t *seed, *img;
static uint32_t meta[BLOCKS], nmeta; /* blocks worth corrupting: fixed metadata and checksummed tree blocks */
static uint8_t touched[BLOCKS];
static int64_t clock_;

static int f_read(void *ctx, uint64_t b, uint32_t n, void *buf)
{
    (void)ctx;
    if (b + n > BLOCKS)
        return -5;
    memcpy(buf, img + b * BS, (size_t)n * BS);
    return 0;
}

static int f_write(void *ctx, uint64_t b, uint32_t n, const void *buf)
{
    (void)ctx;
    if (b + n > BLOCKS)
        return -5;
    memcpy(img + b * BS, buf, (size_t)n * BS);
    for (uint32_t i = 0; i < n; i++)
        touched[b + i] = 1;
    return 0;
}

static int f_flush(void *ctx)
{
    (void)ctx;
    return 0;
}

static void f_now(void *ctx, int64_t *s, uint32_t *ns)
{
    (void)ctx;
    *s = 1700000000 + clock_++;
    *ns = 0;
}

static lfs_bdev dev = { NULL, BLOCKS, f_read, f_write, f_flush, f_now };

static void build_seed(void)
{
    img = calloc(BLOCKS, BS);
    lfs_mkfs_opts o;
    memset(&o, 0, sizeof(o));
    for (int i = 0; i < 16; i++) {
        o.uuid[i] = (uint8_t)(i * 17 + 1);
        o.hash_seed[i] = (uint8_t)(i * 29 + 3);
    }
    o.label = "fuzz";
    if (lfs_mkfs(&dev, &o) != 0)
        abort();
    lfs_fs *fs;
    if (lfs_mount(&dev, 0, &fs, NULL) != 0)
        abort();
    uint64_t d, sub, f, x;
    lfs_mkdir(fs, LFS_ROOT_INO, "dir", 0755, 0, 0, &d);
    lfs_mkdir(fs, d, "sub", 0755, 0, 0, &sub);
    static uint8_t data[300000];
    for (size_t i = 0; i < sizeof(data); i++)
        data[i] = (uint8_t)(i * 31);
    char name[32];
    for (int i = 0; i < 400; i++) { // a two-level directory and many small files
        snprintf(name, sizeof(name), "file-%03d", i);
        if (lfs_create(fs, i % 2 ? d : sub, name, S_IFREG_ | 0644, 0, 0, 0, &f) == 0 && i % 25 == 0)
            lfs_write(fs, f, (uint64_t)i * 4096, data, (size_t)(1000 + i * 37));
    }
    lfs_create(fs, LFS_ROOT_INO, "big", S_IFREG_ | 0644, 0, 0, 0, &f);
    for (int i = 0; i < 300; i++) // fragmented: a multi-level extent tree
        lfs_write(fs, f, (uint64_t)i * 8192, data, 4096);
    lfs_create(fs, LFS_ROOT_INO, "small", S_IFREG_ | 0644, 0, 0, 0, &f);
    lfs_write(fs, f, 0, "inline", 6);
    lfs_setxattr(fs, f, "user.tag", "v", 1, 0);
    lfs_setxattr(fs, f, "security.big", data, 1500, 0);
    lfs_symlink(fs, LFS_ROOT_INO, "link", "/dir/sub", 0, 0, NULL);
    lfs_create(fs, LFS_ROOT_INO, "tty", S_IFCHR_ | 0600, 0, 0, 1, NULL);
    lfs_link(fs, f, d, "hard");
    lfs_create(fs, LFS_ROOT_INO, "orphan", S_IFREG_ | 0644, 0, 0, 0, &x);
    lfs_write(fs, x, 0, data, 20000);
    lfs_open(fs, x);
    lfs_unlink(fs, LFS_ROOT_INO, "orphan"); // stays on the orphan list (never released)
    lfs_unmount(fs);
    seed = malloc((size_t)BLOCKS * BS);
    memcpy(seed, img, (size_t)BLOCKS * BS);
    lfs_super sb;
    memcpy(&sb, seed + LFS_SUPER_OFFSET, sizeof(sb));
    lfs_layout l = lfs_group_layout(&sb, 0);
    for (uint32_t b = 0; b < BLOCKS; b++) {
        bool fixed = b < l.inode_table + l.inode_table_blocks || b == sb.journal_start || b == BLOCKS - 1;
        // a block whose trailer verifies as a LumenFS checksum for its own location is a tree/xattr/journal node
        uint8_t buf[16 + 8 + BS];
        memcpy(buf, sb.uuid, 16);
        for (int i = 0; i < 8; i++)
            buf[16 + i] = (uint8_t)((uint64_t)b >> (8 * i));
        memcpy(buf + 24, seed + (size_t)b * BS, BS);
        uint32_t stored;
        memcpy(&stored, buf + 24 + LFS_BLOCK_CSUM_OFF, 4);
        memset(buf + 24 + LFS_BLOCK_CSUM_OFF, 0, 4);
        bool node = stored && lfs_crc32c(0, buf, sizeof(buf)) == stored;
        if (fixed || node)
            meta[nmeta++] = b;
    }
}

typedef struct walk {
    lfs_fs *fs;
    int depth;
    long budget;
} walk;

static int walk_cb(void *ctx, const char *name, size_t len, uint64_t ino, unsigned type, uint64_t next);

static void walk_dir(walk *w, uint64_t dir)
{
    if (w->depth > 12 || w->budget <= 0)
        return;
    w->depth++;
    lfs_readdir(w->fs, dir, 2, walk_cb, w);
    w->depth--;
}

static int walk_cb(void *ctx, const char *name, size_t len, uint64_t ino, unsigned type, uint64_t next)
{
    (void)name;
    (void)len;
    (void)next;
    walk *w = ctx;
    if (--w->budget <= 0)
        return 1;
    static uint8_t buf[65536];
    lfs_stat st;
    if (lfs_getattr(w->fs, ino, &st) != 0)
        return 0;
    uint64_t x;
    lfs_lookup(w->fs, ino, "..", &x);
    if (type == 4)
        walk_dir(w, ino);
    else {
        for (uint64_t off = 0; off < st.size && off < (1u << 20); off += sizeof(buf))
            if (lfs_read(w->fs, ino, off, buf, sizeof(buf)) <= 0)
                break;
        char t[4096];
        lfs_readlink(w->fs, ino, t, sizeof(t));
        lfs_listxattr(w->fs, ino, t, sizeof(t));
        lfs_getxattr(w->fs, ino, "security.big", buf, sizeof(buf));
        lfs_seek_data(w->fs, ino, 0, true);
    }
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (!seed)
        build_seed();
    if (size > 5 * 64)
        return 0;
    // patch
    for (size_t i = 0; i + 5 <= size; i += 5) {
        uint32_t off;
        memcpy(&off, data + i, 4);
        uint32_t blk = (off & 1) ? meta[(off >> 1) % nmeta] : (off >> 1) % BLOCKS; // mostly metadata
        uint32_t at = (off >> 12) % BS;
        img[(size_t)blk * BS + at] = data[i + 4];
        touched[blk] = 1;
    }
    lfs_fsck_report rep;
    lfs_fsck(&dev, 0, NULL, NULL, &rep); // check only: must not crash
    lfs_fs *fs;
    if (lfs_mount(&dev, LFS_MOUNT_RDONLY, &fs, NULL) == 0) { // read-only use of a damaged volume
        walk w = { fs, 0, 3000 };
        walk_dir(&w, LFS_ROOT_INO);
        lfs_unmount(fs);
    }
    if (lfs_mount(&dev, 0, &fs, NULL) == 0) { // read-write: replay, orphans, then some changes
        walk w = { fs, 0, 3000 };
        walk_dir(&w, LFS_ROOT_INO);
        uint64_t f;
        if (lfs_create(fs, LFS_ROOT_INO, "new", S_IFREG_ | 0644, 0, 0, 0, &f) == 0)
            lfs_write(fs, f, 0, data, size);
        lfs_unlink(fs, LFS_ROOT_INO, "small");
        lfs_rename(fs, LFS_ROOT_INO, "big", LFS_ROOT_INO, "big2", 0);
        lfs_unmount(fs);
    }
    // repair, then the volume must check clean
    int r = lfs_fsck(&dev, LFS_FSCK_REPAIR, NULL, NULL, &rep);
    if (r == 0) {
        lfs_fsck_report after;
        if (lfs_fsck(&dev, 0, NULL, NULL, &after) != 0 || after.errors) {
            fprintf(stderr, "repair did not converge: %u errors remain\n", after.errors);
            abort();
        }
    }
    // restore the seed image
    for (uint32_t b = 0; b < BLOCKS; b++)
        if (touched[b]) {
            memcpy(img + (size_t)b * BS, seed + (size_t)b * BS, BS);
            touched[b] = 0;
        }
    return 0;
}
