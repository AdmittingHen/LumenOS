// SPDX-License-Identifier: MIT
// Extended attributes: inline in the inode (44 bytes) plus one xattr block (§8). Changes rewrite the whole set.
#include "lfs_internal.h"

#define XSPACE (LFS_BLOCK_CSUM_OFF - LFS_XATTR_HDR) /* 4076 bytes for entries in the block */
#define XMAX 256

typedef struct xent {
    uint8_t index, nlen;
    uint16_t vlen;
    const uint8_t *name, *value; /* point into a scratch copy */
} xent;

typedef struct xset {
    xent e[XMAX];
    int n;
    uint8_t inl[LFS_INODE_XATTR_SIZE];
    uint8_t *blk; /* copy of the xattr block, or NULL */
} xset;

static const struct {
    const char *prefix;
    uint8_t index;
    bool whole; /* the prefix is the whole name */
} NS[] = {
    { "user.", LFS_XA_USER, false },
    { "trusted.", LFS_XA_TRUSTED, false },
    { "security.", LFS_XA_SECURITY, false },
    { "system.posix_acl_access", LFS_XA_ACL_ACCESS, true },
    { "system.posix_acl_default", LFS_XA_ACL_DEFAULT, true },
};

static int split_name(const char *full, uint8_t *index, const char **suffix, size_t *slen)
{
    for (size_t i = 0; i < sizeof(NS) / sizeof(NS[0]); i++) {
        size_t pl = strlen(NS[i].prefix);
        if (strncmp(full, NS[i].prefix, pl))
            continue;
        if (NS[i].whole && full[pl])
            continue;
        *index = NS[i].index;
        *suffix = full + pl;
        *slen = strlen(full + pl);
        if (!NS[i].whole && *slen == 0)
            return -EINVAL;
        return *slen > 255 ? -ERANGE : 0;
    }
    return -ENOTSUP;
}

static const char *prefix_of(uint8_t index)
{
    for (size_t i = 0; i < sizeof(NS) / sizeof(NS[0]); i++)
        if (NS[i].index == index)
            return NS[i].prefix;
    return NULL;
}

/* Parse entries in [p, p+len); returns -EUCLEAN if malformed. */
static int parse_area(xset *s, const uint8_t *p, size_t len)
{
    size_t off = 0;
    while (off + 4 <= len && p[off] != 0) {
        xent e = { p[off], p[off + 1], 0, NULL, NULL };
        memcpy(&e.vlen, p + off + 2, 2);
        if (!prefix_of(e.index) || off + 4 + e.nlen + e.vlen > len || s->n >= XMAX)
            return -EUCLEAN;
        e.name = p + off + 4;
        e.value = p + off + 4 + e.nlen;
        s->e[s->n++] = e;
        off += 4u + e.nlen + e.vlen;
    }
    return 0;
}

static int load(lfs_fs *fs, uint64_t ino, const lfs_inode *in, xset *s)
{
    memset(s, 0, sizeof(*s));
    memcpy(s->inl, in->xattr_inline, sizeof(s->inl));
    if (parse_area(s, s->inl, sizeof(s->inl)) < 0)
        return lfs_fail(fs, -EUCLEAN);
    if (!in->xattr_block)
        return 0;
    lfs_buf *b;
    int r = lfs_bread(fs, in->xattr_block, BK_CSUM, &b);
    if (r < 0)
        return r;
    uint32_t magic, used;
    uint64_t owner;
    memcpy(&magic, b->data, 4);
    memcpy(&used, b->data + 4, 4);
    memcpy(&owner, b->data + 8, 8);
    if (magic != LFS_XATTR_MAGIC || owner != ino || used > XSPACE) {
        lfs_brelse(fs, b);
        return lfs_fail(fs, -EUCLEAN);
    }
    s->blk = malloc(LFS_BLOCK_SIZE);
    if (!s->blk) {
        lfs_brelse(fs, b);
        return -ENOMEM;
    }
    memcpy(s->blk, b->data, LFS_BLOCK_SIZE);
    lfs_brelse(fs, b);
    if (parse_area(s, s->blk + LFS_XATTR_HDR, used) < 0) {
        free(s->blk);
        s->blk = NULL;
        return lfs_fail(fs, -EUCLEAN);
    }
    return 0;
}

static int find(const xset *s, uint8_t index, const char *suffix, size_t slen)
{
    for (int i = 0; i < s->n; i++)
        if (s->e[i].index == index && s->e[i].nlen == slen && !memcmp(s->e[i].name, suffix, slen))
            return i;
    return -1;
}

static size_t esize(const xent *e) { return 4u + e->nlen + e->vlen; }

static void put(uint8_t *dst, const xent *e)
{
    dst[0] = e->index;
    dst[1] = e->nlen;
    memcpy(dst + 2, &e->vlen, 2);
    memcpy(dst + 4, e->name, e->nlen);
    memcpy(dst + 4 + e->nlen, e->value, e->vlen);
}

/* Write the set back: entries fill the inline area in order, the rest go to the block. */
static int store(lfs_fs *fs, uint64_t ino, lfs_inode *in, xset *s)
{
    uint8_t inl[LFS_INODE_XATTR_SIZE] = { 0 };
    uint8_t *blk = calloc(1, LFS_BLOCK_SIZE);
    if (!blk)
        return -ENOMEM;
    size_t ioff = 0, boff = 0;
    for (int i = 0; i < s->n; i++) {
        size_t sz = esize(&s->e[i]);
        if (ioff + sz <= sizeof(inl) && boff == 0) {
            put(inl + ioff, &s->e[i]);
            ioff += sz;
        } else if (boff + sz <= XSPACE) {
            put(blk + LFS_XATTR_HDR + boff, &s->e[i]);
            boff += sz;
        } else {
            free(blk);
            return -ENOSPC;
        }
    }
    int r = 0;
    if (boff) {
        if (!in->xattr_block) {
            uint64_t goal = ((ino - 1) / fs->sb.inodes_per_group) * (uint64_t)fs->sb.blocks_per_group, pb;
            uint32_t got;
            if ((r = lfs_balloc(fs, goal, 1, &pb, &got)) < 0) {
                free(blk);
                return r;
            }
            in->xattr_block = pb;
            in->blocks++;
        }
        uint32_t magic = LFS_XATTR_MAGIC, used = (uint32_t)boff;
        memcpy(blk, &magic, 4);
        memcpy(blk + 4, &used, 4);
        memcpy(blk + 8, &ino, 8);
        lfs_buf *b;
        if ((r = lfs_bget_new(fs, in->xattr_block, BK_CSUM, &b)) == 0) {
            memcpy(b->data, blk, LFS_BLOCK_SIZE);
            lfs_bdirty(fs, b);
            lfs_brelse(fs, b);
        }
    } else if (in->xattr_block) {
        r = lfs_bfree(fs, in->xattr_block, 1);
        in->xattr_block = 0;
        in->blocks--;
    }
    free(blk);
    memcpy(in->xattr_inline, inl, sizeof(inl));
    return r;
}

long long lfs_getxattr(lfs_fs *fs, uint64_t ino, const char *name, void *value, size_t size)
{
    uint8_t index;
    const char *suffix;
    size_t slen;
    int r = split_name(name, &index, &suffix, &slen);
    if (r < 0)
        return r == -ENOTSUP ? -ENODATA : r;
    lfs_inode in;
    if ((r = lfs_iget(fs, ino, &in)) < 0)
        return r;
    xset s;
    if ((r = load(fs, ino, &in, &s)) < 0)
        return r;
    int i = find(&s, index, suffix, slen);
    long long out;
    if (i < 0)
        out = -ENODATA;
    else if (size == 0)
        out = s.e[i].vlen;
    else if (size < s.e[i].vlen)
        out = -ERANGE;
    else {
        memcpy(value, s.e[i].value, s.e[i].vlen);
        out = s.e[i].vlen;
    }
    free(s.blk);
    return out;
}

long long lfs_listxattr(lfs_fs *fs, uint64_t ino, char *list, size_t size)
{
    lfs_inode in;
    int r = lfs_iget(fs, ino, &in);
    if (r < 0)
        return r;
    xset s;
    if ((r = load(fs, ino, &in, &s)) < 0)
        return r;
    size_t need = 0;
    for (int i = 0; i < s.n; i++)
        need += strlen(prefix_of(s.e[i].index)) + s.e[i].nlen + 1;
    long long out = (long long)need;
    if (size) {
        if (size < need)
            out = -ERANGE;
        else {
            size_t o = 0;
            for (int i = 0; i < s.n; i++) {
                const char *pf = prefix_of(s.e[i].index);
                size_t pl = strlen(pf);
                memcpy(list + o, pf, pl);
                memcpy(list + o + pl, s.e[i].name, s.e[i].nlen);
                o += pl + s.e[i].nlen;
                list[o++] = 0;
            }
        }
    }
    free(s.blk);
    return out;
}

static int modify(lfs_fs *fs, uint64_t ino, const char *name, const void *value, size_t size, unsigned flags,
                  bool remove)
{
    if (fs->rdonly)
        return -EROFS;
    uint8_t index;
    const char *suffix;
    size_t slen;
    int r = split_name(name, &index, &suffix, &slen);
    if (r < 0)
        return r;
    if (!remove && size > XSPACE - 4 - slen)
        return -E2BIG;
    lfs_inode in;
    if ((r = lfs_iget(fs, ino, &in)) < 0)
        return r;
    if (in.flags & (LFS_IFL_IMMUTABLE | LFS_IFL_APPEND))
        return -EPERM;
    if ((r = lfs_tx_begin(fs, 8)) < 0)
        return r;
    xset s;
    if ((r = load(fs, ino, &in, &s)) < 0)
        return r;
    int i = find(&s, index, suffix, slen);
    if (remove) {
        if (i < 0) {
            free(s.blk);
            return -ENODATA;
        }
        s.e[i] = s.e[--s.n];
    } else {
        if (i >= 0 && (flags & LFS_XATTR_CREATE)) {
            free(s.blk);
            return -EEXIST;
        }
        if (i < 0 && (flags & LFS_XATTR_REPLACE)) {
            free(s.blk);
            return -ENODATA;
        }
        xent e = { index, (uint8_t)slen, (uint16_t)size, (const uint8_t *)suffix, value };
        if (i >= 0)
            s.e[i] = e;
        else if (s.n < XMAX)
            s.e[s.n++] = e;
        else {
            free(s.blk);
            return -ENOSPC;
        }
    }
    r = store(fs, ino, &in, &s);
    free(s.blk);
    if (r < 0)
        return r;
    if (!(fs->sb.feature_compat & LFS_COMPAT_XATTR)) {
        fs->sb.feature_compat |= LFS_COMPAT_XATTR;
        fs->sb_dirty = true;
    }
    lfs_touch(fs, &in, false, false, true);
    return lfs_iput(fs, ino, &in);
}

int lfs_setxattr(lfs_fs *fs, uint64_t ino, const char *name, const void *value, size_t size, unsigned flags)
{
    return modify(fs, ino, name, value, size, flags, false);
}

int lfs_removexattr(lfs_fs *fs, uint64_t ino, const char *name)
{
    return modify(fs, ino, name, NULL, 0, 0, true);
}

int lfs_xattr_free_all(lfs_fs *fs, uint64_t ino, lfs_inode *in)
{
    (void)ino;
    memset(in->xattr_inline, 0, sizeof(in->xattr_inline));
    if (!in->xattr_block)
        return 0;
    int r = lfs_bfree(fs, in->xattr_block, 1);
    in->xattr_block = 0;
    in->blocks--;
    return r;
}
