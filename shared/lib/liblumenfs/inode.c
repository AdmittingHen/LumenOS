// SPDX-License-Identifier: MIT
// Inode table I/O, timestamps, open counts, eviction.
#include "lfs_internal.h"

static int itable_loc(lfs_fs *fs, uint64_t ino, uint64_t *blk, uint32_t *off)
{
    if (ino < 1 || ino > fs->sb.inode_count)
        return -EINVAL;
    uint32_t ipg = fs->sb.inodes_per_group;
    uint32_t g = (uint32_t)((ino - 1) / ipg), idx = (uint32_t)((ino - 1) % ipg);
    *blk = fs->gd[g].inode_table + idx / LFS_INODES_PER_BLOCK;
    *off = (idx % LFS_INODES_PER_BLOCK) * LFS_INODE_SIZE;
    return 0;
}

int lfs_iget_raw(lfs_fs *fs, uint64_t ino, lfs_inode *in, bool *csum_ok)
{
    uint64_t blk;
    uint32_t off;
    int r = itable_loc(fs, ino, &blk, &off);
    if (r < 0)
        return r;
    lfs_buf *b;
    if ((r = lfs_bread(fs, blk, BK_RAW, &b)) < 0)
        return r;
    memcpy(in, b->data + off, sizeof(*in));
    lfs_brelse(fs, b);
    static const lfs_inode zero;
    // A never-used slot is all zeros (mkfs zeroes the tables); anything else must carry a valid checksum.
    *csum_ok = !memcmp(in, &zero, sizeof(zero)) || in->csum == lfs_inode_csum(&fs->sb, ino, in);
    return 0;
}

int lfs_iget(lfs_fs *fs, uint64_t ino, lfs_inode *in)
{
    bool ok;
    int r = lfs_iget_raw(fs, ino, in, &ok);
    if (r < 0)
        return r == -EINVAL ? -ENOENT : r;
    if (!ok)
        return lfs_fail(fs, -EUCLEAN);
    if (in->mode == 0)
        return -ENOENT;
    return 0;
}

int lfs_iput(lfs_fs *fs, uint64_t ino, lfs_inode *in)
{
    uint64_t blk;
    uint32_t off;
    int r = itable_loc(fs, ino, &blk, &off);
    if (r < 0)
        return r;
    lfs_buf *b;
    if ((r = lfs_bread(fs, blk, BK_RAW, &b)) < 0)
        return r;
    in->csum = lfs_inode_csum(&fs->sb, ino, in);
    memcpy(b->data + off, in, sizeof(*in));
    lfs_bdirty(fs, b);
    lfs_brelse(fs, b);
    return 0;
}

void lfs_touch(lfs_fs *fs, lfs_inode *in, bool a, bool m, bool c)
{
    int64_t s;
    uint32_t ns;
    lfs_now(fs, &s, &ns);
    if (a) {
        in->atime = s;
        in->atime_ns = ns;
    }
    if (m) {
        in->mtime = s;
        in->mtime_ns = ns;
    }
    if (c) {
        in->ctime = s;
        in->ctime_ns = ns;
    }
}

unsigned lfs_mode_dt(uint32_t mode)
{
    switch (mode & S_IFMT_) {
    case S_IFREG_: return LFS_DT_REG;
    case S_IFDIR_: return LFS_DT_DIR;
    case S_IFLNK_: return LFS_DT_LNK;
    case S_IFCHR_: return LFS_DT_CHR;
    case S_IFBLK_: return LFS_DT_BLK;
    case S_IFIFO_: return LFS_DT_FIFO;
    case S_IFSOCK_: return LFS_DT_SOCK;
    }
    return LFS_DT_UNKNOWN;
}

/* ---------------- open counts ---------------- */

static lfs_open_ent *open_find(lfs_fs *fs, uint64_t ino)
{
    for (size_t i = 0; i < fs->nopen; i++)
        if (fs->open[i].ino == ino)
            return &fs->open[i];
    return NULL;
}

uint32_t lfs_open_count(lfs_fs *fs, uint64_t ino)
{
    lfs_open_ent *e = open_find(fs, ino);
    return e ? e->count : 0;
}

int lfs_open(lfs_fs *fs, uint64_t ino)
{
    lfs_inode in;
    int r = lfs_iget(fs, ino, &in);
    if (r < 0)
        return r;
    lfs_open_ent *e = open_find(fs, ino);
    if (e) {
        e->count++;
        return 0;
    }
    if (fs->nopen == fs->capopen) {
        size_t cap = fs->capopen ? fs->capopen * 2 : 16;
        lfs_open_ent *p = realloc(fs->open, cap * sizeof(*p));
        if (!p)
            return -ENOMEM;
        fs->open = p;
        fs->capopen = cap;
    }
    fs->open[fs->nopen++] = (lfs_open_ent){ ino, 1 };
    return 0;
}

int lfs_release(lfs_fs *fs, uint64_t ino)
{
    lfs_open_ent *e = open_find(fs, ino);
    if (!e)
        return -EINVAL;
    if (--e->count)
        return 0;
    *e = fs->open[--fs->nopen];
    if (fs->rdonly)
        return 0;
    lfs_inode in;
    int r = lfs_iget(fs, ino, &in);
    if (r < 0)
        return r == -ENOENT ? 0 : r;
    if (in.links == 0) { // the last reference to an unlinked file: it is on the orphan list; free it now
        fs->privileged++;
        if ((r = lfs_inode_evict(fs, ino)) == 0) {
            r = lfs_orphan_remove(fs, ino, 'd');
            if (r == -ENOENT)
                r = 0;
        }
        fs->privileged--;
        return r;
    }
    return 0;
}

/* ---------------- eviction ---------------- */

int lfs_inode_evict(lfs_fs *fs, uint64_t ino)
{
    lfs_inode in;
    int r = lfs_iget(fs, ino, &in);
    if (r < 0)
        return r;
    bool dir = IS_DIR(in.mode);
    if (dir) {
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0 || (r = lfs_dir_free_all(fs, ino, &in)) < 0)
            return r;
    } else if (in.flags & LFS_IFL_EXTENTS) {
        // Free from the end, one extent per step, so each step fits a transaction. The inode is written after each
        // step, so a crash leaves a consistent, shorter file (and the orphan entry finishes the job at mount).
        for (;;) {
            lfs_extent e;
            if ((r = lfs_ext_last(fs, &in, &e)) < 0)
                return r;
            if (r == 0)
                break;
            uint64_t end = (uint64_t)e.logical + (e.len & LFS_EXT_MAX_LEN);
            uint64_t start = end - e.logical > 16384 ? end - 16384 : e.logical; // ≤ 3 bitmap blocks per step
            if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
                return r;
            if ((r = lfs_ext_remove(fs, ino, &in, (uint32_t)start, end - start, true)) < 0)
                return r;
            if ((r = lfs_iput(fs, ino, &in)) < 0)
                return r;
        }
    }
    if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
        return r;
    if ((r = lfs_xattr_free_all(fs, ino, &in)) < 0)
        return r;
    uint32_t gen = in.generation;
    memset(&in, 0, sizeof(in));
    in.generation = gen; // kept so the next user of this inode number gets a newer generation
    if ((r = lfs_iput(fs, ino, &in)) < 0)
        return r;
    return lfs_ifree(fs, ino, dir);
}
