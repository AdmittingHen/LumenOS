// SPDX-License-Identifier: MIT
// File data: inline data, reads, writes, truncate, fallocate, SEEK_DATA/HOLE, attributes.
#include "lfs_internal.h"

#define MAX_FILE_BYTES ((uint64_t)UINT32_MAX * LFS_BLOCK_SIZE + LFS_BLOCK_SIZE) /* 2^32 blocks */
#define BS LFS_BLOCK_SIZE

static uint32_t chunk_blocks(lfs_fs *fs) { return fs->data_mode == LFS_DATA_JOURNAL ? 32 : 256; }
static uint32_t chunk_runs(lfs_fs *fs) { return fs->data_mode == LFS_DATA_JOURNAL ? 8 : 16; }

static uint64_t goal_for(lfs_fs *fs, uint64_t ino)
{
    return ((ino - 1) / fs->sb.inodes_per_group) * (uint64_t)fs->sb.blocks_per_group;
}

int lfs_inline_to_extents(lfs_fs *fs, uint64_t ino, lfs_inode *in)
{
    uint8_t content[LFS_INLINE_MAX];
    size_t n = (size_t)lfs_min64(in->size, LFS_INLINE_MAX);
    memcpy(content, in->data, n);
    in->flags &= ~LFS_IFL_INLINE;
    lfs_ext_init(in);
    if (n == 0)
        return 0;
    uint64_t pblk;
    uint32_t got;
    int r = lfs_balloc(fs, goal_for(fs, ino), 1, &pblk, &got);
    if (r < 0)
        return r;
    uint8_t *blk = calloc(1, BS);
    if (!blk)
        return -ENOMEM;
    memcpy(blk, content, n);
    r = lfs_data_write(fs, pblk, blk);
    free(blk);
    if (r == 0)
        r = lfs_ext_insert(fs, ino, in, 0, 1, pblk, false);
    if (r == 0)
        in->blocks += 1;
    return r;
}

/* ---------------- read ---------------- */

static long long file_read(lfs_fs *fs, lfs_inode *in, uint64_t off, uint8_t *buf, size_t len)
{
    if (off >= in->size || len == 0)
        return 0;
    if (len > in->size - off)
        len = (size_t)(in->size - off);
    if (in->flags & LFS_IFL_INLINE) {
        if (in->size > LFS_INLINE_MAX)
            return lfs_fail(fs, -EUCLEAN);
        memcpy(buf, in->data + off, len);
        return (long long)len;
    }
    uint8_t *blk = malloc(BS);
    if (!blk)
        return -ENOMEM;
    size_t done = 0;
    while (done < len) {
        uint64_t pos = off + done;
        uint32_t lblk = (uint32_t)(pos / BS), boff = (uint32_t)(pos % BS);
        lfs_map m;
        int r = lfs_ext_map(fs, in, lblk, &m);
        if (r < 0) {
            free(blk);
            return r;
        }
        // Serve the whole mapped/hole run that the request covers.
        uint64_t run_bytes = (uint64_t)m.len * BS - boff;
        size_t n = (size_t)lfs_min64(run_bytes, len - done);
        if (!m.physical || m.unwritten)
            memset(buf + done, 0, n);
        else {
            size_t got = 0;
            for (uint32_t i = 0; got < n; i++) {
                uint32_t bo = i == 0 ? boff : 0;
                size_t take = (size_t)lfs_min64(BS - bo, n - got);
                if ((r = lfs_data_read(fs, m.physical + i, blk)) < 0) {
                    free(blk);
                    return r;
                }
                memcpy(buf + done + got, blk + bo, take);
                got += take;
            }
        }
        done += n;
    }
    free(blk);
    return (long long)done;
}

static bool want_atime(const lfs_inode *in, int64_t now)
{
    if (in->flags & LFS_IFL_NOATIME)
        return false;
    // relatime: only if the access time is older than the last change, or a day old
    return in->atime <= in->mtime || in->atime <= in->ctime || now - in->atime >= 86400;
}

long long lfs_read(lfs_fs *fs, uint64_t ino, uint64_t off, void *buf, size_t len)
{
    lfs_inode in;
    int r = lfs_iget(fs, ino, &in);
    if (r < 0)
        return r;
    if (IS_DIR(in.mode))
        return -EISDIR;
    if (!IS_REG(in.mode))
        return -EINVAL;
    long long n = file_read(fs, &in, off, buf, len);
    if (n > 0 && !fs->rdonly) {
        int64_t s;
        uint32_t ns;
        lfs_now(fs, &s, &ns);
        if (want_atime(&in, s) && lfs_tx_begin(fs, 4) == 0) {
            lfs_touch(fs, &in, true, false, false);
            lfs_iput(fs, ino, &in);
        }
    }
    return n;
}

long long lfs_readlink(lfs_fs *fs, uint64_t ino, char *buf, size_t len)
{
    lfs_inode in;
    int r = lfs_iget(fs, ino, &in);
    if (r < 0)
        return r;
    if (!IS_LNK(in.mode))
        return -EINVAL;
    return file_read(fs, &in, 0, (uint8_t *)buf, len);
}

/* ---------------- write ---------------- */

/* Write [off, off+len) of a file whose content is in extents. Each run is handled completely right after it is
 * mapped: newly allocated and unwritten blocks are zero-padded, so stale disk contents can never become visible.
 * Returns bytes written or a negative errno. */
static long long write_extents(lfs_fs *fs, uint64_t ino, lfs_inode *in, uint64_t off, const uint8_t *src, size_t len)
{
    uint8_t *blk = malloc(BS);
    if (!blk)
        return -ENOMEM;
    size_t done = 0;
    int r = 0;
    uint64_t goal = goal_for(fs, ino), wend = off + len, last_lblk = (wend - 1) / BS;
    lfs_extent last;
    if (lfs_ext_last(fs, in, &last) == 1)
        goal = last.physical + (last.len & LFS_EXT_MAX_LEN);
    while (done < len && r == 0) {
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
            break;
        uint32_t blocks = 0, runs = 0;
        while (done < len && blocks < chunk_blocks(fs) && runs < chunk_runs(fs)) {
            uint64_t pos = off + done;
            uint32_t lblk = (uint32_t)(pos / BS);
            lfs_map m;
            if ((r = lfs_ext_map(fs, in, lblk, &m)) < 0)
                break;
            uint32_t span = lfs_min32(lfs_min64(m.len, last_lblk - lblk + 1), chunk_blocks(fs) - blocks);
            uint64_t pblk = m.physical;
            bool fresh = m.unwritten;
            if (!m.physical) {
                uint32_t got;
                // leave room for the extent tree blocks this run may need
                uint64_t margin = (uint64_t)((lfs_ext_header *)in->data)->depth + 3, avail = lfs_space_avail(fs);
                if (avail <= margin) {
                    r = -ENOSPC;
                    break;
                }
                if (span > avail - margin)
                    span = (uint32_t)(avail - margin);
                if ((r = lfs_balloc(fs, goal, span, &pblk, &got)) < 0)
                    break;
                if ((r = lfs_ext_insert(fs, ino, in, lblk, got, pblk, false)) < 0) {
                    lfs_bfree(fs, pblk, got);
                    break;
                }
                in->blocks += got;
                goal = pblk + got;
                span = got;
                fresh = true;
            }
            if (fresh)
                runs++;
            for (uint32_t i = 0; i < span && r == 0; i++) {
                uint64_t bstart = (uint64_t)(lblk + i) * BS;
                uint64_t a = off + done > bstart ? off + done : bstart, e = wend < bstart + BS ? wend : bstart + BS;
                size_t n = (size_t)(e - a);
                if (n < BS) {
                    if (fresh)
                        memset(blk, 0, BS);
                    else if ((r = lfs_data_read(fs, pblk + i, blk)) < 0)
                        break;
                }
                memcpy(blk + (a - bstart), src + done, n);
                if ((r = lfs_data_write(fs, pblk + i, blk)) < 0)
                    break;
                done += n;
            }
            if (r == 0 && m.unwritten)
                r = lfs_ext_mark_written(fs, ino, in, lblk, span);
            blocks += span;
            if (r < 0)
                break;
        }
        if (off + done > in->size)
            in->size = off + done;
        lfs_touch(fs, in, false, true, true);
        int r2 = lfs_iput(fs, ino, in);
        if (r == 0)
            r = r2;
    }
    free(blk);
    if (r < 0 && done == 0)
        return r;
    return (long long)done; // a short write after an error mid-way (e.g. ENOSPC) reports the bytes written
}

long long lfs_write(lfs_fs *fs, uint64_t ino, uint64_t off, const void *buf, size_t len)
{
    if (fs->rdonly)
        return -EROFS;
    lfs_inode in;
    int r = lfs_iget(fs, ino, &in);
    if (r < 0)
        return r;
    if (IS_DIR(in.mode))
        return -EISDIR;
    if (!IS_REG(in.mode))
        return -EINVAL;
    if (in.flags & LFS_IFL_IMMUTABLE)
        return -EPERM;
    if ((in.flags & LFS_IFL_APPEND) && off != in.size)
        return -EPERM;
    if (len == 0)
        return 0;
    if (off >= MAX_FILE_BYTES || len > MAX_FILE_BYTES - off)
        return -EFBIG;
    if (len > (size_t)1 << 30)
        len = (size_t)1 << 30;
    if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
        return r;
    if (in.flags & LFS_IFL_INLINE) {
        if (off + len <= LFS_INLINE_MAX) {
            if (off > in.size)
                memset(in.data + in.size, 0, (size_t)(off - in.size));
            memcpy(in.data + off, buf, len);
            if (off + len > in.size)
                in.size = off + len;
            lfs_touch(fs, &in, false, true, true);
            r = lfs_iput(fs, ino, &in);
            return r < 0 ? r : (long long)len;
        }
        if ((r = lfs_inline_to_extents(fs, ino, &in)) < 0)
            return r;
    }
    return write_extents(fs, ino, &in, off, buf, len);
}

long long lfs_append(lfs_fs *fs, uint64_t ino, const void *buf, size_t len)
{
    lfs_inode in;
    int r = lfs_iget(fs, ino, &in);
    if (r < 0)
        return r;
    return lfs_write(fs, ino, in.size, buf, len);
}

/* ---------------- truncate ---------------- */

/* Zero [from, block end) of the block holding byte `from`, if it is mapped and written. */
static int zero_tail(lfs_fs *fs, lfs_inode *in, uint64_t from)
{
    uint32_t boff = (uint32_t)(from % BS);
    if (boff == 0)
        return 0;
    lfs_map m;
    int r = lfs_ext_map(fs, in, (uint32_t)(from / BS), &m);
    if (r < 0 || !m.physical || m.unwritten)
        return r;
    uint8_t *blk = malloc(BS);
    if (!blk)
        return -ENOMEM;
    if ((r = lfs_data_read(fs, m.physical, blk)) == 0) {
        memset(blk + boff, 0, BS - boff);
        r = lfs_data_write(fs, m.physical, blk);
    }
    free(blk);
    return r;
}

/* Free every block at or past `size` (rounded up to a block), one bounded step per transaction. */
int lfs_file_truncate_blocks(lfs_fs *fs, uint64_t ino, lfs_inode *in, uint64_t size, bool *done)
{
    uint64_t keep = (size + BS - 1) / BS;
    *done = false;
    for (;;) {
        lfs_extent e;
        int r = lfs_ext_last(fs, in, &e);
        if (r < 0)
            return r;
        uint64_t end = r ? (uint64_t)e.logical + (e.len & LFS_EXT_MAX_LEN) : 0;
        if (r == 0 || end <= keep)
            break;
        uint64_t lo = e.logical > keep ? e.logical : keep;
        if (end - lo > 16384)
            lo = end - 16384;
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
            return r;
        if ((r = lfs_ext_remove(fs, ino, in, (uint32_t)lo, end - lo, true)) < 0)
            return r;
        if ((r = lfs_iput(fs, ino, in)) < 0)
            return r;
    }
    *done = true;
    return 0;
}

static bool is_big(const lfs_inode *in) { return in->blocks > 2048; }

static int do_truncate(lfs_fs *fs, uint64_t ino, uint64_t size);
int lfs_truncate(lfs_fs *fs, uint64_t ino, uint64_t size)
{
    fs->privileged++; // shrinking frees space; it may need a block for the orphan record
    int r = do_truncate(fs, ino, size);
    fs->privileged--;
    return r;
}

static int do_truncate(lfs_fs *fs, uint64_t ino, uint64_t size)
{
    if (fs->rdonly)
        return -EROFS;
    lfs_inode in;
    int r = lfs_iget(fs, ino, &in);
    if (r < 0)
        return r;
    if (IS_DIR(in.mode))
        return -EISDIR;
    if (!IS_REG(in.mode))
        return -EINVAL;
    if (in.flags & (LFS_IFL_IMMUTABLE | LFS_IFL_APPEND))
        return -EPERM;
    if (size > MAX_FILE_BYTES)
        return -EFBIG;
    if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
        return r;
    if (in.flags & LFS_IFL_INLINE) {
        if (size <= LFS_INLINE_MAX) {
            if (size < in.size)
                memset(in.data + size, 0, (size_t)(in.size - size));
            else if (size > in.size)
                memset(in.data + in.size, 0, (size_t)(size - in.size));
            in.size = size;
            lfs_touch(fs, &in, false, true, true);
            return lfs_iput(fs, ino, &in);
        }
        if ((r = lfs_inline_to_extents(fs, ino, &in)) < 0)
            return r;
    }
    bool shrink = size < in.size;
    if (shrink && (r = zero_tail(fs, &in, size)) < 0)
        return r;
    bool big = shrink && is_big(&in);
    in.size = size;
    lfs_touch(fs, &in, false, true, true);
    if ((r = lfs_iput(fs, ino, &in)) < 0)
        return r;
    if (big && (r = lfs_orphan_add(fs, ino, 't')) < 0) // a crash mid-way finishes the truncate at mount
        return r;
    bool done;
    if ((r = lfs_file_truncate_blocks(fs, ino, &in, size, &done)) < 0)
        return r;
    if (big) {
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
            return r;
        r = lfs_orphan_remove(fs, ino, 't');
        if (r == -ENOENT)
            r = 0;
    }
    return r;
}

/* ---------------- fallocate ---------------- */

static int punch(lfs_fs *fs, uint64_t ino, lfs_inode *in, uint64_t off, uint64_t end)
{
    uint64_t fend = end < in->size ? end : in->size;
    if (off >= fend)
        return 0;
    uint64_t first_full = (off + BS - 1) / BS, last_full = fend / BS; // whole blocks [first_full, last_full)
    uint8_t *blk = malloc(BS);
    if (!blk)
        return -ENOMEM;
    int r = 0;
    // Zero the partial blocks at the edges: [off, first block boundary) and [last boundary, fend).
    uint64_t ranges[2][2] = { { off, lfs_min64(fend, first_full * BS) }, { lfs_min64(last_full * BS, fend), fend } };
    if (last_full * BS < ranges[0][1])
        ranges[1][0] = ranges[1][1]; // the whole range is inside one block: handled by the first
    for (int i = 0; i < 2 && r == 0; i++) {
        uint64_t a = ranges[i][0], b = ranges[i][1];
        if (a >= b)
            continue;
        lfs_map m;
        if ((r = lfs_ext_map(fs, in, (uint32_t)(a / BS), &m)) < 0)
            break;
        if (!m.physical || m.unwritten)
            continue;
        if ((r = lfs_data_read(fs, m.physical, blk)) == 0) {
            memset(blk + a % BS, 0, (size_t)(b - a));
            r = lfs_data_write(fs, m.physical, blk);
        }
    }
    free(blk);
    for (uint64_t pos = first_full; r == 0 && pos < last_full;) { // bounded steps
        uint64_t n = lfs_min64(last_full - pos, 16384);
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0 || (r = lfs_ext_remove(fs, ino, in, (uint32_t)pos, n, true)) < 0)
            break;
        r = lfs_iput(fs, ino, in);
        pos += n;
    }
    if (r == 0) {
        lfs_touch(fs, in, false, true, true);
        r = lfs_iput(fs, ino, in);
    }
    return r;
}

/* Preallocate unwritten extents for every hole in [off, end). */
static int prealloc(lfs_fs *fs, uint64_t ino, lfs_inode *in, unsigned mode, uint64_t off, uint64_t end)
{
    uint64_t pos = off / BS, last = (end - 1) / BS, goal = goal_for(fs, ino);
    int r = 0;
    while (pos <= last && r == 0) {
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
            break;
        uint32_t runs = 0;
        while (pos <= last && runs < chunk_runs(fs) && r == 0) {
            lfs_map m;
            if ((r = lfs_ext_map(fs, in, (uint32_t)pos, &m)) < 0)
                break;
            uint32_t n = lfs_min32(m.len, last - pos + 1);
            if (m.physical) {
                pos += n;
                continue;
            }
            uint64_t pblk;
            uint32_t got;
            uint64_t margin = (uint64_t)((lfs_ext_header *)in->data)->depth + 3, avail = lfs_space_avail(fs);
            if (avail <= margin) {
                r = -ENOSPC;
                break;
            }
            if (n > avail - margin)
                n = (uint32_t)(avail - margin);
            if ((r = lfs_balloc(fs, goal, lfs_min32(n, 32768), &pblk, &got)) < 0)
                break;
            if ((r = lfs_ext_insert(fs, ino, in, (uint32_t)pos, got, pblk, true)) < 0) {
                lfs_bfree(fs, pblk, got);
                break;
            }
            in->blocks += got;
            goal = pblk + got;
            pos += got;
            runs++;
        }
        if (!(mode & LFS_FALLOC_KEEP_SIZE)) {
            uint64_t reached = pos * BS < end ? pos * BS : end;
            if (reached > in->size)
                in->size = reached;
        }
        lfs_touch(fs, in, false, false, true);
        int r2 = lfs_iput(fs, ino, in);
        if (r == 0)
            r = r2;
    }
    return r;
}

int lfs_fallocate(lfs_fs *fs, uint64_t ino, unsigned mode, uint64_t off, uint64_t len)
{
    if (fs->rdonly)
        return -EROFS;
    if (mode & ~(unsigned)(LFS_FALLOC_KEEP_SIZE | LFS_FALLOC_PUNCH_HOLE))
        return -ENOTSUP;
    if ((mode & LFS_FALLOC_PUNCH_HOLE) && !(mode & LFS_FALLOC_KEEP_SIZE))
        return -EINVAL;
    if (len == 0)
        return -EINVAL;
    if (off >= MAX_FILE_BYTES || len > MAX_FILE_BYTES - off)
        return -EFBIG;
    lfs_inode in;
    int r = lfs_iget(fs, ino, &in);
    if (r < 0)
        return r;
    if (IS_DIR(in.mode))
        return -EISDIR;
    if (!IS_REG(in.mode))
        return -ENODEV;
    if (in.flags & LFS_IFL_IMMUTABLE)
        return -EPERM;
    if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
        return r;
    if ((in.flags & LFS_IFL_INLINE) && (r = lfs_inline_to_extents(fs, ino, &in)) < 0)
        return r;
    if (mode & LFS_FALLOC_PUNCH_HOLE) {
        if (in.flags & LFS_IFL_APPEND)
            return -EPERM;
        fs->privileged++; // a hole in the middle of an extent may need one tree block
        r = punch(fs, ino, &in, off, off + len);
        fs->privileged--;
        return r;
    }
    return prealloc(fs, ino, &in, mode, off, off + len);
}

int lfs_fsync(lfs_fs *fs, uint64_t ino, bool datasync)
{
    (void)ino;
    (void)datasync;
    if (fs->rdonly)
        return 0;
    return lfs_commit(fs); // commits flush ordered data, the log and the checkpoint
}

long long lfs_seek_data(lfs_fs *fs, uint64_t ino, uint64_t off, bool hole)
{
    lfs_inode in;
    int r = lfs_iget(fs, ino, &in);
    if (r < 0)
        return r;
    if (off >= in.size)
        return -ENXIO;
    if (in.flags & LFS_IFL_INLINE)
        return hole ? (long long)in.size : (long long)off;
    uint64_t pos = off;
    while (pos < in.size) {
        lfs_map m;
        if ((r = lfs_ext_map(fs, &in, (uint32_t)(pos / BS), &m)) < 0)
            return r;
        bool data = m.physical && !m.unwritten;
        if (data != hole)
            return (long long)pos;
        pos = (pos / BS + m.len) * BS;
    }
    return hole ? (long long)in.size : -ENXIO;
}

/* ---------------- attributes ---------------- */

int lfs_getattr(lfs_fs *fs, uint64_t ino, lfs_stat *st)
{
    lfs_inode in;
    int r = lfs_iget(fs, ino, &in);
    if (r < 0)
        return r;
    memset(st, 0, sizeof(*st));
    st->ino = ino;
    st->size = in.size;
    st->blocks = in.blocks * (BS / 512);
    st->mode = in.mode;
    st->links = in.links;
    st->uid = in.uid;
    st->gid = in.gid;
    st->rdev = in.rdev;
    st->flags = in.flags & (LFS_IFL_IMMUTABLE | LFS_IFL_APPEND | LFS_IFL_NOATIME);
    st->generation = in.generation;
    st->atime = in.atime;
    st->mtime = in.mtime;
    st->ctime = in.ctime;
    st->btime = in.btime;
    st->atime_ns = in.atime_ns;
    st->mtime_ns = in.mtime_ns;
    st->ctime_ns = in.ctime_ns;
    st->btime_ns = in.btime_ns;
    if (IS_DIR(in.mode))
        st->size = BS; // conventional directory size; the entry count is internal
    return 0;
}

int lfs_set_attr(lfs_fs *fs, uint64_t ino, const lfs_setattr *q)
{
    if (fs->rdonly)
        return -EROFS;
    lfs_inode in;
    int r = lfs_iget(fs, ino, &in);
    if (r < 0)
        return r;
    if ((in.flags & LFS_IFL_IMMUTABLE) && (q->valid & ~(unsigned)LFS_SET_FLAGS))
        return -EPERM;
    if (q->valid & LFS_SET_SIZE) {
        if ((r = lfs_truncate(fs, ino, q->size)) < 0)
            return r;
        if ((r = lfs_iget(fs, ino, &in)) < 0)
            return r;
    }
    if ((r = lfs_tx_begin(fs, 4)) < 0)
        return r;
    if (q->valid & LFS_SET_MODE)
        in.mode = (uint16_t)((in.mode & S_IFMT_) | (q->mode & 07777));
    if (q->valid & LFS_SET_UID)
        in.uid = q->uid;
    if (q->valid & LFS_SET_GID)
        in.gid = q->gid;
    if (q->valid & LFS_SET_FLAGS)
        in.flags = (in.flags & ~(LFS_IFL_IMMUTABLE | LFS_IFL_APPEND | LFS_IFL_NOATIME)) |
                   (q->flags & (LFS_IFL_IMMUTABLE | LFS_IFL_APPEND | LFS_IFL_NOATIME));
    if (q->valid & LFS_SET_ATIME_NOW)
        lfs_touch(fs, &in, true, false, false);
    else if (q->valid & LFS_SET_ATIME) {
        in.atime = q->atime;
        in.atime_ns = q->atime_ns;
    }
    if (q->valid & LFS_SET_MTIME_NOW)
        lfs_touch(fs, &in, false, true, false);
    else if (q->valid & LFS_SET_MTIME) {
        in.mtime = q->mtime;
        in.mtime_ns = q->mtime_ns;
    }
    lfs_touch(fs, &in, false, false, true);
    return lfs_iput(fs, ino, &in);
}

/* For symlink targets: write through the extent path without the regular-file checks. */
long long lfs_file_write_raw(lfs_fs *fs, uint64_t ino, lfs_inode *in, uint64_t off, const void *buf, size_t len)
{
    return write_extents(fs, ino, in, off, buf, len);
}
