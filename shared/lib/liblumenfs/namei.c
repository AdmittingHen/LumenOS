// SPDX-License-Identifier: MIT
// Namespace operations, orphans and readdir.
#include "lfs_internal.h"

#define MAX_LINKS 65535u
#define PATH_MAX_ 4096u

static int dir_get(lfs_fs *fs, uint64_t dir, lfs_inode *in)
{
    int r = lfs_iget(fs, dir, in);
    if (r < 0)
        return r;
    return IS_DIR(in->mode) ? 0 : -ENOTDIR;
}

static uint64_t parent_of(const lfs_inode *dir) { return ((const lfs_dir_root *)dir->data)->parent; }
static void set_parent(lfs_inode *dir, uint64_t p) { ((lfs_dir_root *)dir->data)->parent = p; }

static int check_name(const char *name, size_t *len)
{
    *len = strlen(name);
    if (*len > LFS_NAME_MAX)
        return -ENAMETOOLONG;
    if (!lfs_name_ok(name, *len))
        return (*len == 1 && name[0] == '.') || (*len == 2 && !strcmp(name, "..")) ? -EEXIST : -EINVAL;
    return 0;
}

int lfs_lookup(lfs_fs *fs, uint64_t dir, const char *name, uint64_t *ino)
{
    lfs_inode d;
    int r = dir_get(fs, dir, &d);
    if (r < 0)
        return r;
    size_t len = strlen(name);
    if (len == 0 || (len == 1 && name[0] == '.')) {
        *ino = dir;
        return 0;
    }
    if (len == 2 && !strcmp(name, "..")) {
        *ino = parent_of(&d);
        return 0;
    }
    if (len > LFS_NAME_MAX)
        return -ENAMETOOLONG;
    return lfs_dir_lookup(fs, &d, name, len, ino, NULL);
}

/* ---------------- orphans ---------------- */

static void orphan_name(char *buf, char kind, uint64_t ino)
{
    static const char hex[] = "0123456789abcdef";
    char tmp[17];
    int n = 0;
    do {
        tmp[n++] = hex[ino & 15];
        ino >>= 4;
    } while (ino);
    buf[0] = kind;
    for (int i = 0; i < n; i++)
        buf[1 + i] = tmp[n - 1 - i];
    buf[1 + n] = 0;
}

int lfs_orphan_add(lfs_fs *fs, uint64_t ino, char kind)
{
    lfs_inode od;
    int r = lfs_iget(fs, LFS_ORPHAN_INO, &od);
    if (r < 0)
        return r;
    char name[20];
    orphan_name(name, kind, ino);
    r = lfs_dir_add(fs, LFS_ORPHAN_INO, &od, name, strlen(name), ino, LFS_DT_UNKNOWN);
    if (r == -EEXIST)
        return 0;
    if (r < 0)
        return r;
    return lfs_iput(fs, LFS_ORPHAN_INO, &od);
}

int lfs_orphan_remove(lfs_fs *fs, uint64_t ino, char kind)
{
    lfs_inode od;
    int r = lfs_iget(fs, LFS_ORPHAN_INO, &od);
    if (r < 0)
        return r;
    char name[20];
    orphan_name(name, kind, ino);
    if ((r = lfs_dir_remove(fs, LFS_ORPHAN_INO, &od, name, strlen(name))) < 0)
        return r;
    return lfs_iput(fs, LFS_ORPHAN_INO, &od);
}

/* links reached zero: record the orphan in this transaction, then free now unless the file is still open. */
static int drop_inode(lfs_fs *fs, uint64_t ino)
{
    int r = lfs_orphan_add(fs, ino, 'd');
    if (r < 0 || lfs_open_count(fs, ino))
        return r;
    if ((r = lfs_inode_evict(fs, ino)) < 0)
        return r;
    if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
        return r;
    return lfs_orphan_remove(fs, ino, 'd');
}

typedef struct orph {
    char kind;
    uint64_t ino;
} orph;

typedef struct orph_list {
    orph *v;
    size_t n, cap;
} orph_list;

static int orph_collect(void *ctx, const char *name, size_t len, uint64_t ino, unsigned type, uint64_t next)
{
    (void)type;
    (void)next;
    orph_list *l = ctx;
    if (len < 2 || (name[0] != 'd' && name[0] != 't'))
        return 0;
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 16;
        orph *p = realloc(l->v, cap * sizeof(orph));
        if (!p)
            return 1;
        l->v = p;
        l->cap = cap;
    }
    l->v[l->n++] = (orph){ name[0], ino };
    return 0;
}

int lfs_orphans_process(lfs_fs *fs, uint32_t *count)
{
    *count = 0;
    lfs_inode od;
    int r = lfs_iget(fs, LFS_ORPHAN_INO, &od);
    if (r < 0)
        return r;
    orph_list l = { 0 };
    if ((r = lfs_dir_iter(fs, &od, 2, orph_collect, &l)) < 0) {
        free(l.v);
        return r;
    }
    fs->in_orphan_processing = true;
    for (size_t i = 0; i < l.n && r == 0; i++) {
        lfs_inode in;
        int g = lfs_iget(fs, l.v[i].ino, &in);
        if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
            break;
        if (g == 0 && l.v[i].kind == 'd' && in.links == 0)
            r = lfs_inode_evict(fs, l.v[i].ino);
        else if (g == 0 && l.v[i].kind == 't' && IS_REG(in.mode) && (in.flags & LFS_IFL_EXTENTS)) {
            bool done;
            r = lfs_file_truncate_blocks(fs, l.v[i].ino, &in, in.size, &done);
        }
        if (r == 0 && (r = lfs_tx_begin(fs, TX_BUDGET)) == 0) {
            r = lfs_orphan_remove(fs, l.v[i].ino, l.v[i].kind);
            if (r == -ENOENT)
                r = 0;
        }
        (*count)++;
    }
    fs->in_orphan_processing = false;
    free(l.v);
    if (r == 0)
        r = lfs_commit(fs);
    return r;
}

/* ---------------- create ---------------- */

static int new_inode(lfs_fs *fs, uint64_t dir, uint32_t mode, uint32_t uid, uint32_t gid, uint64_t *ino,
                     lfs_inode *in)
{
    int r = lfs_ialloc(fs, dir, IS_DIR(mode), ino);
    if (r < 0)
        return r;
    lfs_inode old;
    bool ok;
    uint32_t gen = 0;
    if (lfs_iget_raw(fs, *ino, &old, &ok) == 0)
        gen = old.generation;
    memset(in, 0, sizeof(*in));
    in->mode = (uint16_t)mode;
    in->uid = uid;
    in->gid = gid;
    in->generation = gen + 1 + (fs->sb.next_generation++ & 0xFF); // never repeats the previous generation
    fs->sb_dirty = true;
    lfs_touch(fs, in, true, true, true);
    in->btime = in->mtime;
    in->btime_ns = in->mtime_ns;
    return 0;
}

/* A new inode that could not be linked: give it back (its blocks, if any, and the inode itself). */
static void unmake_inode(lfs_fs *fs, uint64_t ino, bool dir)
{
    lfs_inode in;
    fs->privileged++;
    if (lfs_iget(fs, ino, &in) == 0 && (in.blocks || in.xattr_block))
        lfs_inode_evict(fs, ino);
    else {
        uint32_t gen = lfs_iget(fs, ino, &in) == 0 ? in.generation : 0;
        memset(&in, 0, sizeof(in));
        in.generation = gen;
        if (lfs_iput(fs, ino, &in) == 0)
            lfs_ifree(fs, ino, dir);
    }
    fs->privileged--;
}

static int link_into(lfs_fs *fs, uint64_t dir, lfs_inode *d, const char *name, size_t len, uint64_t ino,
                     uint32_t mode)
{
    int r = lfs_dir_add(fs, dir, d, name, len, ino, lfs_mode_dt(mode));
    if (r < 0)
        return r;
    lfs_touch(fs, d, false, true, true);
    return lfs_iput(fs, dir, d);
}

int lfs_create(lfs_fs *fs, uint64_t dir, const char *name, uint32_t mode, uint32_t uid, uint32_t gid, uint32_t rdev,
               uint64_t *ino)
{
    if (fs->rdonly)
        return -EROFS;
    uint32_t type = mode & S_IFMT_;
    if (type == 0)
        mode |= type = S_IFREG_;
    if (type != S_IFREG_ && type != S_IFIFO_ && type != S_IFCHR_ && type != S_IFBLK_ && type != S_IFSOCK_)
        return -EINVAL;
    size_t len;
    int r = check_name(name, &len);
    if (r < 0)
        return r;
    lfs_inode d, in;
    if ((r = dir_get(fs, dir, &d)) < 0)
        return r;
    if (d.links == 0)
        return -ENOENT; // a removed directory
    if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
        return r;
    uint64_t existing;
    if ((r = lfs_dir_lookup(fs, &d, name, len, &existing, NULL)) == 0)
        return -EEXIST;
    if (r != -ENOENT)
        return r;
    uint64_t n;
    if ((r = new_inode(fs, dir, mode & (S_IFMT_ | 07777), uid, gid, &n, &in)) < 0)
        return r;
    in.links = 1;
    if (type == S_IFREG_)
        in.flags |= LFS_IFL_INLINE;
    if (type == S_IFCHR_ || type == S_IFBLK_)
        in.rdev = rdev;
    if ((r = lfs_iput(fs, n, &in)) < 0 || (r = link_into(fs, dir, &d, name, len, n, mode)) < 0) {
        unmake_inode(fs, n, false);
        return r;
    }
    if (ino)
        *ino = n;
    return 0;
}

int lfs_mkdir(lfs_fs *fs, uint64_t dir, const char *name, uint32_t mode, uint32_t uid, uint32_t gid, uint64_t *ino)
{
    if (fs->rdonly)
        return -EROFS;
    size_t len;
    int r = check_name(name, &len);
    if (r < 0)
        return r;
    lfs_inode d, in;
    if ((r = dir_get(fs, dir, &d)) < 0)
        return r;
    if (d.links == 0)
        return -ENOENT;
    if (d.links >= MAX_LINKS)
        return -EMLINK;
    if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
        return r;
    uint64_t existing;
    if ((r = lfs_dir_lookup(fs, &d, name, len, &existing, NULL)) == 0)
        return -EEXIST;
    if (r != -ENOENT)
        return r;
    uint64_t n;
    mode = S_IFDIR_ | (mode & 07777);
    if ((r = new_inode(fs, dir, mode, uid, gid, &n, &in)) < 0)
        return r;
    in.links = 2;
    lfs_dir_init(&in, dir);
    if ((r = lfs_iput(fs, n, &in)) < 0) {
        unmake_inode(fs, n, true);
        return r;
    }
    d.links++;
    if ((r = link_into(fs, dir, &d, name, len, n, mode)) < 0) {
        unmake_inode(fs, n, true);
        return r;
    }
    if (ino)
        *ino = n;
    return 0;
}

long long lfs_file_write_raw(lfs_fs *fs, uint64_t ino, lfs_inode *in, uint64_t off, const void *buf, size_t len);

int lfs_symlink(lfs_fs *fs, uint64_t dir, const char *name, const char *target, uint32_t uid, uint32_t gid,
                uint64_t *ino)
{
    if (fs->rdonly)
        return -EROFS;
    size_t tlen = strlen(target);
    if (tlen == 0)
        return -ENOENT;
    if (tlen >= PATH_MAX_)
        return -ENAMETOOLONG;
    size_t len;
    int r = check_name(name, &len);
    if (r < 0)
        return r;
    lfs_inode d, in;
    if ((r = dir_get(fs, dir, &d)) < 0)
        return r;
    if (d.links == 0)
        return -ENOENT;
    if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
        return r;
    uint64_t existing;
    if ((r = lfs_dir_lookup(fs, &d, name, len, &existing, NULL)) == 0)
        return -EEXIST;
    if (r != -ENOENT)
        return r;
    uint64_t n;
    if ((r = new_inode(fs, dir, S_IFLNK_ | 0777, uid, gid, &n, &in)) < 0)
        return r;
    in.links = 1;
    if (tlen <= LFS_INLINE_MAX) {
        in.flags |= LFS_IFL_INLINE;
        memcpy(in.data, target, tlen);
        in.size = tlen;
    } else {
        lfs_ext_init(&in);
        long long w = lfs_file_write_raw(fs, n, &in, 0, target, tlen);
        if (w < 0 || (size_t)w != tlen) {
            lfs_iput(fs, n, &in);
            unmake_inode(fs, n, false);
            return w < 0 ? (int)w : -ENOSPC;
        }
    }
    if ((r = lfs_iput(fs, n, &in)) < 0 || (r = link_into(fs, dir, &d, name, len, n, S_IFLNK_)) < 0) {
        unmake_inode(fs, n, false);
        return r;
    }
    if (ino)
        *ino = n;
    return 0;
}

int lfs_link(lfs_fs *fs, uint64_t ino, uint64_t dir, const char *name)
{
    if (fs->rdonly)
        return -EROFS;
    size_t len;
    int r = check_name(name, &len);
    if (r < 0)
        return r;
    lfs_inode d, in;
    if ((r = dir_get(fs, dir, &d)) < 0 || (r = lfs_iget(fs, ino, &in)) < 0)
        return r;
    if (IS_DIR(in.mode))
        return -EPERM;
    if (in.flags & (LFS_IFL_IMMUTABLE | LFS_IFL_APPEND))
        return -EPERM;
    if (in.links == 0)
        return -ENOENT; // linking an unlinked (open) file back is not supported
    if (in.links >= MAX_LINKS)
        return -EMLINK;
    if (d.links == 0)
        return -ENOENT;
    if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
        return r;
    if ((r = link_into(fs, dir, &d, name, len, ino, in.mode)) < 0)
        return r;
    in.links++;
    lfs_touch(fs, &in, false, false, true);
    return lfs_iput(fs, ino, &in);
}

static int do_unlink(lfs_fs *fs, uint64_t dir, const char *name);
int lfs_unlink(lfs_fs *fs, uint64_t dir, const char *name)
{
    fs->privileged++;
    int r = do_unlink(fs, dir, name);
    fs->privileged--;
    return r;
}

static int do_unlink(lfs_fs *fs, uint64_t dir, const char *name)
{
    if (fs->rdonly)
        return -EROFS;
    size_t len = strlen(name);
    if (len > LFS_NAME_MAX)
        return -ENAMETOOLONG;
    if (!lfs_name_ok(name, len))
        return len && name[0] == '.' && (len == 1 || (len == 2 && name[1] == '.')) ? -EISDIR : -EINVAL;
    lfs_inode d, in;
    int r = dir_get(fs, dir, &d);
    if (r < 0)
        return r;
    uint64_t ino;
    if ((r = lfs_dir_lookup(fs, &d, name, len, &ino, NULL)) < 0)
        return r;
    if ((r = lfs_iget(fs, ino, &in)) < 0)
        return r;
    if (IS_DIR(in.mode))
        return -EISDIR;
    if ((in.flags | d.flags) & (LFS_IFL_IMMUTABLE | LFS_IFL_APPEND))
        return -EPERM;
    if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
        return r;
    if ((r = lfs_dir_remove(fs, dir, &d, name, len)) < 0)
        return r;
    lfs_touch(fs, &d, false, true, true);
    if ((r = lfs_iput(fs, dir, &d)) < 0)
        return r;
    in.links--;
    lfs_touch(fs, &in, false, false, true);
    if ((r = lfs_iput(fs, ino, &in)) < 0)
        return r;
    return in.links ? 0 : drop_inode(fs, ino);
}

static int do_rmdir(lfs_fs *fs, uint64_t dir, const char *name);
int lfs_rmdir(lfs_fs *fs, uint64_t dir, const char *name)
{
    fs->privileged++;
    int r = do_rmdir(fs, dir, name);
    fs->privileged--;
    return r;
}

static int do_rmdir(lfs_fs *fs, uint64_t dir, const char *name)
{
    if (fs->rdonly)
        return -EROFS;
    size_t len = strlen(name);
    if (len == 1 && name[0] == '.')
        return -EINVAL;
    if (len == 2 && !strcmp(name, ".."))
        return -ENOTEMPTY;
    if (len > LFS_NAME_MAX)
        return -ENAMETOOLONG;
    if (!lfs_name_ok(name, len))
        return -EINVAL;
    lfs_inode d, in;
    int r = dir_get(fs, dir, &d);
    if (r < 0)
        return r;
    uint64_t ino;
    if ((r = lfs_dir_lookup(fs, &d, name, len, &ino, NULL)) < 0)
        return r;
    if ((r = lfs_iget(fs, ino, &in)) < 0)
        return r;
    if (!IS_DIR(in.mode))
        return -ENOTDIR;
    if (((lfs_dir_root *)in.data)->entries)
        return -ENOTEMPTY;
    if ((in.flags | d.flags) & (LFS_IFL_IMMUTABLE | LFS_IFL_APPEND))
        return -EPERM;
    if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
        return r;
    if ((r = lfs_dir_remove(fs, dir, &d, name, len)) < 0)
        return r;
    d.links--;
    lfs_touch(fs, &d, false, true, true);
    if ((r = lfs_iput(fs, dir, &d)) < 0)
        return r;
    in.links = 0;
    lfs_touch(fs, &in, false, false, true);
    if ((r = lfs_iput(fs, ino, &in)) < 0)
        return r;
    return drop_inode(fs, ino);
}

/* Is `anc` an ancestor of (or equal to) `dir`? Walks parent pointers. */
static int is_ancestor(lfs_fs *fs, uint64_t anc, uint64_t dir)
{
    for (uint32_t guard = 0; guard < 4096; guard++) {
        if (dir == anc)
            return 1;
        if (dir == LFS_ROOT_INO)
            return 0;
        lfs_inode in;
        int r = dir_get(fs, dir, &in);
        if (r < 0)
            return r;
        dir = parent_of(&in);
    }
    return lfs_fail(fs, -EUCLEAN);
}

int lfs_rename(lfs_fs *fs, uint64_t odir, const char *oname, uint64_t ndir, const char *nname, unsigned flags)
{
    if (fs->rdonly)
        return -EROFS;
    if ((flags & LFS_RENAME_NOREPLACE) && (flags & LFS_RENAME_EXCHANGE))
        return -EINVAL;
    size_t olen = strlen(oname), nlen;
    if (olen > LFS_NAME_MAX)
        return -ENAMETOOLONG;
    if (!lfs_name_ok(oname, olen))
        return -EINVAL;
    int r = check_name(nname, &nlen);
    if (r == -EEXIST)
        return -EINVAL; // renaming onto . or ..
    if (r < 0)
        return r;
    lfs_inode od, nd, src, dst;
    if ((r = dir_get(fs, odir, &od)) < 0 || (r = dir_get(fs, ndir, &nd)) < 0)
        return r;
    if (nd.links == 0)
        return -ENOENT;
    uint64_t sino, dino = 0;
    if ((r = lfs_dir_lookup(fs, &od, oname, olen, &sino, NULL)) < 0)
        return r;
    if ((r = lfs_iget(fs, sino, &src)) < 0)
        return r;
    r = lfs_dir_lookup(fs, &nd, nname, nlen, &dino, NULL);
    if (r < 0 && r != -ENOENT)
        return r;
    bool have_dst = r == 0;
    if (have_dst && (r = lfs_iget(fs, dino, &dst)) < 0)
        return r;
    if ((flags & LFS_RENAME_EXCHANGE) && !have_dst)
        return -ENOENT;
    if ((flags & LFS_RENAME_NOREPLACE) && have_dst)
        return -EEXIST;
    if ((src.flags | od.flags | nd.flags) & (LFS_IFL_IMMUTABLE | LFS_IFL_APPEND))
        return -EPERM;
    if (have_dst && sino == dino)
        return 0; // two names for the same inode: POSIX says do nothing
    bool sdir = IS_DIR(src.mode), ddir = have_dst && IS_DIR(dst.mode);
    // A directory may not move into its own subtree.
    if (sdir && odir != ndir && (r = is_ancestor(fs, sino, ndir)) != 0)
        return r < 0 ? r : -EINVAL;
    if ((flags & LFS_RENAME_EXCHANGE) && ddir && odir != ndir && (r = is_ancestor(fs, dino, odir)) != 0)
        return r < 0 ? r : -EINVAL;
    if ((r = lfs_tx_begin(fs, TX_BUDGET)) < 0)
        return r;
    bool same = odir == ndir;
    lfs_inode *pn = &nd, *po = same ? &nd : &od; // one in-memory copy when both names are in the same directory

    if (flags & LFS_RENAME_EXCHANGE) {
        if ((r = lfs_dir_set(fs, odir, po, oname, olen, dino, lfs_mode_dt(dst.mode))) < 0 ||
            (r = lfs_dir_set(fs, ndir, pn, nname, nlen, sino, lfs_mode_dt(src.mode))) < 0)
            return r;
        if (!same) {
            if (sdir && !ddir) { // a directory moved one way only: adjust the parents' link counts
                po->links--;
                pn->links++;
            } else if (ddir && !sdir) {
                po->links++;
                pn->links--;
            }
            if (sdir)
                set_parent(&src, ndir);
            if (ddir)
                set_parent(&dst, odir);
        }
        lfs_touch(fs, &src, false, false, true);
        lfs_touch(fs, &dst, false, false, true);
        if ((r = lfs_iput(fs, sino, &src)) < 0 || (r = lfs_iput(fs, dino, &dst)) < 0)
            return r;
    } else {
        if (have_dst) {
            if (sdir && !ddir)
                return -ENOTDIR;
            if (!sdir && ddir)
                return -EISDIR;
            if (ddir && ((lfs_dir_root *)dst.data)->entries)
                return -ENOTEMPTY;
            if (dst.flags & (LFS_IFL_IMMUTABLE | LFS_IFL_APPEND))
                return -EPERM;
            r = lfs_dir_set(fs, ndir, pn, nname, nlen, sino, lfs_mode_dt(src.mode));
        } else
            r = lfs_dir_add(fs, ndir, pn, nname, nlen, sino, lfs_mode_dt(src.mode));
        if (r < 0 || (r = lfs_dir_remove(fs, odir, po, oname, olen)) < 0)
            return r;
        if (sdir && !same) {
            set_parent(&src, ndir);
            po->links--;
            if (!ddir)
                pn->links++; // replacing an empty directory leaves the new parent's count unchanged
        } else if (ddir) // same parent: one subdirectory fewer
            pn->links--;
        lfs_touch(fs, &src, false, false, true);
        if ((r = lfs_iput(fs, sino, &src)) < 0)
            return r;
    }
    lfs_touch(fs, pn, false, true, true);
    if ((r = lfs_iput(fs, ndir, pn)) < 0)
        return r;
    if (!same) {
        lfs_touch(fs, po, false, true, true);
        if ((r = lfs_iput(fs, odir, po)) < 0)
            return r;
    }
    if (have_dst && !(flags & LFS_RENAME_EXCHANGE)) {
        if (ddir)
            dst.links = 0;
        else
            dst.links--;
        lfs_touch(fs, &dst, false, false, true);
        if ((r = lfs_iput(fs, dino, &dst)) < 0)
            return r;
        if (dst.links == 0) {
            fs->privileged++;
            r = drop_inode(fs, dino);
            fs->privileged--;
            return r;
        }
    }
    return 0;
}

/* ---------------- readdir / resolve ---------------- */

int lfs_readdir(lfs_fs *fs, uint64_t dir, uint64_t start, lfs_readdir_cb cb, void *ctx)
{
    lfs_inode d;
    int r = dir_get(fs, dir, &d);
    if (r < 0)
        return r;
    if (start == 0 && cb(ctx, ".", 1, dir, LFS_DT_DIR, 1))
        return 0;
    if (start <= 1 && cb(ctx, "..", 2, parent_of(&d), LFS_DT_DIR, 2))
        return 0;
    return lfs_dir_iter(fs, &d, start < 2 ? 2 : start, cb, ctx);
}

int lfs_resolve(lfs_fs *fs, const char *path, uint64_t *ino)
{
    uint64_t cur = LFS_ROOT_INO;
    const char *p = path;
    while (*p) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        const char *e = strchr(p, '/');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n > LFS_NAME_MAX)
            return -ENAMETOOLONG;
        char name[LFS_NAME_MAX + 1];
        memcpy(name, p, n);
        name[n] = 0;
        int r = lfs_lookup(fs, cur, name, &cur);
        if (r < 0)
            return r;
        p += n;
    }
    *ino = cur;
    return 0;
}
