// SPDX-License-Identifier: MIT
// Block and inode allocation from the group bitmaps.
#include "lfs_internal.h"

static inline bool bit(const uint8_t *m, uint32_t i) { return m[i >> 3] >> (i & 7) & 1; }
static inline void bset(uint8_t *m, uint32_t i) { m[i >> 3] |= (uint8_t)(1u << (i & 7)); }
static inline void bclr(uint8_t *m, uint32_t i) { m[i >> 3] &= (uint8_t)~(1u << (i & 7)); }

static int bitmap_get(lfs_fs *fs, uint32_t g, bool inode, lfs_buf **out)
{
    uint64_t blk = inode ? fs->gd[g].inode_bitmap : fs->gd[g].block_bitmap;
    lfs_buf *b;
    int r = lfs_bread(fs, blk, inode ? BK_IBITMAP : BK_BBITMAP, &b);
    if (r < 0)
        return r;
    b->group = g;
    if (!b->dirty) { // committed state: the checksum in the descriptor must match
        uint32_t want = inode ? fs->gd[g].inode_bitmap_csum : fs->gd[g].block_bitmap_csum;
        if (lfs_bitmap_csum(fs, blk, b->data) != want) {
            lfs_brelse(fs, b);
            return lfs_fail(fs, -EUCLEAN);
        }
    }
    *out = b;
    return 0;
}

void lfs_committed_reset(lfs_fs *fs)
{
    for (uint32_t g = 0; g < fs->sb.group_count; g++) {
        free(fs->committed[g]);
        fs->committed[g] = NULL;
    }
}

static bool usable(lfs_fs *fs, uint32_t g, const uint8_t *map, uint32_t i)
{
    if (bit(map, i))
        return false;
    return !fs->committed[g] || !bit(fs->committed[g], i); // freed in this transaction: not yet reusable
}

int lfs_balloc(lfs_fs *fs, uint64_t goal, uint32_t want, uint64_t *start, uint32_t *got)
{
    if (want == 0)
        return -EINVAL;
    if (!fs->privileged) { // ordinary allocations leave the reserve alone
        if (fs->free_total <= fs->reserve)
            return -ENOSPC;
        if (want > fs->free_total - fs->reserve)
            want = (uint32_t)(fs->free_total - fs->reserve);
    }
    uint32_t ng = fs->sb.group_count;
    if (goal >= fs->sb.block_count)
        goal = 0;
    uint32_t g0 = (uint32_t)(goal / fs->sb.blocks_per_group);
    for (uint32_t k = 0; k < ng; k++) {
        uint32_t g = (g0 + k) % ng;
        if (fs->gd[g].free_blocks == 0)
            continue;
        lfs_layout l = lfs_group_layout(&fs->sb, g);
        lfs_buf *b;
        int r = bitmap_get(fs, g, false, &b);
        if (r < 0)
            return r;
        uint32_t first = (uint32_t)(l.data_start - l.start);
        uint32_t from = first;
        if (k == 0 && goal > l.start + first)
            from = (uint32_t)(goal - l.start);
        for (int pass = 0; pass < 2; pass++) {
            uint32_t lo = pass == 0 ? from : first, hi = pass == 0 ? (uint32_t)l.blocks : from;
            for (uint32_t i = lo; i < hi; i++) {
                if (!usable(fs, g, b->data, i)) {
                    // skip whole bytes of used blocks quickly
                    if ((i & 7) == 0 && b->data[i >> 3] == 0xFF && i + 8 <= hi)
                        i += 7;
                    continue;
                }
                uint32_t n = 1;
                while (n < want && i + n < l.blocks && usable(fs, g, b->data, i + n))
                    n++;
                for (uint32_t j = 0; j < n; j++)
                    bset(b->data, i + j);
                lfs_bdirty(fs, b);
                lfs_brelse(fs, b);
                fs->gd[g].free_blocks -= n;
                fs->free_total -= n;
                fs->gd_dirty[g] = 1;
                *start = l.start + i;
                *got = n;
                return 0;
            }
        }
        lfs_brelse(fs, b);
    }
    return -ENOSPC;
}

int lfs_bfree(lfs_fs *fs, uint64_t start, uint64_t count)
{
    while (count) {
        if (start >= fs->sb.block_count)
            return lfs_fail(fs, -EUCLEAN);
        uint32_t g = (uint32_t)(start / fs->sb.blocks_per_group);
        lfs_layout l = lfs_group_layout(&fs->sb, g);
        uint32_t i = (uint32_t)(start - l.start);
        if (start < l.data_start)
            return lfs_fail(fs, -EUCLEAN); // freeing fixed metadata
        uint32_t n = lfs_min32(count, l.blocks - i);
        lfs_buf *b;
        int r = bitmap_get(fs, g, false, &b);
        if (r < 0)
            return r;
        if (!fs->committed[g]) {
            fs->committed[g] = malloc(LFS_BLOCK_SIZE);
            if (!fs->committed[g]) {
                lfs_brelse(fs, b);
                return -ENOMEM;
            }
            memcpy(fs->committed[g], b->data, LFS_BLOCK_SIZE);
        }
        for (uint32_t j = 0; j < n; j++) {
            if (!bit(b->data, i + j)) {
                lfs_brelse(fs, b);
                return lfs_fail(fs, -EUCLEAN); // double free
            }
            bclr(b->data, i + j);
            lfs_bforget(fs, start + j);
        }
        lfs_bdirty(fs, b);
        lfs_brelse(fs, b);
        fs->gd[g].free_blocks += n;
        fs->free_total += n;
        fs->gd_dirty[g] = 1;
        start += n;
        count -= n;
    }
    return 0;
}

uint64_t lfs_space_avail(lfs_fs *fs)
{
    return fs->privileged ? fs->free_total : fs->free_total > fs->reserve ? fs->free_total - fs->reserve : 0;
}

bool lfs_space_for(lfs_fs *fs, uint64_t n) { return lfs_space_avail(fs) >= n; }

bool lfs_block_in_use(lfs_fs *fs, uint64_t blk)
{
    uint32_t g = (uint32_t)(blk / fs->sb.blocks_per_group);
    lfs_buf *b;
    if (g >= fs->sb.group_count || bitmap_get(fs, g, false, &b) < 0)
        return true;
    bool used = bit(b->data, (uint32_t)(blk - (uint64_t)g * fs->sb.blocks_per_group));
    lfs_brelse(fs, b);
    return used;
}

int lfs_ialloc(lfs_fs *fs, uint64_t parent, bool dir, uint64_t *ino)
{
    uint32_t ng = fs->sb.group_count, ipg = fs->sb.inodes_per_group;
    uint32_t g0;
    if (dir) { // spread directories: the next group (round-robin) with free inodes and above-average free space
        uint64_t avg = fs->sb.free_blocks / ng;
        g0 = fs->alloc_rotor % ng;
        for (uint32_t k = 0; k < ng; k++) {
            uint32_t g = (fs->alloc_rotor + k) % ng;
            if (fs->gd[g].free_inodes && fs->gd[g].free_blocks >= avg) {
                g0 = g;
                break;
            }
        }
        fs->alloc_rotor = g0 + 1;
    } else
        g0 = parent ? (uint32_t)((parent - 1) / ipg) % ng : 0;
    for (uint32_t k = 0; k < ng; k++) {
        uint32_t g = (g0 + k) % ng;
        if (!fs->gd[g].free_inodes)
            continue;
        lfs_buf *b;
        int r = bitmap_get(fs, g, true, &b);
        if (r < 0)
            return r;
        for (uint32_t i = 0; i < ipg; i++) {
            if (bit(b->data, i))
                continue;
            uint64_t n = (uint64_t)g * ipg + i + 1;
            if (n < LFS_FIRST_INO) { // reserved inodes are always marked used; a clear bit is corruption
                lfs_brelse(fs, b);
                return lfs_fail(fs, -EUCLEAN);
            }
            bset(b->data, i);
            lfs_bdirty(fs, b);
            lfs_brelse(fs, b);
            fs->gd[g].free_inodes--;
            if (dir)
                fs->gd[g].dirs++;
            fs->gd_dirty[g] = 1;
            *ino = n;
            return 0;
        }
        lfs_brelse(fs, b);
        return lfs_fail(fs, -EUCLEAN); // descriptor said free inodes exist
    }
    return -ENOSPC;
}

int lfs_ifree(lfs_fs *fs, uint64_t ino, bool dir)
{
    uint32_t ipg = fs->sb.inodes_per_group;
    if (ino < LFS_FIRST_INO || ino > fs->sb.inode_count)
        return lfs_fail(fs, -EUCLEAN);
    uint32_t g = (uint32_t)((ino - 1) / ipg), i = (uint32_t)((ino - 1) % ipg);
    lfs_buf *b;
    int r = bitmap_get(fs, g, true, &b);
    if (r < 0)
        return r;
    if (!bit(b->data, i)) {
        lfs_brelse(fs, b);
        return lfs_fail(fs, -EUCLEAN);
    }
    bclr(b->data, i);
    lfs_bdirty(fs, b);
    lfs_brelse(fs, b);
    fs->gd[g].free_inodes++;
    if (dir && fs->gd[g].dirs)
        fs->gd[g].dirs--;
    fs->gd_dirty[g] = 1;
    return 0;
}
