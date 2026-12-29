// SPDX-License-Identifier: MIT
// Directories: B+trees keyed by (SipHash of the name, name), docs/lumenfs-format.md §7.
#include "lfs_internal.h"

#define MAXD 8
#define INNER_MAX (LFS_DIR_SPACE / 16)

typedef struct dent {
    uint64_t hash, ino;
    uint8_t type, len;
    const char *name;
} dent;

typedef struct dpath {
    lfs_buf *b[MAXD + 1];
    int idx[MAXD + 1];
    int depth; /* b[0] root … b[depth] leaf */
} dpath;

static inline lfs_dir_node *NH(lfs_buf *b) { return (lfs_dir_node *)b->data; }
static inline lfs_dir_root *DR(lfs_inode *in) { return (lfs_dir_root *)in->data; }
static inline const lfs_dir_root *DRc(const lfs_inode *in) { return (const lfs_dir_root *)in->data; }

bool lfs_name_ok(const char *name, size_t len)
{
    if (len == 0 || len > LFS_NAME_MAX)
        return false;
    if ((len == 1 && name[0] == '.') || (len == 2 && name[0] == '.' && name[1] == '.'))
        return false;
    for (size_t i = 0; i < len; i++)
        if (name[i] == '/' || name[i] == 0)
            return false;
    return true;
}

int lfs_dir_init(lfs_inode *in, uint64_t parent)
{
    memset(in->data, 0, sizeof(in->data));
    DR(in)->parent = parent;
    in->flags |= LFS_IFL_DIR_BTREE;
    return 0;
}

static uint64_t rd64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}
static void wr64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

/* Parse leaf entry at byte offset off (relative to the node); returns its size or 0 if malformed. */
static size_t leaf_ent(const uint8_t *node, uint32_t used, uint32_t off, dent *e)
{
    if (off + LFS_DIRENT_FIXED > used)
        return 0;
    const uint8_t *p = node + LFS_DIR_HDR + off;
    e->hash = rd64(p);
    e->ino = rd64(p + 8);
    e->type = p[16];
    e->len = p[17];
    e->name = (const char *)p + 18;
    if (e->len == 0 || off + LFS_DIRENT_FIXED + e->len > used)
        return 0;
    return LFS_DIRENT_FIXED + e->len;
}

static int key_cmp(uint64_t h1, const char *n1, size_t l1, uint64_t h2, const char *n2, size_t l2)
{
    if (h1 != h2)
        return h1 < h2 ? -1 : 1;
    size_t m = l1 < l2 ? l1 : l2;
    int c = memcmp(n1, n2, m);
    if (c)
        return c;
    return l1 < l2 ? -1 : l1 > l2;
}

static bool node_ok(lfs_buf *b, int level)
{
    lfs_dir_node *h = NH(b);
    if (h->level != level || h->used > LFS_DIR_SPACE)
        return false;
    if (level == 0) {
        if (h->magic != LFS_DIR_LEAF_MAGIC)
            return false;
        uint32_t off = 0;
        dent prev = { 0 }, e;
        for (int i = 0; i < h->count; i++) {
            size_t n = leaf_ent(b->data, h->used, off, &e);
            if (!n || e.ino == 0 || (i && key_cmp(prev.hash, prev.name, prev.len, e.hash, e.name, e.len) >= 0))
                return false;
            prev = e;
            off += (uint32_t)n;
        }
        return off == h->used;
    }
    if (h->magic != LFS_DIR_INNER_MAGIC || h->count == 0 || h->used != 16u * h->count || h->count > INNER_MAX)
        return false;
    for (int i = 1; i < h->count; i++)
        if (rd64(b->data + LFS_DIR_HDR + 16 * i) <= rd64(b->data + LFS_DIR_HDR + 16 * (i - 1)))
            return false;
    return true;
}

bool lfs_dir_node_valid(const uint8_t *node, int level)
{
    lfs_buf b = { .data = (uint8_t *)node };
    return node_ok(&b, level);
}

static int load(lfs_fs *fs, uint64_t blk, int level, lfs_buf **out)
{
    int r = lfs_bread(fs, blk, BK_CSUM, out);
    if (r < 0)
        return r;
    if (!node_ok(*out, level)) {
        lfs_brelse(fs, *out);
        return lfs_fail(fs, -EUCLEAN);
    }
    return 0;
}

static void dpath_release(lfs_fs *fs, dpath *p)
{
    for (int i = 0; i <= p->depth; i++)
        if (p->b[i]) {
            lfs_brelse(fs, p->b[i]);
            p->b[i] = NULL;
        }
}

/* Descend to the leaf that holds (or would hold) hash. Root must be non-zero. */
static int find_leaf(lfs_fs *fs, const lfs_inode *dir, uint64_t hash, dpath *p)
{
    memset(p, 0, sizeof(*p));
    const lfs_dir_root *dr = DRc(dir);
    if (dr->depth > MAXD)
        return lfs_fail(fs, -EUCLEAN);
    p->depth = (int)dr->depth;
    uint64_t blk = dr->root;
    for (int L = 0; L <= p->depth; L++) {
        int level = p->depth - L;
        int r = load(fs, blk, level, &p->b[L]);
        if (r < 0) {
            dpath_release(fs, p);
            return r;
        }
        if (level == 0)
            break;
        lfs_dir_node *h = NH(p->b[L]);
        int i = 0;
        while (i + 1 < h->count && rd64(p->b[L]->data + LFS_DIR_HDR + 16 * (i + 1)) <= hash)
            i++;
        p->idx[L] = i;
        blk = rd64(p->b[L]->data + LFS_DIR_HDR + 16 * i + 8);
    }
    return 0;
}

int lfs_dir_lookup(lfs_fs *fs, lfs_inode *dir, const char *name, size_t len, uint64_t *ino, unsigned *type)
{
    if (!(dir->flags & LFS_IFL_DIR_BTREE))
        return lfs_fail(fs, -EUCLEAN);
    if (!DR(dir)->root)
        return -ENOENT;
    uint64_t h = lfs_name_hash(fs->sb.hash_seed, name, len);
    dpath p;
    int r = find_leaf(fs, dir, h, &p);
    if (r < 0)
        return r;
    lfs_buf *leaf = p.b[p.depth];
    lfs_dir_node *nh = NH(leaf);
    uint32_t off = 0;
    r = -ENOENT;
    for (int i = 0; i < nh->count; i++) {
        dent e;
        off += (uint32_t)leaf_ent(leaf->data, nh->used, off, &e);
        if (e.hash > h)
            break;
        if (e.hash == h && e.len == len && !memcmp(e.name, name, len)) {
            *ino = e.ino;
            if (type)
                *type = e.type;
            r = 0;
            break;
        }
    }
    dpath_release(fs, &p);
    return r;
}

static int new_node(lfs_fs *fs, uint64_t dino, lfs_inode *dir, int level, lfs_buf **out)
{
    uint64_t goal = ((dino - 1) / fs->sb.inodes_per_group) * (uint64_t)fs->sb.blocks_per_group, blk;
    uint32_t got;
    int r = lfs_balloc(fs, goal, 1, &blk, &got);
    if (r < 0)
        return r;
    if ((r = lfs_bget_new(fs, blk, BK_CSUM, out)) < 0) {
        lfs_bfree(fs, blk, 1);
        return r;
    }
    lfs_dir_node *h = NH(*out);
    h->magic = level ? LFS_DIR_INNER_MAGIC : LFS_DIR_LEAF_MAGIC;
    h->level = (uint16_t)level;
    dir->blocks++;
    lfs_bdirty(fs, *out);
    return 0;
}

/* Insert (hash, child) into the internal node at path level L, position idx; split upwards as needed. */
static int inner_insert(lfs_fs *fs, uint64_t dino, lfs_inode *dir, dpath *p, int L, int idx, uint64_t hash,
                        uint64_t child)
{
    if (L < 0) { // the old root split: grow a new root above it
        lfs_buf *nr;
        int r = new_node(fs, dino, dir, (int)DR(dir)->depth + 1, &nr);
        if (r < 0)
            return r;
        lfs_dir_node *h = NH(nr);
        lfs_buf *old = p->b[0];
        // The first key of every node on the leftmost path is 0 ("minus infinity"): smaller hashes route there.
        wr64(nr->data + LFS_DIR_HDR, 0);
        wr64(nr->data + LFS_DIR_HDR + 8, old->blk);
        wr64(nr->data + LFS_DIR_HDR + 16, hash);
        wr64(nr->data + LFS_DIR_HDR + 24, child);
        h->count = 2;
        h->used = 32;
        DR(dir)->root = nr->blk;
        DR(dir)->depth++;
        lfs_brelse(fs, nr);
        return 0;
    }
    lfs_buf *b = p->b[L];
    lfs_dir_node *h = NH(b);
    uint8_t *base = b->data + LFS_DIR_HDR;
    if (h->count < INNER_MAX) {
        memmove(base + 16 * (idx + 1), base + 16 * idx, 16u * (h->count - idx));
        wr64(base + 16 * idx, hash);
        wr64(base + 16 * idx + 8, child);
        h->count++;
        h->used += 16;
        lfs_bdirty(fs, b);
        return 0;
    }
    lfs_buf *nb;
    int r = new_node(fs, dino, dir, h->level, &nb);
    if (r < 0)
        return r;
    int n = h->count, half = n / 2;
    uint8_t *nbase = nb->data + LFS_DIR_HDR;
    memcpy(nbase, base + 16 * half, 16u * (n - half));
    NH(nb)->count = (uint16_t)(n - half);
    NH(nb)->used = 16u * (n - half);
    h->count = (uint16_t)half;
    h->used = 16u * half;
    memset(base + 16 * half, 0, 16u * (n - half));
    if (idx <= half) {
        memmove(base + 16 * (idx + 1), base + 16 * idx, 16u * (half - idx));
        wr64(base + 16 * idx, hash);
        wr64(base + 16 * idx + 8, child);
        h->count++;
        h->used += 16;
    } else {
        int j = idx - half;
        memmove(nbase + 16 * (j + 1), nbase + 16 * j, 16u * (NH(nb)->count - j));
        wr64(nbase + 16 * j, hash);
        wr64(nbase + 16 * j + 8, child);
        NH(nb)->count++;
        NH(nb)->used += 16;
    }
    lfs_bdirty(fs, b);
    uint64_t sep = rd64(nbase), nblk = nb->blk;
    lfs_brelse(fs, nb);
    return inner_insert(fs, dino, dir, p, L - 1, L ? p->idx[L - 1] + 1 : 0, sep, nblk);
}

typedef struct ent_rec {
    uint64_t hash;
    uint32_t off, size; /* in a scratch buffer */
} ent_rec;

int lfs_dir_add(lfs_fs *fs, uint64_t dino, lfs_inode *dir, const char *name, size_t len, uint64_t ino, unsigned type)
{
    if (!lfs_name_ok(name, len))
        return len > LFS_NAME_MAX ? -ENAMETOOLONG : -EINVAL;
    if (!(dir->flags & LFS_IFL_DIR_BTREE))
        return lfs_fail(fs, -EUCLEAN);
    uint64_t h = lfs_name_hash(fs->sb.hash_seed, name, len);
    size_t esz = LFS_DIRENT_FIXED + len;
    int r;
    if (!lfs_space_for(fs, DR(dir)->depth + 3)) // worst case: a leaf split up to a new root
        return -ENOSPC;
    if (!DR(dir)->root) {
        lfs_buf *leaf;
        if ((r = new_node(fs, dino, dir, 0, &leaf)) < 0)
            return r;
        DR(dir)->root = leaf->blk;
        DR(dir)->depth = 0;
        lfs_brelse(fs, leaf);
    }
    dpath p;
    if ((r = find_leaf(fs, dir, h, &p)) < 0)
        return r;
    lfs_buf *leaf = p.b[p.depth];
    lfs_dir_node *nh = NH(leaf);
    // Find the insertion offset and reject duplicates.
    uint32_t off = 0, ins_off = nh->used;
    for (int i = 0; i < nh->count; i++) {
        dent e;
        size_t n = leaf_ent(leaf->data, nh->used, off, &e);
        int c = key_cmp(h, name, len, e.hash, e.name, e.len);
        if (c == 0) {
            dpath_release(fs, &p);
            return -EEXIST;
        }
        if (c < 0) {
            ins_off = off;
            break;
        }
        off += (uint32_t)n;
    }
    uint8_t rec[LFS_DIRENT_FIXED + LFS_NAME_MAX];
    wr64(rec, h);
    wr64(rec + 8, ino);
    rec[16] = (uint8_t)type;
    rec[17] = (uint8_t)len;
    memcpy(rec + 18, name, len);
    uint8_t *ebase = leaf->data + LFS_DIR_HDR;
    if (nh->used + esz <= LFS_DIR_SPACE) {
        memmove(ebase + ins_off + esz, ebase + ins_off, nh->used - ins_off);
        memcpy(ebase + ins_off, rec, esz);
        nh->used += (uint32_t)esz;
        nh->count++;
        lfs_bdirty(fs, leaf);
        DR(dir)->entries++;
        dpath_release(fs, &p);
        return 0;
    }
    // Split: lay out all entries plus the new one in a scratch buffer, pick a boundary between different hashes.
    uint8_t *tmp = malloc(LFS_DIR_SPACE + esz);
    ent_rec *recs = malloc(sizeof(ent_rec) * (nh->count + 1u));
    if (!tmp || !recs) {
        free(tmp);
        free(recs);
        dpath_release(fs, &p);
        return -ENOMEM;
    }
    memcpy(tmp, ebase, ins_off);
    memcpy(tmp + ins_off, rec, esz);
    memcpy(tmp + ins_off + esz, ebase + ins_off, nh->used - ins_off);
    uint32_t total = nh->used + (uint32_t)esz, o = 0;
    int n = 0;
    while (o < total) {
        dent e;
        size_t s = leaf_ent(tmp - LFS_DIR_HDR, total, o, &e);
        recs[n++] = (ent_rec){ e.hash, o, (uint32_t)s };
        o += (uint32_t)s;
    }
    int best = -1;
    uint32_t best_diff = UINT32_MAX;
    for (int i = 1; i < n; i++) {
        if (recs[i].hash == recs[i - 1].hash)
            continue;
        uint32_t left = recs[i].off, diff = left > total - left ? left - (total - left) : (total - left) - left;
        if (left <= LFS_DIR_SPACE && total - left <= LFS_DIR_SPACE && diff < best_diff) {
            best = i;
            best_diff = diff;
        }
    }
    if (best < 0) { // > a leaf of names sharing one 63-bit keyed hash: cannot happen in practice
        free(tmp);
        free(recs);
        dpath_release(fs, &p);
        return -ENOSPC;
    }
    lfs_buf *nb;
    if ((r = new_node(fs, dino, dir, 0, &nb)) < 0) {
        free(tmp);
        free(recs);
        dpath_release(fs, &p);
        return r;
    }
    uint32_t split = recs[best].off;
    memset(ebase, 0, LFS_DIR_SPACE);
    memcpy(ebase, tmp, split);
    nh->used = split;
    nh->count = (uint16_t)best;
    lfs_dir_node *nn = NH(nb);
    memcpy(nb->data + LFS_DIR_HDR, tmp + split, total - split);
    nn->used = total - split;
    nn->count = (uint16_t)(n - best);
    // sibling links: leaf <-> nb <-> old next
    nn->prev = leaf->blk;
    nn->next = nh->next;
    if (nh->next) {
        lfs_buf *nx;
        if ((r = load(fs, nh->next, 0, &nx)) == 0) {
            NH(nx)->prev = nb->blk;
            lfs_bdirty(fs, nx);
            lfs_brelse(fs, nx);
        }
    }
    nh->next = nb->blk;
    lfs_bdirty(fs, leaf);
    uint64_t sep = recs[best].hash, nblk = nb->blk;
    lfs_brelse(fs, nb);
    free(tmp);
    free(recs);
    if (r == 0)
        r = inner_insert(fs, dino, dir, &p, p.depth - 1, p.depth ? p.idx[p.depth - 1] + 1 : 0, sep, nblk);
    if (r == 0)
        DR(dir)->entries++;
    dpath_release(fs, &p);
    return r;
}

/* Remove entry idx from the internal node at level L; free empty nodes upwards. */
static int inner_remove(lfs_fs *fs, lfs_inode *dir, dpath *p, int L, int idx)
{
    lfs_buf *b = p->b[L];
    lfs_dir_node *h = NH(b);
    uint8_t *base = b->data + LFS_DIR_HDR;
    uint64_t key0 = rd64(base);
    memmove(base + 16 * idx, base + 16 * (idx + 1), 16u * (h->count - idx - 1));
    h->count--;
    h->used -= 16;
    memset(base + 16 * h->count, 0, 16);
    if (idx == 0 && h->count) // the new first child inherits the old lower bound
        wr64(base, key0);
    lfs_bdirty(fs, b);
    if (h->count == 0) {
        int r = lfs_bfree(fs, b->blk, 1);
        if (r < 0)
            return r;
        dir->blocks--;
        if (L == 0) {
            DR(dir)->root = 0;
            DR(dir)->depth = 0;
            return 0;
        }
        return inner_remove(fs, dir, p, L - 1, p->idx[L - 1]);
    }
    return 0;
}

static int collapse(lfs_fs *fs, lfs_inode *dir)
{
    while (DR(dir)->root && DR(dir)->depth > 0) {
        lfs_buf *b;
        int r = load(fs, DR(dir)->root, (int)DR(dir)->depth, &b);
        if (r < 0)
            return r;
        if (NH(b)->count != 1) {
            lfs_brelse(fs, b);
            break;
        }
        uint64_t child = rd64(b->data + LFS_DIR_HDR + 8), old = b->blk;
        lfs_brelse(fs, b);
        if ((r = lfs_bfree(fs, old, 1)) < 0)
            return r;
        dir->blocks--;
        DR(dir)->root = child;
        DR(dir)->depth--;
        // The new root's leftmost path may carry real keys (it was a right-hand node): make them "minus infinity".
        uint64_t blk = child;
        for (int level = (int)DR(dir)->depth; level > 0; level--) {
            lfs_buf *n;
            if ((r = load(fs, blk, level, &n)) < 0)
                return r;
            if (rd64(n->data + LFS_DIR_HDR) != 0) {
                wr64(n->data + LFS_DIR_HDR, 0);
                lfs_bdirty(fs, n);
            }
            blk = rd64(n->data + LFS_DIR_HDR + 8);
            lfs_brelse(fs, n);
        }
    }
    return 0;
}

static int find_entry(lfs_fs *fs, lfs_inode *dir, const char *name, size_t len, dpath *p, uint32_t *off_out,
                      dent *e_out)
{
    if (!(dir->flags & LFS_IFL_DIR_BTREE))
        return lfs_fail(fs, -EUCLEAN);
    if (!DR(dir)->root)
        return -ENOENT;
    uint64_t h = lfs_name_hash(fs->sb.hash_seed, name, len);
    int r = find_leaf(fs, dir, h, p);
    if (r < 0)
        return r;
    lfs_buf *leaf = p->b[p->depth];
    lfs_dir_node *nh = NH(leaf);
    uint32_t off = 0;
    for (int i = 0; i < nh->count; i++) {
        dent e;
        size_t n = leaf_ent(leaf->data, nh->used, off, &e);
        if (e.hash == h && e.len == len && !memcmp(e.name, name, len)) {
            *off_out = off;
            *e_out = e;
            return 0;
        }
        off += (uint32_t)n;
    }
    dpath_release(fs, p);
    return -ENOENT;
}

int lfs_dir_set(lfs_fs *fs, uint64_t dino, lfs_inode *dir, const char *name, size_t len, uint64_t ino, unsigned type)
{
    (void)dino;
    dpath p;
    uint32_t off;
    dent e;
    int r = find_entry(fs, dir, name, len, &p, &off, &e);
    if (r < 0)
        return r;
    lfs_buf *leaf = p.b[p.depth];
    uint8_t *rec = leaf->data + LFS_DIR_HDR + off;
    wr64(rec + 8, ino);
    rec[16] = (uint8_t)type;
    lfs_bdirty(fs, leaf);
    dpath_release(fs, &p);
    return 0;
}

int lfs_dir_remove(lfs_fs *fs, uint64_t dino, lfs_inode *dir, const char *name, size_t len)
{
    (void)dino;
    dpath p;
    uint32_t off;
    dent e;
    int r = find_entry(fs, dir, name, len, &p, &off, &e);
    if (r < 0)
        return r;
    lfs_buf *leaf = p.b[p.depth];
    lfs_dir_node *nh = NH(leaf);
    uint8_t *ebase = leaf->data + LFS_DIR_HDR;
    uint32_t sz = LFS_DIRENT_FIXED + e.len;
    memmove(ebase + off, ebase + off + sz, nh->used - off - sz);
    nh->used -= sz;
    nh->count--;
    memset(ebase + nh->used, 0, sz);
    lfs_bdirty(fs, leaf);
    DR(dir)->entries--;
    if (nh->count == 0) { // unlink and free the empty leaf
        uint64_t prev = nh->prev, next = nh->next;
        if (prev) {
            lfs_buf *b;
            if ((r = load(fs, prev, 0, &b)) == 0) {
                NH(b)->next = next;
                lfs_bdirty(fs, b);
                lfs_brelse(fs, b);
            }
        }
        if (r == 0 && next) {
            lfs_buf *b;
            if ((r = load(fs, next, 0, &b)) == 0) {
                NH(b)->prev = prev;
                lfs_bdirty(fs, b);
                lfs_brelse(fs, b);
            }
        }
        if (r == 0 && (r = lfs_bfree(fs, leaf->blk, 1)) == 0) {
            dir->blocks--;
            if (p.depth == 0) {
                DR(dir)->root = 0;
                DR(dir)->depth = 0;
            } else
                r = inner_remove(fs, dir, &p, p.depth - 1, p.idx[p.depth - 1]);
        }
    }
    dpath_release(fs, &p);
    if (r == 0)
        r = collapse(fs, dir);
    return r;
}

int lfs_dir_iter(lfs_fs *fs, const lfs_inode *dir, uint64_t start, lfs_readdir_cb cb, void *ctx)
{
    if (!(dir->flags & LFS_IFL_DIR_BTREE))
        return lfs_fail(fs, -EUCLEAN);
    if (!DRc(dir)->root)
        return 0;
    dpath p;
    int r = find_leaf(fs, dir, start, &p);
    if (r < 0)
        return r;
    lfs_buf *leaf = p.b[p.depth];
    p.b[p.depth] = NULL;
    dpath_release(fs, &p);
    uint32_t guard = 0;
    while (leaf) {
        lfs_dir_node *nh = NH(leaf);
        uint32_t off = 0;
        for (int i = 0; i < nh->count; i++) {
            dent e;
            off += (uint32_t)leaf_ent(leaf->data, nh->used, off, &e);
            if (e.hash < start)
                continue;
            if (cb(ctx, e.name, e.len, e.ino, e.type, e.hash + 1)) {
                lfs_brelse(fs, leaf);
                return 0;
            }
        }
        uint64_t next = nh->next;
        lfs_brelse(fs, leaf);
        leaf = NULL;
        if (next) {
            if (++guard > fs->sb.block_count) // a sibling loop
                return lfs_fail(fs, -EUCLEAN);
            if ((r = load(fs, next, 0, &leaf)) < 0)
                return r;
        }
    }
    return 0;
}

static int walk(lfs_fs *fs, uint64_t blk, int level, lfs_dir_node_visit fn, void *ctx, int guard)
{
    if (guard > MAXD)
        return lfs_fail(fs, -EUCLEAN);
    lfs_buf *b;
    int r = load(fs, blk, level, &b);
    if (r < 0)
        return r;
    r = fn(ctx, blk, b->data);
    if (r == 0 && level > 0) {
        int n = NH(b)->count;
        for (int i = 0; i < n && r == 0; i++)
            r = walk(fs, rd64(b->data + LFS_DIR_HDR + 16 * i + 8), level - 1, fn, ctx, guard + 1);
    }
    lfs_brelse(fs, b);
    return r;
}

int lfs_dir_walk_nodes(lfs_fs *fs, const lfs_inode *dir, lfs_dir_node_visit fn, void *ctx)
{
    if (!(dir->flags & LFS_IFL_DIR_BTREE))
        return lfs_fail(fs, -EUCLEAN);
    if (!DRc(dir)->root)
        return 0;
    if (DRc(dir)->depth > MAXD)
        return lfs_fail(fs, -EUCLEAN);
    return walk(fs, DRc(dir)->root, (int)DRc(dir)->depth, fn, ctx, 0);
}

typedef struct freectx {
    lfs_fs *fs;
    uint64_t *blks;
    size_t n, cap;
} freectx;

static int collect(void *c, uint64_t blk, const uint8_t *node)
{
    (void)node;
    freectx *f = c;
    if (f->n == f->cap) {
        size_t cap = f->cap ? f->cap * 2 : 16;
        uint64_t *p = realloc(f->blks, cap * sizeof(uint64_t));
        if (!p)
            return -ENOMEM;
        f->blks = p;
        f->cap = cap;
    }
    f->blks[f->n++] = blk;
    return 0;
}

int lfs_dir_free_all(lfs_fs *fs, uint64_t dino, lfs_inode *dir)
{
    (void)dino;
    freectx f = { fs, NULL, 0, 0 };
    int r = lfs_dir_walk_nodes(fs, dir, collect, &f);
    for (size_t i = 0; r == 0 && i < f.n; i++) {
        r = lfs_bfree(fs, f.blks[i], 1);
        if (r == 0)
            dir->blocks--;
    }
    free(f.blks);
    if (r == 0) {
        DR(dir)->root = 0;
        DR(dir)->depth = 0;
        DR(dir)->entries = 0;
    }
    return r;
}
