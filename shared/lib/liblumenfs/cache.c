// SPDX-License-Identifier: MIT
// Checksums, the buffer cache, transactions, journal commit and replay.
#include "lfs_internal.h"

/* ---------------- CRC32C and SipHash ---------------- */

static uint32_t crc_table[8][256];
static bool crc_ready;

static void crc_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = c & 1 ? (c >> 1) ^ 0x82F63B78u : c >> 1;
        crc_table[0][i] = c;
    }
    for (uint32_t i = 0; i < 256; i++)
        for (int t = 1; t < 8; t++)
            crc_table[t][i] = (crc_table[t - 1][i] >> 8) ^ crc_table[0][crc_table[t - 1][i] & 0xFF];
    crc_ready = true;
}

/* Raw (non-inverted) update: callers pass ~0 to start and invert at the end. */
static uint32_t crc_raw(uint32_t c, const uint8_t *p, size_t n)
{
    if (!crc_ready)
        crc_init();
    while (n && ((uintptr_t)p & 7)) {
        c = crc_table[0][(c ^ *p++) & 0xFF] ^ (c >> 8);
        n--;
    }
    while (n >= 8) { // slicing-by-8
        uint64_t v;
        memcpy(&v, p, 8);
        uint32_t lo = (uint32_t)v ^ c, hi = (uint32_t)(v >> 32);
        c = crc_table[7][lo & 0xFF] ^ crc_table[6][(lo >> 8) & 0xFF] ^ crc_table[5][(lo >> 16) & 0xFF] ^
            crc_table[4][lo >> 24] ^ crc_table[3][hi & 0xFF] ^ crc_table[2][(hi >> 8) & 0xFF] ^
            crc_table[1][(hi >> 16) & 0xFF] ^ crc_table[0][hi >> 24];
        p += 8;
        n -= 8;
    }
    while (n--)
        c = crc_table[0][(c ^ *p++) & 0xFF] ^ (c >> 8);
    return c;
}

uint32_t lfs_crc32c(uint32_t crc, const void *data, size_t len)
{
    return ~crc_raw(~crc, data, len);
}

/* crc32c(uuid ‖ le64(location) ‖ data with [csum_off, csum_off+4) read as zero) */
static uint32_t csum_with(const uint8_t uuid[16], uint64_t location, const void *data, size_t len, size_t csum_off)
{
    uint32_t c = crc_raw(~0u, uuid, 16);
    uint8_t loc[8];
    for (int i = 0; i < 8; i++)
        loc[i] = (uint8_t)(location >> (8 * i));
    c = crc_raw(c, loc, 8);
    const uint8_t *p = data;
    if (csum_off < len) {
        static const uint8_t zero[4] = { 0 };
        c = crc_raw(c, p, csum_off);
        c = crc_raw(c, zero, 4);
        c = crc_raw(c, p + csum_off + 4, len - csum_off - 4);
    } else
        c = crc_raw(c, p, len);
    return ~c;
}

uint32_t lfs_csum(const lfs_fs *fs, uint64_t location, const void *data, size_t len, size_t csum_off)
{
    return csum_with(fs->sb.uuid, location, data, len, csum_off);
}

uint32_t lfs_super_csum(const lfs_super *sb)
{
    return csum_with(sb->uuid, 0, sb, sizeof(*sb), offsetof(lfs_super, csum));
}

uint32_t lfs_super_checksum(const lfs_super *sb) { return lfs_super_csum(sb); }

uint32_t lfs_gd_csum(const lfs_super *sb, uint32_t g, const lfs_group_desc *gd)
{
    return csum_with(sb->uuid, g, gd, sizeof(*gd), offsetof(lfs_group_desc, csum));
}

uint32_t lfs_inode_csum(const lfs_super *sb, uint64_t ino, const lfs_inode *in)
{
    return csum_with(sb->uuid, ino, in, sizeof(*in), offsetof(lfs_inode, csum));
}

bool lfs_block_csum_ok(const lfs_fs *fs, uint64_t blk, const uint8_t *data)
{
    uint32_t stored;
    memcpy(&stored, data + LFS_BLOCK_CSUM_OFF, 4);
    return stored == lfs_csum(fs, blk, data, LFS_BLOCK_SIZE, LFS_BLOCK_CSUM_OFF);
}

void lfs_block_csum_set(const lfs_fs *fs, uint64_t blk, uint8_t *data)
{
    uint32_t c = lfs_csum(fs, blk, data, LFS_BLOCK_SIZE, LFS_BLOCK_CSUM_OFF);
    memcpy(data + LFS_BLOCK_CSUM_OFF, &c, 4);
}

uint32_t lfs_bitmap_csum(const lfs_fs *fs, uint64_t blk, const uint8_t *data)
{
    return lfs_csum(fs, blk, data, LFS_BLOCK_SIZE, LFS_BLOCK_SIZE);
}

/* SipHash-2-4 (Aumasson & Bernstein). */
#define ROTL(x, b) (uint64_t)(((x) << (b)) | ((x) >> (64 - (b))))
#define SIPROUND                                                                                                   \
    do {                                                                                                           \
        v0 += v1; v1 = ROTL(v1, 13); v1 ^= v0; v0 = ROTL(v0, 32);                                                  \
        v2 += v3; v3 = ROTL(v3, 16); v3 ^= v2;                                                                     \
        v0 += v3; v3 = ROTL(v3, 21); v3 ^= v0;                                                                     \
        v2 += v1; v1 = ROTL(v1, 17); v1 ^= v2; v2 = ROTL(v2, 32);                                                  \
    } while (0)

static uint64_t le64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = v << 8 | p[i];
    return v;
}

uint64_t lfs_siphash(const uint8_t key[16], const void *data, size_t len)
{
    const uint8_t *in = data;
    uint64_t k0 = le64(key), k1 = le64(key + 8);
    uint64_t v0 = 0x736f6d6570736575ULL ^ k0, v1 = 0x646f72616e646f6dULL ^ k1;
    uint64_t v2 = 0x6c7967656e657261ULL ^ k0, v3 = 0x7465646279746573ULL ^ k1;
    size_t end = len - len % 8;
    for (size_t i = 0; i < end; i += 8) {
        uint64_t m = le64(in + i);
        v3 ^= m;
        SIPROUND;
        SIPROUND;
        v0 ^= m;
    }
    uint64_t b = (uint64_t)len << 56;
    for (size_t i = 0; i < len % 8; i++)
        b |= (uint64_t)in[end + i] << (8 * i);
    v3 ^= b;
    SIPROUND;
    SIPROUND;
    v0 ^= b;
    v2 ^= 0xff;
    SIPROUND;
    SIPROUND;
    SIPROUND;
    SIPROUND;
    return v0 ^ v1 ^ v2 ^ v3;
}

uint64_t lfs_name_hash(const uint8_t seed[16], const char *name, size_t len)
{
    uint64_t h = lfs_siphash(seed, name, len) >> 1;
    return h < 2 ? h + 2 : h;
}

const char *lfs_strerror(int err)
{
    switch (err < 0 ? -err : err) {
    case 0: return "success";
    case EUCLEAN: return "filesystem corruption detected (run fsck.lumenfs)";
    case ENOSPC: return "no space left on device";
    case ENOENT: return "no such file or directory";
    case EEXIST: return "file exists";
    case ENOTDIR: return "not a directory";
    case EISDIR: return "is a directory";
    case ENOTEMPTY: return "directory not empty";
    case EINVAL: return "invalid argument";
    case EIO: return "input/output error";
    case EROFS: return "read-only filesystem";
    case ENOMEM: return "out of memory";
    case ENAMETOOLONG: return "name too long";
    case EMLINK: return "too many links";
    case EFBIG: return "file too large";
    case ENODATA: return "no such attribute";
    case ERANGE: return "buffer too small";
    case EPERM: return "operation not permitted";
    case ENOTSUP: return "unsupported feature";
    default: return "error";
    }
}

/* ---------------- device helpers ---------------- */

void lfs_now(lfs_fs *fs, int64_t *sec, uint32_t *nsec)
{
    *sec = 0;
    *nsec = 0;
    if (fs->dev.now)
        fs->dev.now(fs->dev.ctx, sec, nsec);
}

static int dev_read(lfs_fs *fs, uint64_t blk, uint32_t n, void *buf)
{
    if (blk >= fs->dev.blocks || n > fs->dev.blocks - blk)
        return -EIO;
    return fs->dev.read(fs->dev.ctx, blk, n, buf);
}

static int dev_write(lfs_fs *fs, uint64_t blk, uint32_t n, const void *buf)
{
    if (fs->rdonly)
        return -EROFS;
    if (blk >= fs->dev.blocks || n > fs->dev.blocks - blk)
        return -EIO;
    return fs->dev.write(fs->dev.ctx, blk, n, buf);
}

static int dev_flush(lfs_fs *fs) { return fs->dev.flush ? fs->dev.flush(fs->dev.ctx) : 0; }

int lfs_fail(lfs_fs *fs, int err)
{
    if (err == -EUCLEAN && !fs->errors) {
        fs->errors = true;
        fs->sb.state |= LFS_STATE_ERRORS;
        fs->sb_dirty = true;
    }
    return err;
}

/* ---------------- buffer cache ---------------- */

static uint32_t bucket(uint64_t blk) { return (uint32_t)((blk * 0x9E3779B97F4A7C15ULL) >> 52) % LFS_HASH_BUCKETS; }

static lfs_buf *find(lfs_fs *fs, uint64_t blk)
{
    for (lfs_buf *b = fs->hash[bucket(blk)]; b; b = b->hnext)
        if (b->blk == blk)
            return b;
    return NULL;
}

static void lru_remove(lfs_fs *fs, lfs_buf *b)
{
    if (b->lprev)
        b->lprev->lnext = b->lnext;
    else if (fs->lru_head == b)
        fs->lru_head = b->lnext;
    else
        return; // not on the list
    if (b->lnext)
        b->lnext->lprev = b->lprev;
    else
        fs->lru_tail = b->lprev;
    b->lprev = b->lnext = NULL;
    fs->nclean--;
}

static void lru_push(lfs_fs *fs, lfs_buf *b) /* most recent at head */
{
    b->lprev = NULL;
    b->lnext = fs->lru_head;
    if (fs->lru_head)
        fs->lru_head->lprev = b;
    fs->lru_head = b;
    if (!fs->lru_tail)
        fs->lru_tail = b;
    fs->nclean++;
}

static void unhash(lfs_fs *fs, lfs_buf *b)
{
    lfs_buf **pp = &fs->hash[bucket(b->blk)];
    while (*pp && *pp != b)
        pp = &(*pp)->hnext;
    if (*pp)
        *pp = b->hnext;
}

static void buf_destroy(lfs_buf *b)
{
    free(b->data);
    free(b);
}

static void evict(lfs_fs *fs)
{
    while (fs->nclean > LFS_CACHE_CLEAN_MAX && fs->lru_tail) {
        lfs_buf *b = fs->lru_tail;
        lru_remove(fs, b);
        unhash(fs, b);
        buf_destroy(b);
    }
}

static lfs_buf *buf_new(lfs_fs *fs, uint64_t blk, uint8_t kind)
{
    lfs_buf *b = calloc(1, sizeof(*b));
    if (!b)
        return NULL;
    b->data = malloc(LFS_BLOCK_SIZE);
    if (!b->data) {
        free(b);
        return NULL;
    }
    b->blk = blk;
    b->kind = kind;
    uint32_t h = bucket(blk);
    b->hnext = fs->hash[h];
    fs->hash[h] = b;
    return b;
}

static int bacquire(lfs_fs *fs, uint64_t blk, uint8_t kind, bool read, lfs_buf **out)
{
    if (blk == 0 && kind != BK_RAW)
        return lfs_fail(fs, -EUCLEAN); // block 0 is only ever the superblock block
    if (blk >= fs->sb.block_count)
        return lfs_fail(fs, -EUCLEAN);
    lfs_buf *b = find(fs, blk);
    if (b) {
        if (!b->refs && !b->dirty)
            lru_remove(fs, b);
        b->refs++;
        b->kind = kind; // a reused block takes the role it is acquired for (stale checksum roles corrupt data)
        if (!read) {
            memset(b->data, 0, LFS_BLOCK_SIZE);
            b->stale = false;
        }
        *out = b;
        return 0;
    }
    b = buf_new(fs, blk, kind);
    if (!b)
        return -ENOMEM;
    b->refs = 1;
    if (read) {
        int r = dev_read(fs, blk, 1, b->data);
        if (r == 0 && kind == BK_CSUM && !lfs_block_csum_ok(fs, blk, b->data))
            r = lfs_fail(fs, -EUCLEAN);
        if (r < 0) {
            unhash(fs, b);
            buf_destroy(b);
            return r;
        }
    } else
        memset(b->data, 0, LFS_BLOCK_SIZE);
    *out = b;
    return 0;
}

int lfs_bread(lfs_fs *fs, uint64_t blk, uint8_t kind, lfs_buf **out) { return bacquire(fs, blk, kind, true, out); }
int lfs_bget_new(lfs_fs *fs, uint64_t blk, uint8_t kind, lfs_buf **out) { return bacquire(fs, blk, kind, false, out); }

void lfs_brelse(lfs_fs *fs, lfs_buf *b)
{
    if (!b)
        return;
    if (--b->refs == 0 && !b->dirty) {
        if (b->stale) { // its block was freed while we held it: never serve it again
            unhash(fs, b);
            buf_destroy(b);
            return;
        }
        lru_push(fs, b);
        evict(fs);
    }
}

void lfs_bdirty(lfs_fs *fs, lfs_buf *b)
{
    if (b->dirty)
        return;
    b->dirty = true;
    b->dnext = fs->dirty;
    fs->dirty = b;
    fs->ndirty++;
}

void lfs_bforget(lfs_fs *fs, uint64_t blk)
{
    lfs_buf *b = find(fs, blk);
    if (!b)
        return;
    if (b->dirty) {
        lfs_buf **pp = &fs->dirty;
        while (*pp && *pp != b)
            pp = &(*pp)->dnext;
        if (*pp)
            *pp = b->dnext;
        b->dirty = false;
        fs->ndirty--;
    }
    if (b->refs) { // still held: it no longer belongs to a transaction and goes away on release
        b->stale = true;
        return;
    }
    lru_remove(fs, b);
    unhash(fs, b);
    buf_destroy(b);
}

void lfs_cache_destroy(lfs_fs *fs)
{
    for (uint32_t i = 0; i < LFS_HASH_BUCKETS; i++) {
        lfs_buf *b = fs->hash[i];
        while (b) {
            lfs_buf *n = b->hnext;
            buf_destroy(b);
            b = n;
        }
        fs->hash[i] = NULL;
    }
    fs->lru_head = fs->lru_tail = NULL;
    fs->dirty = NULL;
    fs->nclean = fs->ndirty = 0;
}

/* ---------------- data I/O ---------------- */

int lfs_data_read(lfs_fs *fs, uint64_t pblk, uint8_t *buf)
{
    lfs_buf *b = find(fs, pblk);
    if (b) { // data=journal blocks (or a pending journaled write) live in the cache
        memcpy(buf, b->data, LFS_BLOCK_SIZE);
        return 0;
    }
    return dev_read(fs, pblk, 1, buf);
}

int lfs_data_write(lfs_fs *fs, uint64_t pblk, const uint8_t *buf)
{
    if (fs->data_mode == LFS_DATA_JOURNAL) {
        lfs_buf *b;
        int r = lfs_bget_new(fs, pblk, BK_RAW, &b);
        if (r < 0)
            return r;
        memcpy(b->data, buf, LFS_BLOCK_SIZE);
        lfs_bdirty(fs, b);
        lfs_brelse(fs, b);
        return 0;
    }
    lfs_buf *b = find(fs, pblk);
    if (b) // should not happen for data in ordered mode, but keep the cache coherent
        memcpy(b->data, buf, LFS_BLOCK_SIZE);
    return dev_write(fs, pblk, 1, buf);
}

int lfs_dev_zero(lfs_fs *fs, uint64_t pblk, uint64_t count)
{
    static const uint8_t zero[LFS_BLOCK_SIZE];
    for (uint64_t i = 0; i < count; i++) {
        int r = lfs_data_write(fs, pblk + i, zero);
        if (r < 0)
            return r;
    }
    return 0;
}

/* ---------------- transactions ---------------- */

int lfs_tx_begin(lfs_fs *fs, uint32_t budget)
{
    if (fs->rdonly)
        return -EROFS;
    if (fs->ndirty + budget + 8 > fs->max_tx)
        return lfs_commit(fs);
    return 0;
}

static void super_to_block0(lfs_fs *fs, uint8_t *blk0)
{
    fs->sb.csum = lfs_super_csum(&fs->sb);
    memcpy(blk0 + LFS_SUPER_OFFSET, &fs->sb, sizeof(fs->sb));
}

/* Fold in-memory metadata (bitmap checksums, descriptors, superblock) into buffers before logging. */
static int prepare_commit(lfs_fs *fs)
{
    for (lfs_buf *b = fs->dirty; b; b = b->dnext) {
        if (b->kind == BK_BBITMAP) {
            fs->gd[b->group].block_bitmap_csum = lfs_bitmap_csum(fs, b->blk, b->data);
            fs->gd_dirty[b->group] = 1;
        } else if (b->kind == BK_IBITMAP) {
            fs->gd[b->group].inode_bitmap_csum = lfs_bitmap_csum(fs, b->blk, b->data);
            fs->gd_dirty[b->group] = 1;
        }
    }
    for (uint32_t g = 0; g < fs->sb.group_count; g++) {
        if (!fs->gd_dirty[g])
            continue;
        fs->gd[g].csum = lfs_gd_csum(&fs->sb, g, &fs->gd[g]);
        uint64_t blk = 1 + g / LFS_GD_PER_BLOCK;
        lfs_buf *b;
        int r = lfs_bread(fs, blk, BK_GDT, &b);
        if (r < 0)
            return r;
        memcpy(b->data + (g % LFS_GD_PER_BLOCK) * sizeof(lfs_group_desc), &fs->gd[g], sizeof(lfs_group_desc));
        lfs_bdirty(fs, b);
        lfs_brelse(fs, b);
        fs->gd_dirty[g] = 0;
        fs->sb_dirty = true; // free counts in the superblock follow the descriptors
    }
    if (fs->sb_dirty) {
        uint64_t fb = 0, fi = 0;
        for (uint32_t g = 0; g < fs->sb.group_count; g++) {
            fb += fs->gd[g].free_blocks;
            fi += fs->gd[g].free_inodes;
        }
        fs->sb.free_blocks = fb;
        fs->sb.free_inodes = fi;
        lfs_buf *b;
        int r = lfs_bread(fs, 0, BK_RAW, &b);
        if (r < 0)
            return r;
        super_to_block0(fs, b->data);
        lfs_bdirty(fs, b);
        lfs_brelse(fs, b);
        fs->sb_dirty = false;
    }
    for (lfs_buf *b = fs->dirty; b; b = b->dnext)
        if (b->kind == BK_CSUM)
            lfs_block_csum_set(fs, b->blk, b->data);
    return 0;
}

static void jsb_write_buf(lfs_fs *fs, uint8_t *blk, uint64_t tail_seq)
{
    memset(blk, 0, LFS_BLOCK_SIZE);
    lfs_journal_super js = { .magic = LFS_JSB_MAGIC, .version = 1, .tail_seq = tail_seq, .tail = 1,
                             .blocks = fs->sb.journal_blocks };
    memcpy(blk, &js, sizeof(js));
    lfs_block_csum_set(fs, fs->sb.journal_start, blk);
}

int lfs_commit(lfs_fs *fs)
{
    if (fs->rdonly)
        return 0;
    bool any_gd = false;
    for (uint32_t g = 0; g < fs->sb.group_count && !any_gd; g++)
        any_gd = fs->gd_dirty[g];
    if (!fs->dirty && !fs->sb_dirty && !any_gd)
        return 0;
    int r = prepare_commit(fs);
    if (r < 0)
        return r;
    uint32_t n = fs->ndirty;
    uint32_t ndesc = (n + LFS_JDESC_MAX - 1) / LFS_JDESC_MAX;
    if (n + ndesc + 1 > fs->sb.journal_blocks - 1)
        return lfs_fail(fs, -EIO); // a transaction larger than the journal: a bug in budget accounting

    // Collect the dirty buffers in a stable order (by block number).
    lfs_buf **list = malloc(n * sizeof(*list));
    uint8_t *blk = malloc(LFS_BLOCK_SIZE);
    if (!list || !blk) {
        free(list);
        free(blk);
        return -ENOMEM;
    }
    uint32_t k = 0;
    for (lfs_buf *b = fs->dirty; b; b = b->dnext)
        list[k++] = b;
    for (uint32_t i = 1; i < n; i++) { // insertion sort is fine for transaction sizes
        lfs_buf *x = list[i];
        uint32_t j = i;
        while (j > 0 && list[j - 1]->blk > x->blk) {
            list[j] = list[j - 1];
            j--;
        }
        list[j] = x;
    }

    uint64_t seq = fs->jseq;
    uint64_t jpos = fs->sb.journal_start + 1;
    uint32_t data_csum = 0, log_blocks = 0;
    for (uint32_t i = 0; i < n && r == 0; i += LFS_JDESC_MAX) {
        uint32_t cnt = lfs_min32(LFS_JDESC_MAX, n - i);
        memset(blk, 0, LFS_BLOCK_SIZE);
        lfs_journal_desc d = { .magic = LFS_JDESC_MAGIC, .seq = seq, .count = cnt };
        memcpy(blk, &d, sizeof(d));
        for (uint32_t j = 0; j < cnt; j++)
            memcpy(blk + 32 + 8 * j, &list[i + j]->blk, 8);
        lfs_block_csum_set(fs, jpos, blk);
        r = dev_write(fs, jpos++, 1, blk);
        log_blocks++;
        for (uint32_t j = 0; j < cnt && r == 0; j++) {
            data_csum = lfs_crc32c(data_csum, list[i + j]->data, LFS_BLOCK_SIZE);
            r = dev_write(fs, jpos++, 1, list[i + j]->data);
            log_blocks++;
        }
    }
    if (r == 0)
        r = dev_flush(fs); // ordered data and the log are durable before the commit record
    if (r == 0) {
        memset(blk, 0, LFS_BLOCK_SIZE);
        int64_t now;
        uint32_t ns;
        lfs_now(fs, &now, &ns);
        lfs_journal_commit c = { .magic = LFS_JCOMMIT_MAGIC, .seq = seq, .log_blocks = log_blocks,
                                 .data_csum = data_csum, .time = now };
        memcpy(blk, &c, sizeof(c));
        lfs_block_csum_set(fs, jpos, blk);
        r = dev_write(fs, jpos, 1, blk);
    }
    if (r == 0)
        r = dev_flush(fs); // the transaction is durable
    for (uint32_t i = 0; i < n && r == 0; i++)
        r = dev_write(fs, list[i]->blk, 1, list[i]->data); // checkpoint
    if (r == 0)
        r = dev_flush(fs);
    if (r == 0) {
        jsb_write_buf(fs, blk, seq + 1); // the next replay starts after this transaction
        r = dev_write(fs, fs->sb.journal_start, 1, blk);
    }
    if (r == 0) {
        for (uint32_t i = 0; i < n; i++) {
            lfs_buf *b = list[i];
            b->dirty = false;
            b->dnext = NULL;
            if (!b->refs)
                lru_push(fs, b);
        }
        fs->dirty = NULL;
        fs->ndirty = 0;
        fs->jseq = seq + 1;
        lfs_committed_reset(fs); // freed blocks may now be reused
        evict(fs);
    } else
        fs->errors = true;
    free(list);
    free(blk);
    return r;
}

/* ---------------- replay ---------------- */

int lfs_journal_replay(lfs_fs *fs, uint32_t *ntx)
{
    *ntx = 0;
    uint8_t *blk = malloc(LFS_BLOCK_SIZE), *copy = malloc(LFS_BLOCK_SIZE);
    uint64_t *targets = malloc(sizeof(uint64_t) * fs->sb.journal_blocks);
    int r = 0;
    if (!blk || !copy || !targets) {
        r = -ENOMEM;
        goto out;
    }
    uint64_t js_blk = fs->sb.journal_start;
    uint32_t jn = fs->sb.journal_blocks;
    if ((r = dev_read(fs, js_blk, 1, blk)) < 0)
        goto out;
    lfs_journal_super js;
    memcpy(&js, blk, sizeof(js));
    if (js.magic != LFS_JSB_MAGIC || js.version != 1 || js.blocks != jn || js.tail < 1 || js.tail >= jn ||
        !lfs_block_csum_ok(fs, js_blk, blk)) {
        r = lfs_fail(fs, -EUCLEAN);
        goto out;
    }
    uint64_t seq = js.tail_seq;
    uint32_t pos = js.tail;
    bool applied_any = false;
    for (;;) {
        // Gather one transaction: descriptors + copies, then the commit block.
        uint32_t start = pos, nt = 0, log_blocks = 0, data_csum = 0, steps = 0;
        bool ok = false;
        while (steps++ < jn) {
            uint64_t at = js_blk + pos;
            if (dev_read(fs, at, 1, blk) < 0)
                break;
            uint32_t magic;
            uint64_t bseq;
            memcpy(&magic, blk, 4);
            memcpy(&bseq, blk + 8, 8);
            if (bseq != seq || !lfs_block_csum_ok(fs, at, blk))
                break;
            if (magic == LFS_JCOMMIT_MAGIC) {
                lfs_journal_commit c;
                memcpy(&c, blk, sizeof(c));
                ok = c.log_blocks == log_blocks && c.data_csum == data_csum && nt > 0;
                pos = pos + 1 >= jn ? 1 : pos + 1;
                break;
            }
            if (magic != LFS_JDESC_MAGIC)
                break;
            lfs_journal_desc d;
            memcpy(&d, blk, sizeof(d));
            if (d.count == 0 || d.count > LFS_JDESC_MAX || nt + d.count > jn)
                break;
            uint64_t tg[LFS_JDESC_MAX];
            memcpy(tg, blk + 32, 8 * d.count);
            pos = pos + 1 >= jn ? 1 : pos + 1;
            log_blocks++;
            bool bad = false;
            for (uint32_t i = 0; i < d.count; i++) {
                if (tg[i] >= fs->sb.block_count || (tg[i] >= js_blk && tg[i] < js_blk + jn)) {
                    bad = true; // a target inside the journal or off the volume: never apply
                    break;
                }
                if (dev_read(fs, js_blk + pos, 1, copy) < 0) {
                    bad = true;
                    break;
                }
                data_csum = lfs_crc32c(data_csum, copy, LFS_BLOCK_SIZE);
                targets[nt++] = tg[i];
                pos = pos + 1 >= jn ? 1 : pos + 1;
                log_blocks++;
            }
            if (bad)
                break;
        }
        if (!ok)
            break;
        // Verified: apply the copies.
        uint32_t p = start;
        uint32_t ti = 0;
        while (ti < nt) {
            if ((r = dev_read(fs, js_blk + p, 1, blk)) < 0)
                goto out;
            lfs_journal_desc d;
            memcpy(&d, blk, sizeof(d));
            p = p + 1 >= jn ? 1 : p + 1;
            for (uint32_t i = 0; i < d.count; i++) {
                if ((r = dev_read(fs, js_blk + p, 1, copy)) < 0 || (r = dev_write(fs, targets[ti++], 1, copy)) < 0)
                    goto out;
                p = p + 1 >= jn ? 1 : p + 1;
            }
        }
        applied_any = true;
        (*ntx)++;
        seq++;
    }
    if (applied_any) {
        if ((r = dev_flush(fs)) < 0)
            goto out;
    }
    fs->jseq = seq;
    if (applied_any || js.tail_seq != seq || js.tail != 1) {
        jsb_write_buf(fs, blk, seq);
        if ((r = dev_write(fs, js_blk, 1, blk)) < 0)
            goto out;
        r = dev_flush(fs);
    }
out:
    free(blk);
    free(copy);
    free(targets);
    return r;
}
