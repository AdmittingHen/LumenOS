// SPDX-License-Identifier: MIT
// Extent trees: a B+tree from file block to disk block, rooted in the inode (6 entries), 254 entries per node.
#include "lfs_internal.h"

#define MAXDEPTH 6

typedef struct pnode {
    lfs_buf *b; /* NULL for the root (inside the inode) */
    uint8_t *base;
    int idx;
} pnode;

typedef struct epath {
    pnode n[MAXDEPTH + 2];
    int depth; /* n[0] root … n[depth] leaf */
} epath;

static inline lfs_ext_header *H(uint8_t *base) { return (lfs_ext_header *)base; }
static inline lfs_extent *E(uint8_t *base, int i) { return (lfs_extent *)(base + 16 + 16 * i); }
static inline lfs_ext_index *X(uint8_t *base, int i) { return (lfs_ext_index *)(base + 16 + 16 * i); }
static inline uint32_t elen(const lfs_extent *e) { return e->len & LFS_EXT_MAX_LEN; }
static inline uint64_t eend(const lfs_extent *e) { return (uint64_t)e->logical + elen(e); }
static inline uint32_t first_key(uint8_t *base) { return *(uint32_t *)(base + 16); }

int lfs_ext_init(lfs_inode *in)
{
    memset(in->data, 0, sizeof(in->data));
    lfs_ext_header *h = H(in->data);
    h->magic = LFS_EXT_MAGIC;
    h->max = LFS_EXT_ROOT_MAX;
    in->flags |= LFS_IFL_EXTENTS;
    return 0;
}

static bool hdr_ok(const lfs_ext_header *h, bool root, int depth)
{
    return h->magic == LFS_EXT_MAGIC && h->max == (root ? LFS_EXT_ROOT_MAX : LFS_EXT_NODE_MAX) &&
           h->entries <= h->max && (depth < 0 || h->depth == depth) && h->depth <= MAXDEPTH;
}

static void path_release(lfs_fs *fs, epath *p)
{
    for (int i = 1; i <= p->depth; i++)
        if (p->n[i].b) {
            lfs_brelse(fs, p->n[i].b);
            p->n[i].b = NULL;
        }
}

static void pdirty(lfs_fs *fs, epath *p, int L)
{
    if (p->n[L].b)
        lfs_bdirty(fs, p->n[L].b);
}

/* Walk to the leaf for lblk. Leaf idx = number of extents with logical ≤ lblk. */
static int find(lfs_fs *fs, lfs_inode *in, uint32_t lblk, epath *p)
{
    memset(p, 0, sizeof(*p));
    if (!(in->flags & LFS_IFL_EXTENTS) || !hdr_ok(H(in->data), true, -1))
        return lfs_fail(fs, -EUCLEAN);
    p->n[0].base = in->data;
    p->depth = H(in->data)->depth;
    for (int L = 0; L < p->depth; L++) {
        uint8_t *base = p->n[L].base;
        int n = H(base)->entries;
        if (n == 0) {
            path_release(fs, p);
            return lfs_fail(fs, -EUCLEAN);
        }
        int i = 0;
        while (i + 1 < n && X(base, i + 1)->logical <= lblk)
            i++;
        p->n[L].idx = i;
        lfs_buf *b;
        int r = lfs_bread(fs, X(base, i)->child, BK_CSUM, &b);
        if (r < 0) {
            path_release(fs, p);
            return r;
        }
        p->n[L + 1].b = b;
        p->n[L + 1].base = b->data;
        if (!hdr_ok(H(b->data), false, p->depth - L - 1)) {
            path_release(fs, p);
            return lfs_fail(fs, -EUCLEAN);
        }
    }
    uint8_t *leaf = p->n[p->depth].base;
    int n = H(leaf)->entries, k = 0;
    while (k < n && E(leaf, k)->logical <= lblk)
        k++;
    p->n[p->depth].idx = k;
    return 0;
}

/* The smallest key to the right of the current leaf, if any. */
static bool next_key(epath *p, uint32_t *key)
{
    for (int L = p->depth - 1; L >= 0; L--) {
        uint8_t *base = p->n[L].base;
        if (p->n[L].idx + 1 < H(base)->entries) {
            *key = X(base, p->n[L].idx + 1)->logical;
            return true;
        }
    }
    return false;
}

int lfs_ext_map(lfs_fs *fs, lfs_inode *in, uint32_t lblk, lfs_map *m)
{
    memset(m, 0, sizeof(*m));
    if (!(in->flags & LFS_IFL_EXTENTS)) {
        m->len = LFS_EXT_MAX_LEN;
        return 0;
    }
    epath p;
    int r = find(fs, in, lblk, &p);
    if (r < 0)
        return r;
    uint8_t *leaf = p.n[p.depth].base;
    int k = p.n[p.depth].idx, n = H(leaf)->entries;
    if (k > 0 && lblk < eend(E(leaf, k - 1))) {
        lfs_extent *e = E(leaf, k - 1);
        m->physical = e->physical + (lblk - e->logical);
        m->len = (uint32_t)(eend(e) - lblk);
        m->unwritten = e->len & LFS_EXT_UNWRITTEN;
    } else {
        uint64_t next;
        uint32_t key;
        if (k < n)
            next = E(leaf, k)->logical;
        else if (next_key(&p, &key))
            next = key;
        else
            next = (uint64_t)lblk + LFS_EXT_MAX_LEN;
        m->len = (uint32_t)lfs_min64(next - lblk, LFS_EXT_MAX_LEN);
    }
    path_release(fs, &p);
    return 0;
}

static int new_node(lfs_fs *fs, uint64_t ino, lfs_inode *in, int depth, lfs_buf **out)
{
    uint64_t goal = ((ino - 1) / fs->sb.inodes_per_group) * (uint64_t)fs->sb.blocks_per_group;
    uint64_t blk;
    uint32_t got;
    int r = lfs_balloc(fs, goal, 1, &blk, &got);
    if (r < 0)
        return r;
    if ((r = lfs_bget_new(fs, blk, BK_CSUM, out)) < 0) {
        lfs_bfree(fs, blk, 1);
        return r;
    }
    lfs_ext_header *h = H((*out)->data);
    h->magic = LFS_EXT_MAGIC;
    h->max = LFS_EXT_NODE_MAX;
    h->depth = (uint16_t)depth;
    in->blocks++;
    lfs_bdirty(fs, *out);
    return 0;
}

/* After the node at level L got a new first entry, carry the key up while it is a first child. */
static void fix_keys(lfs_fs *fs, epath *p, int L)
{
    while (L > 0) {
        pnode *par = &p->n[L - 1];
        X(par->base, par->idx)->logical = first_key(p->n[L].base);
        pdirty(fs, p, L - 1);
        if (par->idx != 0)
            break;
        L--;
    }
}

static int insert_rec(lfs_fs *fs, uint64_t ino, lfs_inode *in, epath *p, int L, int idx, const uint8_t rec[16])
{
    uint8_t *base = p->n[L].base;
    lfs_ext_header *h = H(base);
    int max = L == 0 ? LFS_EXT_ROOT_MAX : LFS_EXT_NODE_MAX;
    if (h->entries < max) {
        memmove(base + 16 + 16 * (idx + 1), base + 16 + 16 * idx, 16u * (h->entries - idx));
        memcpy(base + 16 + 16 * idx, rec, 16);
        h->entries++;
        pdirty(fs, p, L);
        if (idx == 0)
            fix_keys(fs, p, L);
        return 0;
    }
    lfs_buf *nb;
    int r;
    if (L == 0) { // the root in the inode is full: move its entries into a new node one level down
        if (p->depth >= MAXDEPTH)
            return -EFBIG;
        if ((r = new_node(fs, ino, in, h->depth, &nb)) < 0)
            return r;
        memcpy(nb->data + 16, base + 16, 16u * h->entries);
        H(nb->data)->entries = h->entries;
        h->depth++;
        h->entries = 1;
        X(base, 0)->logical = first_key(nb->data);
        X(base, 0)->reserved = 0;
        X(base, 0)->child = nb->blk;
        memmove(&p->n[2], &p->n[1], sizeof(pnode) * (size_t)p->depth);
        p->n[1] = (pnode){ nb, nb->data, p->n[0].idx };
        p->n[0].idx = 0;
        p->depth++;
        return insert_rec(fs, ino, in, p, 1, idx, rec);
    }
    // Split a full block node in half.
    if ((r = new_node(fs, ino, in, h->depth, &nb)) < 0)
        return r;
    int n = h->entries, half = n / 2;
    memcpy(nb->data + 16, base + 16 + 16 * half, 16u * (n - half));
    H(nb->data)->entries = (uint16_t)(n - half);
    h->entries = (uint16_t)half;
    pdirty(fs, p, L);
    if (idx <= half) {
        memmove(base + 16 + 16 * (idx + 1), base + 16 + 16 * idx, 16u * (half - idx));
        memcpy(base + 16 + 16 * idx, rec, 16);
        h->entries++;
        if (idx == 0)
            fix_keys(fs, p, L);
    } else {
        int j = idx - half;
        lfs_ext_header *nh = H(nb->data);
        memmove(nb->data + 16 + 16 * (j + 1), nb->data + 16 + 16 * j, 16u * (nh->entries - j));
        memcpy(nb->data + 16 + 16 * j, rec, 16);
        nh->entries++;
    }
    uint8_t sep[16] = { 0 };
    lfs_ext_index *s = (lfs_ext_index *)sep;
    s->logical = first_key(nb->data);
    s->child = nb->blk;
    lfs_brelse(fs, nb);
    return insert_rec(fs, ino, in, p, L - 1, p->n[L - 1].idx + 1, sep);
}

static int delete_rec(lfs_fs *fs, lfs_inode *in, epath *p, int L, int idx)
{
    uint8_t *base = p->n[L].base;
    lfs_ext_header *h = H(base);
    memmove(base + 16 + 16 * idx, base + 16 + 16 * (idx + 1), 16u * (h->entries - idx - 1));
    h->entries--;
    memset(base + 16 + 16 * h->entries, 0, 16);
    pdirty(fs, p, L);
    if (h->entries == 0) {
        if (L > 0) { // an empty node goes away
            int r = lfs_bfree(fs, p->n[L].b->blk, 1);
            if (r < 0)
                return r;
            in->blocks--;
            return delete_rec(fs, in, p, L - 1, p->n[L - 1].idx);
        }
        h->depth = 0; // an empty tree
    }
    return 0;
}

/* Pull a lone child into the root while it fits. */
static int collapse_root(lfs_fs *fs, lfs_inode *in)
{
    lfs_ext_header *h = H(in->data);
    while (h->depth > 0 && h->entries == 1) {
        lfs_buf *b;
        uint64_t child = X(in->data, 0)->child;
        int r = lfs_bread(fs, child, BK_CSUM, &b);
        if (r < 0)
            return r;
        lfs_ext_header *ch = H(b->data);
        if (!hdr_ok(ch, false, h->depth - 1)) {
            lfs_brelse(fs, b);
            return lfs_fail(fs, -EUCLEAN);
        }
        if (ch->entries > LFS_EXT_ROOT_MAX) {
            lfs_brelse(fs, b);
            break;
        }
        memcpy(in->data + 16, b->data + 16, 16u * ch->entries);
        memset(in->data + 16 + 16 * ch->entries, 0, 16u * (LFS_EXT_ROOT_MAX - ch->entries));
        h->entries = ch->entries;
        h->depth = ch->depth;
        lfs_brelse(fs, b);
        if ((r = lfs_bfree(fs, child, 1)) < 0)
            return r;
        in->blocks--;
    }
    return 0;
}

static bool same_kind(const lfs_extent *e, bool unwritten) { return !!(e->len & LFS_EXT_UNWRITTEN) == unwritten; }

int lfs_ext_insert(lfs_fs *fs, uint64_t ino, lfs_inode *in, uint32_t lblk, uint32_t len, uint64_t pblk,
                   bool unwritten)
{
    if (len == 0 || len > LFS_EXT_MAX_LEN || (uint64_t)lblk + len > UINT32_MAX + 1ULL || pblk == 0)
        return -EINVAL;
    if (!lfs_space_for(fs, H(in->data)->depth + 2)) // worst case: splits up to a root push-down
        return -ENOSPC;
    epath p;
    int r = find(fs, in, lblk, &p);
    if (r < 0)
        return r;
    int d = p.depth, k = p.n[d].idx;
    uint8_t *leaf = p.n[d].base;
    int n = H(leaf)->entries;
    uint32_t flag = unwritten ? LFS_EXT_UNWRITTEN : 0;
    if ((k > 0 && eend(E(leaf, k - 1)) > lblk) || (k < n && (uint64_t)lblk + len > E(leaf, k)->logical)) {
        path_release(fs, &p);
        return lfs_fail(fs, -EUCLEAN); // the range must be a hole
    }
    bool deleted = false;
    if (k > 0) { // merge into the left neighbour
        lfs_extent *e = E(leaf, k - 1);
        if (eend(e) == lblk && e->physical + elen(e) == pblk && same_kind(e, unwritten) &&
            (uint64_t)elen(e) + len <= LFS_EXT_MAX_LEN) {
            e->len = (elen(e) + len) | flag;
            pdirty(fs, &p, d);
            if (k < n) { // and maybe close the gap to the right one
                lfs_extent *rt = E(leaf, k);
                if (eend(e) == rt->logical && e->physical + elen(e) == rt->physical && same_kind(rt, unwritten) &&
                    (uint64_t)elen(e) + elen(rt) <= LFS_EXT_MAX_LEN) {
                    e->len = (elen(e) + elen(rt)) | flag;
                    if ((r = delete_rec(fs, in, &p, d, k)) < 0)
                        goto out;
                    deleted = true;
                }
            }
            goto out;
        }
    }
    if (k < n) { // merge into the right neighbour
        lfs_extent *rt = E(leaf, k);
        if ((uint64_t)lblk + len == rt->logical && pblk + len == rt->physical && same_kind(rt, unwritten) &&
            (uint64_t)elen(rt) + len <= LFS_EXT_MAX_LEN) {
            rt->logical = lblk;
            rt->physical = pblk;
            rt->len = (elen(rt) + len) | flag;
            pdirty(fs, &p, d);
            if (k == 0)
                fix_keys(fs, &p, d);
            goto out;
        }
    }
    {
        uint8_t rec[16];
        lfs_extent e = { lblk, len | flag, pblk };
        memcpy(rec, &e, 16);
        r = insert_rec(fs, ino, in, &p, d, k, rec);
    }
out:
    path_release(fs, &p);
    if (r == 0 && deleted)
        r = collapse_root(fs, in);
    return r;
}

int lfs_ext_remove(lfs_fs *fs, uint64_t ino, lfs_inode *in, uint32_t lblk, uint64_t len, bool free_data)
{
    if (!(in->flags & LFS_IFL_EXTENTS))
        return 0;
    uint64_t pos = lblk, end = lfs_min64((uint64_t)lblk + len, UINT32_MAX + 1ULL);
    while (pos < end) {
        epath p;
        int r = find(fs, in, (uint32_t)pos, &p);
        if (r < 0)
            return r;
        int d = p.depth, k = p.n[d].idx;
        uint8_t *leaf = p.n[d].base;
        int n = H(leaf)->entries, ei;
        if (k > 0 && eend(E(leaf, k - 1)) > pos)
            ei = k - 1;
        else if (k < n)
            ei = k;
        else {
            uint32_t key;
            bool more = next_key(&p, &key);
            path_release(fs, &p);
            if (!more || key >= end)
                return 0;
            pos = key;
            continue;
        }
        lfs_extent *e = E(leaf, ei);
        if (e->logical >= end) {
            path_release(fs, &p);
            return 0;
        }
        uint64_t el = e->logical, ee = eend(e), ph = e->physical;
        uint32_t flag = e->len & LFS_EXT_UNWRITTEN;
        uint64_t a = el > pos ? el : pos, b = ee < end ? ee : end;
        bool deleted = false;
        if (a == el && b == ee) {
            r = delete_rec(fs, in, &p, d, ei);
            deleted = true;
        } else if (a == el) {
            e->logical = (uint32_t)b;
            e->physical = ph + (b - el);
            e->len = (uint32_t)(ee - b) | flag;
            pdirty(fs, &p, d);
        } else if (b == ee) {
            e->len = (uint32_t)(a - el) | flag;
            pdirty(fs, &p, d);
        } else { // a hole in the middle: keep both ends
            if (!lfs_space_for(fs, H(in->data)->depth + 2)) {
                path_release(fs, &p);
                return -ENOSPC;
            }
            e->len = (uint32_t)(a - el) | flag;
            pdirty(fs, &p, d);
            uint8_t rec[16];
            lfs_extent right = { (uint32_t)b, (uint32_t)(ee - b) | flag, ph + (b - el) };
            memcpy(rec, &right, 16);
            r = insert_rec(fs, ino, in, &p, d, ei + 1, rec);
        }
        path_release(fs, &p);
        if (r == 0 && free_data) {
            r = lfs_bfree(fs, ph + (a - el), b - a);
            if (r == 0)
                in->blocks -= b - a;
        }
        if (r == 0 && deleted)
            r = collapse_root(fs, in);
        if (r < 0)
            return r;
        pos = b;
    }
    return 0;
}

int lfs_ext_mark_written(lfs_fs *fs, uint64_t ino, lfs_inode *in, uint32_t lblk, uint32_t len)
{
    uint64_t pos = lblk, end = (uint64_t)lblk + len;
    while (pos < end) {
        lfs_map m;
        int r = lfs_ext_map(fs, in, (uint32_t)pos, &m);
        if (r < 0)
            return r;
        if (!m.physical)
            return lfs_fail(fs, -EUCLEAN);
        uint32_t n = lfs_min32(m.len, end - pos);
        if (m.unwritten) {
            if ((r = lfs_ext_remove(fs, ino, in, (uint32_t)pos, n, false)) < 0 ||
                (r = lfs_ext_insert(fs, ino, in, (uint32_t)pos, n, m.physical, false)) < 0)
                return r;
        }
        pos += n;
    }
    return 0;
}

int lfs_ext_last(lfs_fs *fs, const lfs_inode *in, lfs_extent *out)
{
    if (!(in->flags & LFS_IFL_EXTENTS))
        return 0;
    const uint8_t *base = in->data;
    if (!hdr_ok((const lfs_ext_header *)base, true, -1))
        return lfs_fail(fs, -EUCLEAN);
    int depth = ((const lfs_ext_header *)base)->depth;
    lfs_buf *held = NULL;
    for (int L = 0; L < depth; L++) {
        int n = ((const lfs_ext_header *)base)->entries;
        if (n == 0) {
            lfs_brelse(fs, held);
            return lfs_fail(fs, -EUCLEAN);
        }
        uint64_t child = ((const lfs_ext_index *)(base + 16 + 16 * (n - 1)))->child;
        lfs_buf *b;
        int r = lfs_bread(fs, child, BK_CSUM, &b);
        lfs_brelse(fs, held);
        if (r < 0)
            return r;
        held = b;
        base = b->data;
        if (!hdr_ok((const lfs_ext_header *)base, false, depth - L - 1)) {
            lfs_brelse(fs, held);
            return lfs_fail(fs, -EUCLEAN);
        }
    }
    int n = ((const lfs_ext_header *)base)->entries;
    if (n)
        memcpy(out, base + 16 + 16 * (n - 1), sizeof(*out));
    lfs_brelse(fs, held);
    return n ? 1 : 0;
}

static int walk(lfs_fs *fs, const uint8_t *base, bool root, int depth, uint64_t blk, lfs_ext_visit fn, void *ctx,
                int level)
{
    if (level > MAXDEPTH)
        return lfs_fail(fs, -EUCLEAN);
    const lfs_ext_header *h = (const lfs_ext_header *)base;
    if (!hdr_ok(h, root, depth))
        return lfs_fail(fs, -EUCLEAN);
    if (!root) {
        int r = fn(ctx, h->depth, blk, NULL);
        if (r)
            return r;
    }
    for (int i = 0; i < h->entries; i++) {
        if (h->depth == 0) {
            lfs_extent e;
            memcpy(&e, base + 16 + 16 * i, sizeof(e));
            int r = fn(ctx, 0, blk, &e);
            if (r)
                return r;
            continue;
        }
        lfs_ext_index x;
        memcpy(&x, base + 16 + 16 * i, sizeof(x));
        lfs_buf *b;
        int r = lfs_bread(fs, x.child, BK_CSUM, &b);
        if (r < 0)
            return r;
        r = walk(fs, b->data, false, h->depth - 1, x.child, fn, ctx, level + 1);
        lfs_brelse(fs, b);
        if (r)
            return r;
    }
    return 0;
}

int lfs_ext_walk(lfs_fs *fs, const lfs_inode *in, lfs_ext_visit fn, void *ctx)
{
    if (!(in->flags & LFS_IFL_EXTENTS))
        return 0;
    return walk(fs, in->data, true, -1, 0, fn, ctx, 0);
}
