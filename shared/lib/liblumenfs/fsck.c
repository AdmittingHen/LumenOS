// SPDX-License-Identifier: MIT
// fsck: full consistency check and repair. Must never crash or hang on any image: every structure is walked with
// its own bounds checks, and a block already claimed is never descended into again (work is bounded by the volume).
#include "lfs_internal.h"

#include <stdarg.h>
#include <stdio.h>

enum { T_FREE = 0, T_REG, T_DIR, T_LNK, T_SPECIAL, T_BAD };

typedef struct dinfo {
    uint64_t ino, parent; /* parent pointer stored in the directory */
    uint64_t seen_parent; /* the directory whose entry we found first */
    uint32_t nseen, subdirs;
    uint64_t entries;     /* counted in leaves */
    bool tree_bad, reachable;
} dinfo;

typedef struct rment {
    uint64_t dir;
    char name[LFS_NAME_MAX + 1];
    uint64_t set_ino; /* 0: remove; else retarget/retype the entry */
    unsigned set_type;
} rment;

typedef struct ck {
    lfs_fs *fs;
    unsigned flags;
    void (*log)(void *, const char *);
    void *lctx;
    lfs_fsck_report *rep;
    uint64_t nblocks, ninodes;
    uint8_t *bused, *itype, *orph;
    uint16_t *refs;
    dinfo *dirs;
    size_t ndirs, capdirs;
    uint64_t *clear;      /* inodes to wipe */
    size_t nclear, capclear;
    uint64_t *cleartree;  /* inodes whose extent/dir tree is dropped (content lost, inode kept) */
    size_t ncleartree, capcleartree;
    rment *rm;
    size_t nrm, caprm;
    uint64_t *lost;       /* unattached inodes with links: to /lost+found */
    size_t nlost, caplost;
    uint64_t *freeino;    /* unattached inodes with no links: free */
    size_t nfreeino, capfreeino;
    uint64_t *fixlinks;   /* (ino, links) pairs */
    size_t nfix, capfix;
    uint64_t *fixblocks;  /* (ino, blocks) */
    size_t nfixb, capfixb;
    uint64_t *fixentries; /* (dir, entries) */
    size_t nfixe, capfixe;
    bool bitmaps_bad, siblings_bad;
    unsigned errors;
} ck;

#define PUSH(arr, n, cap, val)                                                                                     \
    do {                                                                                                           \
        if ((n) == (cap)) {                                                                                        \
            size_t nc = (cap) ? (cap) * 2 : 64;                                                                    \
            void *np = realloc((arr), nc * sizeof(*(arr)));                                                       \
            if (!np)                                                                                               \
                return -ENOMEM;                                                                                    \
            (arr) = np;                                                                                            \
            (cap) = nc;                                                                                            \
        }                                                                                                          \
        (arr)[(n)++] = (val);                                                                                      \
    } while (0)

static void say(ck *c, bool error, const char *fmt, ...)
{
    if (error) {
        c->errors++;
        c->rep->errors++;
    } else
        c->rep->warnings++;
    if (!c->log)
        return;
    char line[320];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    c->log(c->lctx, line);
}

static inline bool bget(const uint8_t *m, uint64_t i) { return m[i >> 3] >> (i & 7) & 1; }
static inline void bput(uint8_t *m, uint64_t i) { m[i >> 3] |= (uint8_t)(1u << (i & 7)); }

/* Claim [blk, blk+n) for owner. Returns false (after reporting) if any block is out of range or already claimed. */
static bool claim(ck *c, uint64_t blk, uint64_t n, uint64_t owner, const char *what)
{
    if (blk == 0 || blk >= c->nblocks || n > c->nblocks - blk) {
        say(c, true, "inode %llu: %s block %llu is outside the volume", (unsigned long long)owner, what,
            (unsigned long long)blk);
        return false;
    }
    for (uint64_t i = 0; i < n; i++)
        if (bget(c->bused, blk + i)) {
            say(c, true, "inode %llu: %s block %llu is already in use", (unsigned long long)owner, what,
                (unsigned long long)(blk + i));
            return false;
        }
    for (uint64_t i = 0; i < n; i++)
        bput(c->bused, blk + i);
    return true;
}

static dinfo *dfind(ck *c, uint64_t ino)
{
    size_t lo = 0, hi = c->ndirs;
    while (lo < hi) { // dirs are appended in inode order
        size_t mid = (lo + hi) / 2;
        if (c->dirs[mid].ino < ino)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < c->ndirs && c->dirs[lo].ino == ino ? &c->dirs[lo] : NULL;
}

/* ---------------- extent trees ---------------- */

typedef struct extwalk {
    ck *c;
    uint64_t ino, nblk, last_end;
    bool bad;
} extwalk;

static void ext_node(extwalk *w, const uint8_t *base, bool root, int depth, uint64_t lo, uint64_t hi, int level)
{
    const lfs_ext_header *h = (const lfs_ext_header *)base;
    if (h->magic != LFS_EXT_MAGIC || h->max != (root ? LFS_EXT_ROOT_MAX : LFS_EXT_NODE_MAX) || h->entries > h->max ||
        (depth >= 0 && h->depth != depth) || h->depth > 6 || level > 7) {
        say(w->c, true, "inode %llu: bad extent node header", (unsigned long long)w->ino);
        w->bad = true;
        return;
    }
    if (!root && h->entries == 0) {
        say(w->c, true, "inode %llu: empty extent node", (unsigned long long)w->ino);
        w->bad = true;
        return;
    }
    for (int i = 0; i < h->entries && !w->bad; i++) {
        const uint8_t *e = base + 16 + 16 * i;
        uint32_t logical;
        memcpy(&logical, e, 4);
        if (logical < lo || logical >= hi) {
            say(w->c, true, "inode %llu: extent key %u out of order", (unsigned long long)w->ino, logical);
            w->bad = true;
            return;
        }
        if (h->depth == 0) {
            lfs_extent x;
            memcpy(&x, e, sizeof(x));
            uint32_t len = x.len & LFS_EXT_MAX_LEN;
            if (len == 0 || x.logical < w->last_end || (uint64_t)x.logical + len > hi) {
                say(w->c, true, "inode %llu: overlapping or empty extent at %u", (unsigned long long)w->ino, x.logical);
                w->bad = true;
                return;
            }
            if (!claim(w->c, x.physical, len, w->ino, "data")) {
                w->bad = true;
                return;
            }
            w->nblk += len;
            w->last_end = (uint64_t)x.logical + len;
        } else {
            lfs_ext_index x;
            memcpy(&x, e, sizeof(x));
            uint64_t nhi = hi;
            if (i + 1 < h->entries) {
                uint32_t nk;
                memcpy(&nk, base + 16 + 16 * (i + 1), 4);
                if (nk <= x.logical) {
                    say(w->c, true, "inode %llu: extent index keys out of order", (unsigned long long)w->ino);
                    w->bad = true;
                    return;
                }
                nhi = nk;
            }
            if (!claim(w->c, x.child, 1, w->ino, "extent node")) {
                w->bad = true;
                return;
            }
            w->nblk++;
            lfs_buf *b;
            int r = lfs_bread(w->c->fs, x.child, BK_CSUM, &b);
            if (r < 0) {
                say(w->c, true, "inode %llu: extent node %llu unreadable or bad checksum", (unsigned long long)w->ino,
                    (unsigned long long)x.child);
                w->bad = true;
                return;
            }
            // keys may be lower than the child's smallest entry, never higher; the first child takes all below
            ext_node(w, b->data, false, h->depth - 1, i == 0 ? lo : x.logical, nhi, level + 1);
            lfs_brelse(w->c->fs, b);
        }
    }
}

/* ---------------- directory trees ---------------- */

typedef struct dirwalk {
    ck *c;
    uint64_t ino, nblk, entries, prev_leaf;
    bool bad, pass_c;
    dinfo *d;
} dirwalk;

static uint64_t rd64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}

static int entry_check(dirwalk *w, uint64_t hash, uint64_t tino, unsigned type, const char *name, size_t len);

static void dir_node(dirwalk *w, uint64_t blk, int level, uint64_t lo, uint64_t hi, int guard)
{
    ck *c = w->c;
    if (guard > 8 || level > 8) {
        w->bad = true;
        return;
    }
    if (!w->pass_c && !claim(c, blk, 1, w->ino, "directory node")) {
        w->bad = true;
        return;
    }
    if (blk == 0 || blk >= c->nblocks) {
        w->bad = true;
        return;
    }
    lfs_buf *b;
    if (lfs_bread(c->fs, blk, BK_CSUM, &b) < 0) {
        if (!w->pass_c)
            say(c, true, "directory %llu: node %llu unreadable or bad checksum", (unsigned long long)w->ino,
                (unsigned long long)blk);
        w->bad = true;
        return;
    }
    if (!lfs_dir_node_valid(b->data, level)) {
        if (!w->pass_c)
            say(c, true, "directory %llu: node %llu is malformed", (unsigned long long)w->ino, (unsigned long long)blk);
        w->bad = true;
        lfs_brelse(c->fs, b);
        return;
    }
    if (!w->pass_c)
        w->nblk++;
    const lfs_dir_node *h = (const lfs_dir_node *)b->data;
    if (level == 0) {
        uint32_t off = 0;
        for (int i = 0; i < h->count && !w->bad; i++) {
            const uint8_t *p = b->data + LFS_DIR_HDR + off;
            uint64_t eh = rd64(p), ei = rd64(p + 8);
            uint8_t et = p[16], el = p[17];
            if (eh < lo || eh >= hi) {
                if (!w->pass_c)
                    say(c, true, "directory %llu: entry hash out of its node's range", (unsigned long long)w->ino);
                w->bad = true;
                break;
            }
            w->entries++;
            if (w->pass_c && entry_check(w, eh, ei, et, (const char *)p + 18, el) < 0)
                w->bad = true;
            off += LFS_DIRENT_FIXED + el;
        }
        if (w->pass_c) { // sibling chain in key order
            if (h->prev != w->prev_leaf) {
                say(c, true, "directory %llu: leaf %llu has a wrong previous link", (unsigned long long)w->ino,
                    (unsigned long long)blk);
                c->siblings_bad = true;
            }
            if (w->prev_leaf) {
                lfs_buf *pb;
                if (lfs_bread(c->fs, w->prev_leaf, BK_CSUM, &pb) == 0) {
                    if (((const lfs_dir_node *)pb->data)->next != blk) {
                        say(c, true, "directory %llu: leaf %llu has a wrong next link", (unsigned long long)w->ino,
                            (unsigned long long)w->prev_leaf);
                        c->siblings_bad = true;
                    }
                    lfs_brelse(c->fs, pb);
                }
            }
            w->prev_leaf = blk;
        }
    } else {
        for (int i = 0; i < h->count && !w->bad; i++) {
            const uint8_t *p = b->data + LFS_DIR_HDR + 16 * i;
            uint64_t key = rd64(p), child = rd64(p + 8);
            uint64_t nhi = i + 1 < h->count ? rd64(p + 16) : hi;
            if (i > 0 && (key < lo || key >= hi)) {
                if (!w->pass_c)
                    say(c, true, "directory %llu: index key out of range", (unsigned long long)w->ino);
                w->bad = true;
                break;
            }
            dir_node(w, child, level - 1, i == 0 ? lo : key, nhi, guard + 1);
        }
    }
    lfs_brelse(c->fs, b);
}

static int queue_rm(ck *c, uint64_t dir, const char *name, size_t len, uint64_t set_ino, unsigned set_type)
{
    rment e = { .dir = dir, .set_ino = set_ino, .set_type = set_type };
    memcpy(e.name, name, len);
    e.name[len] = 0;
    PUSH(c->rm, c->nrm, c->caprm, e);
    return 0;
}

static unsigned type_dt(uint8_t t, uint16_t mode)
{
    (void)t;
    return lfs_mode_dt(mode);
}

static int entry_check(dirwalk *w, uint64_t hash, uint64_t tino, unsigned type, const char *name, size_t len)
{
    ck *c = w->c;
    uint64_t dino = w->ino;
    char shown[64];
    snprintf(shown, sizeof(shown), "%.*s", (int)(len < 60 ? len : 60), name);
    if (!lfs_name_ok(name, len) || lfs_name_hash(c->fs->sb.hash_seed, name, len) != hash) {
        say(c, true, "directory %llu: entry \"%s\" has a bad name or hash", (unsigned long long)dino, shown);
        return queue_rm(c, dino, name, len, 0, 0);
    }
    if (dino == LFS_ORPHAN_INO) {
        char want[20];
        int n = snprintf(want, sizeof(want), "%c%llx", name[0], (unsigned long long)tino);
        bool kind_ok = name[0] == 'd' || name[0] == 't';
        if (!kind_ok || (size_t)n != len || memcmp(want, name, len) || tino < LFS_FIRST_INO || tino > c->ninodes ||
            c->itype[tino - 1] == T_FREE || c->itype[tino - 1] == T_BAD) {
            say(c, true, "orphan list: stale or malformed entry \"%s\"", shown);
            return queue_rm(c, dino, name, len, 0, 0);
        }
        bput(c->orph, tino - 1);
        return 0;
    }
    if (tino == 0 || tino > c->ninodes || (tino < LFS_FIRST_INO && tino != LFS_ROOT_INO) || tino == dino) {
        say(c, true, "directory %llu: entry \"%s\" points at invalid inode %llu", (unsigned long long)dino, shown,
            (unsigned long long)tino);
        return queue_rm(c, dino, name, len, 0, 0);
    }
    uint8_t t = c->itype[tino - 1];
    if (t == T_FREE || t == T_BAD || tino == LFS_ROOT_INO) {
        say(c, true, "directory %llu: entry \"%s\" points at %s inode %llu", (unsigned long long)dino, shown,
            tino == LFS_ROOT_INO ? "the root" : t == T_FREE ? "a free" : "a damaged", (unsigned long long)tino);
        return queue_rm(c, dino, name, len, 0, 0);
    }
    lfs_inode in;
    bool ok;
    if (lfs_iget_raw(c->fs, tino, &in, &ok) < 0 || !ok)
        return queue_rm(c, dino, name, len, 0, 0);
    if (t == T_DIR) {
        dinfo *td = dfind(c, tino);
        if (!td)
            return queue_rm(c, dino, name, len, 0, 0);
        if (td->nseen++) {
            say(c, true, "directory %llu is linked more than once (again as \"%s\" in %llu)",
                (unsigned long long)tino, shown, (unsigned long long)dino);
            return queue_rm(c, dino, name, len, 0, 0);
        }
        td->seen_parent = dino;
        w->d->subdirs++;
    }
    if (c->refs[tino - 1] < UINT16_MAX)
        c->refs[tino - 1]++;
    unsigned want = type_dt(t, in.mode);
    if (type != want) {
        say(c, true, "directory %llu: entry \"%s\" has the wrong type", (unsigned long long)dino, shown);
        return queue_rm(c, dino, name, len, tino, want);
    }
    return 0;
}

/* ---------------- xattrs ---------------- */

static bool xattr_area_ok(const uint8_t *p, size_t len)
{
    size_t off = 0;
    while (off + 4 <= len && p[off] != 0) {
        uint16_t vlen;
        memcpy(&vlen, p + off + 2, 2);
        if (p[off] > LFS_XA_SYSTEM || off + 4 + p[off + 1] + vlen > len)
            return false;
        off += 4u + p[off + 1] + vlen;
    }
    return true;
}

/* ---------------- the scan ---------------- */

static void reset_scan(ck *c)
{
    memset(c->bused, 0, (c->nblocks + 7) / 8);
    memset(c->itype, 0, c->ninodes);
    memset(c->orph, 0, (c->ninodes + 7) / 8);
    memset(c->refs, 0, c->ninodes * sizeof(uint16_t));
    c->ndirs = c->nclear = c->ncleartree = c->nrm = c->nlost = c->nfreeino = c->nfix = c->nfixb = c->nfixe = 0;
    c->bitmaps_bad = c->siblings_bad = false;
    c->errors = 0;
}

static int pass_inodes(ck *c)
{
    lfs_fs *fs = c->fs;
    // fixed metadata
    for (uint32_t g = 0; g < fs->sb.group_count; g++) {
        lfs_layout l = lfs_group_layout(&fs->sb, g);
        for (uint64_t b = l.start; b < l.data_start; b++)
            bput(c->bused, b);
    }
    bput(c->bused, c->nblocks - 1); // backup superblock
    for (uint64_t ino = 1; ino <= c->ninodes; ino++) {
        lfs_inode in;
        bool ok;
        int r = lfs_iget_raw(fs, ino, &in, &ok);
        if (r < 0)
            return r;
        if (!ok) {
            say(c, true, "inode %llu: bad checksum", (unsigned long long)ino);
            c->itype[ino - 1] = T_BAD;
            PUSH(c->clear, c->nclear, c->capclear, ino);
            continue;
        }
        if (in.mode == 0)
            continue;
        bool reserved = ino < LFS_FIRST_INO && ino != LFS_ROOT_INO && ino != LFS_ORPHAN_INO;
        uint32_t type = in.mode & S_IFMT_;
        uint8_t t = type == S_IFREG_   ? T_REG
                    : type == S_IFDIR_ ? T_DIR
                    : type == S_IFLNK_ ? T_LNK
                    : (type == S_IFCHR_ || type == S_IFBLK_ || type == S_IFIFO_ || type == S_IFSOCK_) ? T_SPECIAL
                                                                                                    : T_BAD;
        uint32_t kinds = in.flags & (LFS_IFL_INLINE | LFS_IFL_EXTENTS | LFS_IFL_DIR_BTREE);
        bool shape = (t == T_REG && (kinds == LFS_IFL_INLINE || kinds == LFS_IFL_EXTENTS)) ||
                     (t == T_LNK && (kinds == LFS_IFL_INLINE || kinds == LFS_IFL_EXTENTS) && in.size > 0 &&
                      in.size < 4096) ||
                     (t == T_DIR && kinds == LFS_IFL_DIR_BTREE) || (t == T_SPECIAL && kinds == 0 && in.size == 0);
        if ((in.flags & LFS_IFL_INLINE) && in.size > LFS_INLINE_MAX)
            shape = false;
        if ((ino == LFS_ROOT_INO || ino == LFS_ORPHAN_INO) && t != T_DIR)
            shape = false;
        if (reserved || t == T_BAD || !shape) {
            say(c, true, "inode %llu: invalid type or layout (mode %o, flags %x)", (unsigned long long)ino, in.mode,
                in.flags);
            c->itype[ino - 1] = T_BAD;
            PUSH(c->clear, c->nclear, c->capclear, ino);
            continue;
        }
        c->itype[ino - 1] = t;
        uint64_t nblk = 0;
        bool tree_bad = false;
        if (in.flags & LFS_IFL_EXTENTS) {
            extwalk w = { c, ino, 0, 0, false };
            ext_node(&w, in.data, true, -1, 0, (uint64_t)UINT32_MAX + 1, 0);
            nblk += w.nblk;
            tree_bad = w.bad;
        }
        if (t == T_DIR) {
            const lfs_dir_root *dr = (const lfs_dir_root *)in.data;
            dinfo di = { .ino = ino, .parent = dr->parent };
            if (dr->root) {
                dirwalk w = { c, ino, 0, 0, 0, false, false, NULL };
                dir_node(&w, dr->root, (int)dr->depth, 0, UINT64_MAX, 0);
                nblk += w.nblk;
                tree_bad = w.bad;
                di.entries = w.entries;
            }
            di.tree_bad = tree_bad;
            if (!tree_bad && di.entries != dr->entries) {
                say(c, true, "directory %llu: entry count %llu, found %llu", (unsigned long long)ino,
                    (unsigned long long)dr->entries, (unsigned long long)di.entries);
                PUSH(c->fixentries, c->nfixe, c->capfixe, ino);
                PUSH(c->fixentries, c->nfixe, c->capfixe, di.entries);
            }
            PUSH(c->dirs, c->ndirs, c->capdirs, di);
        }
        if (tree_bad)
            PUSH(c->cleartree, c->ncleartree, c->capcleartree, ino);
        if (!xattr_area_ok(in.xattr_inline, sizeof(in.xattr_inline))) {
            say(c, true, "inode %llu: malformed inline extended attributes", (unsigned long long)ino);
            PUSH(c->cleartree, c->ncleartree, c->capcleartree, ino);
        }
        if (in.xattr_block) {
            if (!claim(c, in.xattr_block, 1, ino, "xattr")) {
                PUSH(c->cleartree, c->ncleartree, c->capcleartree, ino);
            } else {
                nblk++;
                lfs_buf *b;
                bool good = false;
                if (lfs_bread(fs, in.xattr_block, BK_CSUM, &b) == 0) {
                    uint32_t magic, used;
                    uint64_t owner;
                    memcpy(&magic, b->data, 4);
                    memcpy(&used, b->data + 4, 4);
                    memcpy(&owner, b->data + 8, 8);
                    good = magic == LFS_XATTR_MAGIC && owner == ino && used <= LFS_BLOCK_CSUM_OFF - LFS_XATTR_HDR &&
                           xattr_area_ok(b->data + LFS_XATTR_HDR, used);
                    lfs_brelse(fs, b);
                }
                if (!good) {
                    say(c, true, "inode %llu: bad xattr block", (unsigned long long)ino);
                    PUSH(c->cleartree, c->ncleartree, c->capcleartree, ino);
                }
            }
        }
        if (!tree_bad && nblk != in.blocks) {
            say(c, true, "inode %llu: block count %llu, found %llu", (unsigned long long)ino,
                (unsigned long long)in.blocks, (unsigned long long)nblk);
            PUSH(c->fixblocks, c->nfixb, c->capfixb, ino);
            PUSH(c->fixblocks, c->nfixb, c->capfixb, nblk);
        }
        if (t == T_DIR)
            c->rep->dirs++;
        else
            c->rep->files++;
    }
    if (!c->itype[LFS_ROOT_INO - 1] || c->itype[LFS_ROOT_INO - 1] == T_BAD)
        say(c, true, "the root directory is missing or damaged");
    return 0;
}

static int pass_dirs(ck *c)
{
    for (size_t i = 0; i < c->ndirs; i++) {
        dinfo *d = &c->dirs[i];
        if (d->tree_bad)
            continue;
        lfs_inode in;
        bool ok;
        if (lfs_iget_raw(c->fs, d->ino, &in, &ok) < 0 || !ok)
            continue;
        const lfs_dir_root *dr = (const lfs_dir_root *)in.data;
        if (!dr->root)
            continue;
        dirwalk w = { c, d->ino, 0, 0, 0, false, true, d };
        dir_node(&w, dr->root, (int)dr->depth, 0, UINT64_MAX, 0);
        if (w.prev_leaf) {
            lfs_buf *b;
            if (lfs_bread(c->fs, w.prev_leaf, BK_CSUM, &b) == 0) {
                if (((const lfs_dir_node *)b->data)->next != 0) {
                    say(c, true, "directory %llu: last leaf has a next link", (unsigned long long)d->ino);
                    c->siblings_bad = true;
                }
                lfs_brelse(c->fs, b);
            }
        }
    }
    return 0;
}

static int pass_connect(ck *c)
{
    // Reachability from the root over first-seen parents (BFS by repeated sweeps; dirs are few).
    dinfo *root = dfind(c, LFS_ROOT_INO);
    if (!root)
        return 0;
    root->reachable = true;
    dinfo *orphan = dfind(c, LFS_ORPHAN_INO);
    if (orphan)
        orphan->reachable = true;
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t i = 0; i < c->ndirs; i++) {
            dinfo *d = &c->dirs[i];
            if (d->reachable || !d->nseen)
                continue;
            dinfo *p = dfind(c, d->seen_parent);
            if (p && p->reachable) {
                d->reachable = true;
                changed = true;
            }
        }
    }
    for (size_t i = 0; i < c->ndirs; i++) {
        dinfo *d = &c->dirs[i];
        if (d->ino == LFS_ROOT_INO || d->ino == LFS_ORPHAN_INO) {
            if (d->nseen) // root/orphan linked from somewhere: that entry was already queued for removal
                continue;
            uint64_t want = d->ino;
            if (d->parent != want) {
                say(c, true, "directory %llu: bad parent pointer", (unsigned long long)d->ino);
                PUSH(c->lost, c->nlost, c->caplost, d->ino | (1ULL << 63)); // fix the pointer only
            }
            continue;
        }
        if (!d->reachable) {
            lfs_inode in;
            bool ok;
            bool unlinked = lfs_iget_raw(c->fs, d->ino, &in, &ok) == 0 && ok && in.links == 0;
            if (unlinked && !d->nseen && bget(c->orph, d->ino - 1))
                continue; // a removed directory awaiting its orphan processing
            say(c, true, "directory %llu is not reachable from the root", (unsigned long long)d->ino);
            if (d->nseen) { // break the cycle: unlink it from where we found it, then reattach
                // the entry name is unknown here; pass_dirs found it — queue a reattach, the repair re-finds it
            }
            PUSH(c->lost, c->nlost, c->caplost, d->ino);
            continue;
        }
        if (d->parent != d->seen_parent) {
            say(c, true, "directory %llu: parent pointer %llu, but it lives in %llu", (unsigned long long)d->ino,
                (unsigned long long)d->parent, (unsigned long long)d->seen_parent);
            PUSH(c->lost, c->nlost, c->caplost, d->ino | (1ULL << 63));
        }
    }
    return 0;
}

static int pass_links(ck *c)
{
    for (uint64_t ino = 1; ino <= c->ninodes; ino++) {
        uint8_t t = c->itype[ino - 1];
        if (t == T_FREE || t == T_BAD)
            continue;
        lfs_inode in;
        bool ok;
        if (lfs_iget_raw(c->fs, ino, &in, &ok) < 0 || !ok)
            continue;
        uint64_t want;
        if (t == T_DIR) {
            dinfo *d = dfind(c, ino);
            if (!d)
                continue;
            if (in.links == 0 && !d->nseen && bget(c->orph, ino - 1))
                continue; // removed, waiting on the orphan list
            want = 2 + d->subdirs;
            if (!d->reachable && ino != LFS_ROOT_INO && ino != LFS_ORPHAN_INO)
                continue; // handled by reattachment (links recomputed then)
        } else {
            uint16_t refs = c->refs[ino - 1];
            if (refs == 0) {
                if (in.links == 0 && bget(c->orph, ino - 1))
                    continue; // unlinked while open: on the orphan list
                if (in.links == 0) {
                    say(c, true, "inode %llu has no links and is not on the orphan list", (unsigned long long)ino);
                    PUSH(c->freeino, c->nfreeino, c->capfreeino, ino);
                } else {
                    say(c, true, "inode %llu is not in any directory", (unsigned long long)ino);
                    PUSH(c->lost, c->nlost, c->caplost, ino);
                }
                continue;
            }
            want = refs;
            if (bget(c->orph, ino - 1) && in.links != 0) { // listed as deleted but still linked: drop the record
                say(c, false, "inode %llu is linked but also on the orphan list", (unsigned long long)ino);
            }
        }
        if (in.links != want) {
            say(c, true, "inode %llu: link count %u, found %llu", (unsigned long long)ino, in.links,
                (unsigned long long)want);
            PUSH(c->fixlinks, c->nfix, c->capfix, ino);
            PUSH(c->fixlinks, c->nfix, c->capfix, want);
        }
    }
    return 0;
}

static int pass_bitmaps(ck *c)
{
    lfs_fs *fs = c->fs;
    uint64_t total_free = 0, total_ifree = 0;
    uint8_t *im = malloc(LFS_BLOCK_SIZE);
    if (!im)
        return -ENOMEM;
    for (uint32_t g = 0; g < fs->sb.group_count; g++) {
        lfs_layout l = lfs_group_layout(&fs->sb, g);
        lfs_buf *b;
        uint32_t used = 0, iused = 0, dirs = 0, diff = 0, idiff = 0;
        if (lfs_bread(fs, l.block_bitmap, BK_RAW, &b) < 0) {
            free(im);
            return -EIO;
        }
        for (uint32_t i = 0; i < LFS_BLOCKS_PER_GROUP; i++) {
            bool want = i >= l.blocks || bget(c->bused, l.start + i);
            if (i < l.blocks && want)
                used++;
            if (want != bget(b->data, i))
                diff++;
        }
        bool bcsum = lfs_bitmap_csum(fs, l.block_bitmap, b->data) == fs->gd[g].block_bitmap_csum;
        lfs_brelse(fs, b);
        if (!bcsum) {
            say(c, true, "group %u: block bitmap checksum mismatch", g);
            c->bitmaps_bad = true;
        }
        uint32_t ipg = fs->sb.inodes_per_group;
        if (lfs_bread(fs, l.inode_bitmap, BK_RAW, &b) < 0) {
            free(im);
            return -EIO;
        }
        for (uint32_t i = 0; i < LFS_BLOCK_SIZE * 8; i++) {
            uint64_t ino = (uint64_t)g * ipg + i + 1;
            bool want = i >= ipg || ino < LFS_FIRST_INO || (c->itype[ino - 1] != T_FREE && c->itype[ino - 1] != T_BAD);
            if (i < ipg && want)
                iused++;
            if (i < ipg && c->itype[ino - 1] == T_DIR)
                dirs++;
            if (want != bget(b->data, i))
                idiff++;
        }
        bool icsum = lfs_bitmap_csum(fs, l.inode_bitmap, b->data) == fs->gd[g].inode_bitmap_csum;
        lfs_brelse(fs, b);
        if (!icsum) {
            say(c, true, "group %u: inode bitmap checksum mismatch", g);
            c->bitmaps_bad = true;
        }
        if (diff) {
            say(c, true, "group %u: block bitmap differs from use in %u places", g, diff);
            c->bitmaps_bad = true;
        }
        if (idiff) {
            say(c, true, "group %u: inode bitmap differs from use in %u places", g, idiff);
            c->bitmaps_bad = true;
        }
        uint32_t fb = (uint32_t)(l.blocks - used), fi = ipg - iused;
        if (fs->gd[g].free_blocks != fb || fs->gd[g].free_inodes != fi || fs->gd[g].dirs != dirs) {
            say(c, true, "group %u: descriptor counts are wrong", g);
            c->bitmaps_bad = true;
        }
        total_free += fb;
        total_ifree += fi;
        c->rep->used_blocks += used;
        c->rep->used_inodes += iused;
    }
    free(im);
    if (fs->sb.free_blocks != total_free || fs->sb.free_inodes != total_ifree) {
        say(c, true, "superblock free counts are wrong");
        c->bitmaps_bad = true;
    }
    return 0;
}

static int scan(ck *c)
{
    reset_scan(c);
    c->rep->files = c->rep->dirs = c->rep->used_blocks = c->rep->used_inodes = 0;
    int r = pass_inodes(c);
    if (r == 0)
        r = pass_dirs(c);
    if (r == 0)
        r = pass_connect(c);
    if (r == 0)
        r = pass_links(c);
    if (r == 0)
        r = pass_bitmaps(c);
    return r;
}

/* ---------------- repair ---------------- */

static int wipe_inode(ck *c, uint64_t ino)
{
    lfs_inode in;
    bool ok;
    int r = lfs_iget_raw(c->fs, ino, &in, &ok);
    if (r < 0)
        return r;
    uint32_t gen = ok ? in.generation : 0;
    memset(&in, 0, sizeof(in));
    in.generation = gen + 1;
    if (ino == LFS_ROOT_INO || ino == LFS_ORPHAN_INO) { // recreate an empty root / orphan directory
        int64_t now;
        uint32_t ns;
        lfs_now(c->fs, &now, &ns);
        in.mode = (uint16_t)(S_IFDIR_ | (ino == LFS_ROOT_INO ? 0755 : 0700));
        in.links = 2;
        in.atime = in.mtime = in.ctime = in.btime = now;
        lfs_dir_init(&in, ino);
    }
    return lfs_iput(c->fs, ino, &in);
}

static int drop_tree(ck *c, uint64_t ino)
{
    lfs_inode in;
    bool ok;
    int r = lfs_iget_raw(c->fs, ino, &in, &ok);
    if (r < 0 || !ok)
        return r;
    if (in.flags & LFS_IFL_EXTENTS) {
        lfs_ext_init(&in);
        in.size = 0;
    }
    if (IS_DIR(in.mode)) {
        lfs_dir_root *dr = (lfs_dir_root *)in.data;
        dr->root = 0;
        dr->depth = 0;
        dr->entries = 0;
    }
    memset(in.xattr_inline, 0, sizeof(in.xattr_inline));
    in.xattr_block = 0;
    in.blocks = 0; // recomputed by the next scan
    return lfs_iput(c->fs, ino, &in);
}

/* Rewrite every bitmap, descriptor and the superblock counts from the scan. */
static int rebuild_bitmaps(ck *c)
{
    lfs_fs *fs = c->fs;
    uint32_t ipg = fs->sb.inodes_per_group;
    fs->free_total = 0;
    for (uint32_t g = 0; g < fs->sb.group_count; g++) {
        lfs_layout l = lfs_group_layout(&fs->sb, g);
        lfs_buf *b;
        int r = lfs_bget_new(fs, l.block_bitmap, BK_BBITMAP, &b);
        if (r < 0)
            return r;
        b->group = g;
        uint32_t used = 0, iused = 0, dirs = 0;
        for (uint32_t i = 0; i < LFS_BLOCKS_PER_GROUP; i++)
            if (i >= l.blocks || bget(c->bused, l.start + i)) {
                bput(b->data, i);
                if (i < l.blocks)
                    used++;
            }
        lfs_bdirty(fs, b);
        lfs_brelse(fs, b);
        if ((r = lfs_bget_new(fs, l.inode_bitmap, BK_IBITMAP, &b)) < 0)
            return r;
        b->group = g;
        for (uint32_t i = 0; i < LFS_BLOCK_SIZE * 8; i++) {
            uint64_t ino = (uint64_t)g * ipg + i + 1;
            bool u = i >= ipg || ino < LFS_FIRST_INO || (c->itype[ino - 1] != T_FREE && c->itype[ino - 1] != T_BAD);
            if (u) {
                bput(b->data, i);
                if (i < ipg)
                    iused++;
            }
            if (i < ipg && c->itype[ino - 1] == T_DIR)
                dirs++;
        }
        lfs_bdirty(fs, b);
        lfs_brelse(fs, b);
        fs->gd[g].block_bitmap = l.block_bitmap;
        fs->gd[g].inode_bitmap = l.inode_bitmap;
        fs->gd[g].inode_table = l.inode_table;
        fs->gd[g].free_blocks = (uint32_t)(l.blocks - used);
        fs->gd[g].free_inodes = ipg - iused;
        fs->gd[g].dirs = dirs;
        fs->gd_dirty[g] = 1;
        fs->free_total += fs->gd[g].free_blocks;
    }
    lfs_committed_reset(fs);
    fs->sb_dirty = true;
    return lfs_commit(fs);
}

static int lost_found(ck *c, uint64_t *out)
{
    lfs_fs *fs = c->fs;
    int r = lfs_lookup(fs, LFS_ROOT_INO, "lost+found", out);
    if (r == 0) {
        lfs_inode in;
        if (lfs_iget(fs, *out, &in) == 0 && IS_DIR(in.mode))
            return 0;
        return -ENOTDIR;
    }
    return lfs_mkdir(fs, LFS_ROOT_INO, "lost+found", 0700, 0, 0, out);
}

static int apply_structure(ck *c)
{
    lfs_fs *fs = c->fs;
    int r = 0;
    // entry removals and retypes (trees are valid now)
    for (size_t i = 0; i < c->nrm && r == 0; i++) {
        lfs_inode d;
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0 || lfs_iget(fs, c->rm[i].dir, &d) < 0)
            continue;
        size_t len = strlen(c->rm[i].name);
        if (c->rm[i].set_ino)
            r = lfs_dir_set(fs, c->rm[i].dir, &d, c->rm[i].name, len, c->rm[i].set_ino, c->rm[i].set_type);
        else
            r = lfs_dir_remove(fs, c->rm[i].dir, &d, c->rm[i].name, len);
        if (r == -ENOENT)
            r = 0;
        if (r == 0)
            r = lfs_iput(fs, c->rm[i].dir, &d);
    }
    for (size_t i = 0; i + 1 < c->nfixe && r == 0; i += 2) {
        lfs_inode d;
        if (lfs_iget(fs, c->fixentries[i], &d) < 0)
            continue;
        ((lfs_dir_root *)d.data)->entries = c->fixentries[i + 1];
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) == 0)
            r = lfs_iput(fs, c->fixentries[i], &d);
    }
    for (size_t i = 0; i + 1 < c->nfixb && r == 0; i += 2) {
        lfs_inode in;
        if (lfs_iget(fs, c->fixblocks[i], &in) < 0)
            continue;
        in.blocks = c->fixblocks[i + 1];
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) == 0)
            r = lfs_iput(fs, c->fixblocks[i], &in);
    }
    // unattached inodes without links: free
    for (size_t i = 0; i < c->nfreeino && r == 0; i++) {
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
            break;
        fs->privileged++;
        r = lfs_inode_evict(fs, c->freeino[i]);
        fs->privileged--;
    }
    if (r < 0)
        return r;
    return lfs_commit(fs);
}

typedef struct findname {
    uint64_t target;
    char name[LFS_NAME_MAX + 1];
    bool found;
} findname;

static int find_cb(void *ctx, const char *name, size_t len, uint64_t ino, unsigned type, uint64_t next)
{
    (void)type;
    (void)next;
    findname *f = ctx;
    if (ino != f->target || (len == 1 && name[0] == '.') || (len == 2 && name[0] == '.' && name[1] == '.'))
        return 0;
    memcpy(f->name, name, len);
    f->name[len] = 0;
    f->found = true;
    return 1;
}

static int apply_lost(ck *c)
{
    lfs_fs *fs = c->fs;
    int r = 0;
    uint64_t lf = 0;
    for (size_t i = 0; i < c->nlost && r == 0; i++) {
        uint64_t ino = c->lost[i] & ~(1ULL << 63);
        bool fix_parent_only = c->lost[i] >> 63;
        lfs_inode in;
        if (lfs_iget(fs, ino, &in) < 0)
            continue;
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
            break;
        if (fix_parent_only) {
            dinfo *d = dfind(c, ino);
            uint64_t p = ino == LFS_ROOT_INO || ino == LFS_ORPHAN_INO ? ino : d ? d->seen_parent : LFS_ROOT_INO;
            ((lfs_dir_root *)in.data)->parent = p;
            r = lfs_iput(fs, ino, &in);
            continue;
        }
        if (IS_DIR(in.mode)) { // an unreachable directory: cut it out of its cycle first
            dinfo *d = dfind(c, ino);
            if (d && d->nseen) {
                findname f = { .target = ino };
                lfs_inode p;
                if (lfs_iget(fs, d->seen_parent, &p) == 0 && lfs_dir_iter(fs, &p, 2, find_cb, &f) == 0 && f.found) {
                    if ((r = lfs_dir_remove(fs, d->seen_parent, &p, f.name, strlen(f.name))) < 0)
                        break;
                    if (p.links > 2)
                        p.links--;
                    if ((r = lfs_iput(fs, d->seen_parent, &p)) < 0)
                        break;
                }
            }
        }
        if (!lf && (r = lost_found(c, &lf)) < 0)
            break;
        if (ino == lf)
            continue;
        char name[32];
        snprintf(name, sizeof(name), "#%llu", (unsigned long long)ino);
        lfs_inode d;
        if ((r = lfs_iget(fs, lf, &d)) < 0)
            break;
        if ((r = lfs_dir_add(fs, lf, &d, name, strlen(name), ino, lfs_mode_dt(in.mode))) < 0)
            break;
        if (IS_DIR(in.mode)) {
            d.links++;
            ((lfs_dir_root *)in.data)->parent = lf;
        } else if (in.links == 0)
            in.links = 1;
        if ((r = lfs_iput(fs, lf, &d)) < 0 || (r = lfs_iput(fs, ino, &in)) < 0)
            break;
    }
    if (r == 0)
        r = lfs_commit(fs);
    return r;
}

static int apply_links(ck *c)
{
    lfs_fs *fs = c->fs;
    int r = 0;
    for (size_t i = 0; i + 1 < c->nfix && r == 0; i += 2) {
        lfs_inode in;
        if (lfs_iget(fs, c->fixlinks[i], &in) < 0)
            continue;
        in.links = (uint16_t)(c->fixlinks[i + 1] > 65535 ? 65535 : c->fixlinks[i + 1]);
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) == 0)
            r = lfs_iput(fs, c->fixlinks[i], &in);
    }
    if (r == 0)
        r = lfs_commit(fs);
    return r;
}

static int fix_siblings(ck *c)
{
    // Relink every directory's leaves in key order.
    lfs_fs *fs = c->fs;
    for (size_t i = 0; i < c->ndirs; i++) {
        lfs_inode in;
        if (c->dirs[i].tree_bad || lfs_iget(fs, c->dirs[i].ino, &in) < 0)
            continue;
        const lfs_dir_root *dr = (const lfs_dir_root *)in.data;
        if (!dr->root)
            continue;
        // collect leaves by DFS
        uint64_t *leaves = NULL;
        size_t n = 0, cap = 0;
        uint64_t stack[64][2];
        int sp = 0;
        stack[sp][0] = dr->root;
        stack[sp][1] = dr->depth;
        sp++;
        while (sp > 0) {
            sp--;
            uint64_t blk = stack[sp][0];
            int level = (int)stack[sp][1];
            lfs_buf *b;
            if (lfs_bread(fs, blk, BK_CSUM, &b) < 0)
                break;
            const lfs_dir_node *h = (const lfs_dir_node *)b->data;
            if (level == 0) {
                PUSH(leaves, n, cap, blk);
            } else
                for (int k = h->count - 1; k >= 0 && sp < 63; k--) { // push in reverse: visit in key order
                    stack[sp][0] = rd64(b->data + LFS_DIR_HDR + 16 * k + 8);
                    stack[sp][1] = (uint64_t)(level - 1);
                    sp++;
                }
            lfs_brelse(fs, b);
        }
        for (size_t k = 0; k < n; k++) {
            lfs_buf *b;
            if (lfs_tx_begin(fs, TX_BUDGET) < 0 || lfs_bread(fs, leaves[k], BK_CSUM, &b) < 0)
                break;
            lfs_dir_node *h = (lfs_dir_node *)b->data;
            uint64_t prev = k ? leaves[k - 1] : 0, next = k + 1 < n ? leaves[k + 1] : 0;
            if (h->prev != prev || h->next != next) {
                h->prev = prev;
                h->next = next;
                lfs_bdirty(fs, b);
            }
            lfs_brelse(fs, b);
        }
        free(leaves);
    }
    return lfs_commit(fs);
}

static int repair(ck *c)
{
    lfs_fs *fs = c->fs;
    int r = 0;
    unsigned before = c->errors;
    // the rescans below are internal: keep them out of the log and the report
    void (*log)(void *, const char *) = c->log;
    lfs_fsck_report *rep = c->rep, scratch;
    c->log = NULL;
    c->rep = &scratch;
    // 1. damaged inodes and trees: wipe (no allocation needed)
    for (size_t i = 0; i < c->nclear && r == 0; i++)
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) == 0)
            r = wipe_inode(c, c->clear[i]);
    for (size_t i = 0; i < c->ncleartree && r == 0; i++)
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) == 0)
            r = drop_tree(c, c->cleartree[i]);
    if (r == 0)
        r = lfs_commit(fs);
    // 2. rescan, then make the bitmaps and counts true so allocation is safe
    if (r == 0)
        r = scan(c);
    if (r == 0)
        r = rebuild_bitmaps(c);
    // 3. entries, counts, unattached inodes; then reattachment and link counts on a fresh scan
    if (r == 0 && c->siblings_bad)
        r = fix_siblings(c);
    if (r == 0)
        r = apply_structure(c);
    if (r == 0)
        r = scan(c);
    if (r == 0 && c->bitmaps_bad)
        r = rebuild_bitmaps(c);
    if (r == 0)
        r = apply_lost(c);
    if (r == 0)
        r = scan(c);
    if (r == 0 && c->bitmaps_bad)
        r = rebuild_bitmaps(c);
    if (r == 0)
        r = apply_links(c);
    if (r == 0)
        r = scan(c);
    if (r == 0 && c->bitmaps_bad)
        r = rebuild_bitmaps(c);
    if (r == 0) {
        fs->sb.state &= ~LFS_STATE_ERRORS;
        fs->sb.state |= LFS_STATE_CLEAN;
        fs->errors = false;
        fs->sb_dirty = true;
        r = lfs_commit(fs);
    }
    if (r == 0)
        r = lfs_write_backup_super(fs);
    if (r == 0 && fs->dev.flush)
        r = fs->dev.flush(fs->dev.ctx);
    c->log = log;
    c->rep = rep;
    c->rep->fixed += before;
    return r;
}

/* ---------------- entry point ---------------- */

static int load_gdt_tolerant(ck *c)
{
    lfs_fs *fs = c->fs;
    uint8_t *b = malloc(LFS_BLOCK_SIZE);
    if (!b)
        return -ENOMEM;
    int r = 0;
    for (uint32_t i = 0; i < fs->sb.gdt_blocks && r == 0; i++) {
        if ((r = fs->dev.read(fs->dev.ctx, 1 + i, 1, b)) < 0)
            break;
        for (uint32_t k = 0; k < LFS_GD_PER_BLOCK; k++) {
            uint64_t g = (uint64_t)i * LFS_GD_PER_BLOCK + k;
            if (g >= fs->sb.group_count)
                break;
            lfs_group_desc *d = &fs->gd[g];
            memcpy(d, b + k * sizeof(*d), sizeof(*d));
            lfs_layout l = lfs_group_layout(&fs->sb, (uint32_t)g);
            if (d->csum != lfs_gd_csum(&fs->sb, (uint32_t)g, d) || d->block_bitmap != l.block_bitmap ||
                d->inode_bitmap != l.inode_bitmap || d->inode_table != l.inode_table) {
                say(c, true, "group %llu: bad descriptor", (unsigned long long)g);
                // rebuild the location fields from the fixed layout; counts are recomputed later
                memset(d, 0, sizeof(*d));
                d->block_bitmap = l.block_bitmap;
                d->inode_bitmap = l.inode_bitmap;
                d->inode_table = l.inode_table;
                d->flags = LFS_GD_TABLE_ZEROED;
                c->bitmaps_bad = true;
            }
        }
    }
    free(b);
    return r;
}

int lfs_fsck(const lfs_bdev *dev, unsigned flags, void (*log)(void *, const char *), void *log_ctx,
             lfs_fsck_report *report)
{
    lfs_fsck_report dummy;
    lfs_fsck_report *rep = report ? report : &dummy;
    memset(rep, 0, sizeof(*rep));
    if (!dev || !dev->read || dev->blocks < LFS_MIN_BLOCKS)
        return -EINVAL;
    bool repair_mode = flags & LFS_FSCK_REPAIR;
    lfs_super sb;
    bool backup;
    int r = lfs_read_super(dev, &sb, &backup);
    ck c = { .flags = flags, .log = log, .lctx = log_ctx, .rep = rep };
    if (r < 0) {
        say(&c, true, "no valid superblock (primary or backup): %s", lfs_strerror(r));
        return r;
    }
    if (sb.feature_incompat & ~LFS_INCOMPAT_SUPPORTED) {
        say(&c, true, "unsupported features 0x%x", sb.feature_incompat & ~LFS_INCOMPAT_SUPPORTED);
        return -ENOTSUP;
    }
    if (backup)
        say(&c, true, "primary superblock is damaged; using the backup");
    lfs_fs *fs = lfs_fs_alloc(dev, &sb);
    if (!fs)
        return -ENOMEM;
    fs->rdonly = !repair_mode;
    c.fs = fs;
    // the journal first
    bool need = false;
    if ((r = lfs_needs_replay(fs, &need)) < 0) {
        say(&c, true, "journal superblock is damaged");
        if (repair_mode) { // reset it: nothing trustworthy can be replayed
            uint8_t *blk = calloc(1, LFS_BLOCK_SIZE);
            if (blk) {
                lfs_journal_super js = { .magic = LFS_JSB_MAGIC, .version = 1, .tail_seq = 1, .tail = 1,
                                         .blocks = fs->sb.journal_blocks };
                memcpy(blk, &js, sizeof(js));
                lfs_block_csum_set(fs, fs->sb.journal_start, blk);
                dev->write(dev->ctx, fs->sb.journal_start, 1, blk);
                free(blk);
            }
            fs->jseq = 1;
        }
        need = false;
        r = 0;
    }
    if (need) {
        if (repair_mode) {
            uint32_t ntx;
            if ((r = lfs_journal_replay(fs, &ntx)) < 0)
                goto out;
            rep->replayed = ntx > 0;
            lfs_super nsb;
            bool b2;
            uint64_t jseq = fs->jseq;
            lfs_fs_free(fs);
            if ((r = lfs_read_super(dev, &nsb, &b2)) < 0 || !(fs = lfs_fs_alloc(dev, &nsb))) {
                r = r < 0 ? r : -ENOMEM;
                fs = NULL;
                goto out;
            }
            fs->jseq = jseq;
            c.fs = fs;
        } else
            say(&c, false, "the journal holds committed transactions (they are replayed at mount)");
    }
    c.nblocks = fs->sb.block_count;
    c.ninodes = fs->sb.inode_count;
    c.bused = calloc((c.nblocks + 7) / 8, 1);
    c.itype = calloc(c.ninodes, 1);
    c.orph = calloc((c.ninodes + 7) / 8, 1);
    c.refs = calloc(c.ninodes, sizeof(uint16_t));
    if (!c.bused || !c.itype || !c.orph || !c.refs) {
        r = -ENOMEM;
        goto out;
    }
    if ((r = load_gdt_tolerant(&c)) < 0)
        goto out;
    for (uint32_t g = 0; g < fs->sb.group_count; g++)
        fs->free_total += fs->gd[g].free_blocks;
    fs->reserve = 0;
    unsigned pre = c.errors;
    if ((r = scan(&c)) < 0)
        goto out;
    c.errors += pre;
    rep->errors = c.errors;
    if (repair_mode && (c.errors || need || backup)) {
        unsigned found = c.errors;
        c.errors = 0;
        if ((r = repair(&c)) < 0)
            goto out;
        // final verification
        lfs_fsck_report after = { 0 };
        lfs_fsck_report *keep = c.rep;
        c.rep = &after;
        if ((r = scan(&c)) < 0)
            goto out;
        c.rep = keep;
        rep->files = after.files;
        rep->dirs = after.dirs;
        rep->used_blocks = after.used_blocks;
        rep->used_inodes = after.used_inodes;
        rep->fixed = found - (c.errors < found ? c.errors : found);
        rep->errors = c.errors;
        if (c.errors)
            say(&c, false, "%u problems could not be repaired", c.errors);
    }
    r = rep->errors ? 1 : 0;
out:
    free(c.bused);
    free(c.itype);
    free(c.orph);
    free(c.refs);
    free(c.dirs);
    free(c.clear);
    free(c.cleartree);
    free(c.rm);
    free(c.lost);
    free(c.freeino);
    free(c.fixlinks);
    free(c.fixblocks);
    free(c.fixentries);
    if (fs)
        lfs_fs_free(fs);
    return r;
}
