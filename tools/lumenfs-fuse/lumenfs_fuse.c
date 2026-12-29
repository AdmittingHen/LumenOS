// SPDX-License-Identifier: MIT
// lumenfs-fuse — mount a LumenFS image on the host through FUSE 3 (low-level API). Used by the POSIX semantics suite
// and for working with images. The library is single-threaded: every request holds one lock.
//   usage: lumenfs-fuse image mountpoint [-f] [-d] [-o ro,data=journal,...]
#define FUSE_USE_VERSION 34
#include "bdev_file.h"

#include <fuse_lowlevel.h>
#include <pthread.h>
#include <stddef.h>
#include <sys/sysmacros.h>
#include <sys/xattr.h>

static lfs_fs *FS;
static fdev DEV;
static lfs_bdev BDEV;
static pthread_mutex_t L = PTHREAD_MUTEX_INITIALIZER;

static uint64_t from_fuse(fuse_ino_t i) { return i == FUSE_ROOT_ID ? LFS_ROOT_INO : (uint64_t)i; }
static fuse_ino_t to_fuse(uint64_t i) { return i == LFS_ROOT_INO ? FUSE_ROOT_ID : (fuse_ino_t)i; }

static void fill_stat(const lfs_stat *s, struct stat *st)
{
    memset(st, 0, sizeof(*st));
    st->st_ino = to_fuse(s->ino);
    st->st_mode = s->mode;
    st->st_nlink = s->links;
    st->st_uid = s->uid;
    st->st_gid = s->gid;
    st->st_rdev = makedev(s->rdev >> 20, s->rdev & 0xFFFFF);
    st->st_size = (off_t)s->size;
    st->st_blocks = (blkcnt_t)s->blocks;
    st->st_blksize = LFS_BLOCK_SIZE;
    st->st_atim = (struct timespec){ s->atime, s->atime_ns };
    st->st_mtim = (struct timespec){ s->mtime, s->mtime_ns };
    st->st_ctim = (struct timespec){ s->ctime, s->ctime_ns };
}

/* Every entry handed to the kernel is a reference (FUSE's lookup count): the inode must stay alive — as an orphan
 * if it is unlinked — until the kernel forgets it, or an open racing a rename could find it freed. */
static void reply_entry(fuse_req_t req, uint64_t ino)
{
    lfs_stat s;
    int r = lfs_getattr(FS, ino, &s);
    if (r == 0 && ino != LFS_ROOT_INO)
        r = lfs_open(FS, ino);
    if (r < 0) {
        fuse_reply_err(req, -r);
        return;
    }
    struct fuse_entry_param e;
    memset(&e, 0, sizeof(e));
    e.ino = to_fuse(ino);
    e.generation = s.generation;
    fill_stat(&s, &e.attr);
    e.attr_timeout = e.entry_timeout = 1.0;
    fuse_reply_entry(req, &e);
}

#define LOCK pthread_mutex_lock(&L)
#define UNLOCK pthread_mutex_unlock(&L)

static void op_lookup(fuse_req_t req, fuse_ino_t parent, const char *name)
{
    LOCK;
    uint64_t ino;
    int r = lfs_lookup(FS, from_fuse(parent), name, &ino);
    if (r < 0)
        fuse_reply_err(req, -r);
    else
        reply_entry(req, ino);
    UNLOCK;
}

static void op_forget(fuse_req_t req, fuse_ino_t ino, uint64_t nlookup)
{
    LOCK;
    uint64_t i = from_fuse(ino);
    if (i != LFS_ROOT_INO)
        for (uint64_t k = 0; k < nlookup; k++)
            if (lfs_release(FS, i) < 0)
                break;
    UNLOCK;
    fuse_reply_none(req);
}

static void op_forget_multi(fuse_req_t req, size_t count, struct fuse_forget_data *forgets)
{
    LOCK;
    for (size_t n = 0; n < count; n++) {
        uint64_t i = from_fuse(forgets[n].ino);
        if (i != LFS_ROOT_INO)
            for (uint64_t k = 0; k < forgets[n].nlookup; k++)
                if (lfs_release(FS, i) < 0)
                    break;
    }
    UNLOCK;
    fuse_reply_none(req);
}

static void op_getattr(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
    (void)fi;
    LOCK;
    lfs_stat s;
    int r = lfs_getattr(FS, from_fuse(ino), &s);
    if (r < 0)
        fuse_reply_err(req, -r);
    else {
        struct stat st;
        fill_stat(&s, &st);
        fuse_reply_attr(req, &st, 1.0);
    }
    UNLOCK;
}

static void op_setattr(fuse_req_t req, fuse_ino_t ino, struct stat *a, int to_set, struct fuse_file_info *fi)
{
    (void)fi;
    LOCK;
    lfs_setattr q = { 0 };
    if (to_set & FUSE_SET_ATTR_MODE) {
        q.valid |= LFS_SET_MODE;
        q.mode = a->st_mode;
    }
    if (to_set & FUSE_SET_ATTR_UID) {
        q.valid |= LFS_SET_UID;
        q.uid = a->st_uid;
    }
    if (to_set & FUSE_SET_ATTR_GID) {
        q.valid |= LFS_SET_GID;
        q.gid = a->st_gid;
    }
    if (to_set & FUSE_SET_ATTR_SIZE) {
        q.valid |= LFS_SET_SIZE;
        q.size = (uint64_t)a->st_size;
    }
    if (to_set & FUSE_SET_ATTR_ATIME_NOW)
        q.valid |= LFS_SET_ATIME_NOW;
    else if (to_set & FUSE_SET_ATTR_ATIME) {
        q.valid |= LFS_SET_ATIME;
        q.atime = a->st_atim.tv_sec;
        q.atime_ns = (uint32_t)a->st_atim.tv_nsec;
    }
    if (to_set & FUSE_SET_ATTR_MTIME_NOW)
        q.valid |= LFS_SET_MTIME_NOW;
    else if (to_set & FUSE_SET_ATTR_MTIME) {
        q.valid |= LFS_SET_MTIME;
        q.mtime = a->st_mtim.tv_sec;
        q.mtime_ns = (uint32_t)a->st_mtim.tv_nsec;
    }
    int r = lfs_set_attr(FS, from_fuse(ino), &q);
    if (r < 0) {
        fuse_reply_err(req, -r);
        UNLOCK;
        return;
    }
    UNLOCK;
    op_getattr(req, ino, NULL);
}

static void op_readlink(fuse_req_t req, fuse_ino_t ino)
{
    LOCK;
    char buf[4097];
    long long n = lfs_readlink(FS, from_fuse(ino), buf, sizeof(buf) - 1);
    if (n < 0)
        fuse_reply_err(req, (int)-n);
    else {
        buf[n] = 0;
        fuse_reply_readlink(req, buf);
    }
    UNLOCK;
}

static void op_mknod(fuse_req_t req, fuse_ino_t parent, const char *name, mode_t mode, dev_t rdev)
{
    LOCK;
    const struct fuse_ctx *c = fuse_req_ctx(req);
    uint64_t ino;
    int r = lfs_create(FS, from_fuse(parent), name, mode & ~c->umask, c->uid, c->gid,
                       (major(rdev) << 20) | (minor(rdev) & 0xFFFFF), &ino);
    if (r < 0)
        fuse_reply_err(req, -r);
    else
        reply_entry(req, ino);
    UNLOCK;
}

static void op_mkdir(fuse_req_t req, fuse_ino_t parent, const char *name, mode_t mode)
{
    LOCK;
    const struct fuse_ctx *c = fuse_req_ctx(req);
    uint64_t ino;
    int r = lfs_mkdir(FS, from_fuse(parent), name, mode & ~c->umask, c->uid, c->gid, &ino);
    if (r < 0)
        fuse_reply_err(req, -r);
    else
        reply_entry(req, ino);
    UNLOCK;
}

static void op_symlink(fuse_req_t req, const char *target, fuse_ino_t parent, const char *name)
{
    LOCK;
    const struct fuse_ctx *c = fuse_req_ctx(req);
    uint64_t ino;
    int r = lfs_symlink(FS, from_fuse(parent), name, target, c->uid, c->gid, &ino);
    if (r < 0)
        fuse_reply_err(req, -r);
    else
        reply_entry(req, ino);
    UNLOCK;
}

static void reply_r(fuse_req_t req, int r) { fuse_reply_err(req, r < 0 ? -r : 0); }

static void op_unlink(fuse_req_t req, fuse_ino_t parent, const char *name)
{
    LOCK;
    reply_r(req, lfs_unlink(FS, from_fuse(parent), name));
    UNLOCK;
}

static void op_rmdir(fuse_req_t req, fuse_ino_t parent, const char *name)
{
    LOCK;
    reply_r(req, lfs_rmdir(FS, from_fuse(parent), name));
    UNLOCK;
}

static void op_rename(fuse_req_t req, fuse_ino_t p, const char *n, fuse_ino_t np, const char *nn, unsigned int flags)
{
    LOCK;
    unsigned f = 0;
    if (flags & RENAME_NOREPLACE)
        f |= LFS_RENAME_NOREPLACE;
    if (flags & RENAME_EXCHANGE)
        f |= LFS_RENAME_EXCHANGE;
    if (flags & ~(unsigned)(RENAME_NOREPLACE | RENAME_EXCHANGE))
        fuse_reply_err(req, EINVAL);
    else
        reply_r(req, lfs_rename(FS, from_fuse(p), n, from_fuse(np), nn, f));
    UNLOCK;
}

static void op_link(fuse_req_t req, fuse_ino_t ino, fuse_ino_t np, const char *nn)
{
    LOCK;
    int r = lfs_link(FS, from_fuse(ino), from_fuse(np), nn);
    if (r < 0)
        fuse_reply_err(req, -r);
    else
        reply_entry(req, from_fuse(ino));
    UNLOCK;
}

static void op_open(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
    LOCK;
    int r = lfs_open(FS, from_fuse(ino));
    if (r == 0 && (fi->flags & O_TRUNC)) {
        r = lfs_truncate(FS, from_fuse(ino), 0);
        if (r < 0)
            lfs_release(FS, from_fuse(ino));
    }
    if (r < 0)
        fuse_reply_err(req, -r);
    else {
        fi->keep_cache = 0;
        fuse_reply_open(req, fi);
    }
    UNLOCK;
}

static void op_create(fuse_req_t req, fuse_ino_t parent, const char *name, mode_t mode, struct fuse_file_info *fi)
{
    LOCK;
    const struct fuse_ctx *c = fuse_req_ctx(req);
    uint64_t ino;
    int r = lfs_create(FS, from_fuse(parent), name, (mode & ~c->umask) | S_IFREG, c->uid, c->gid, 0, &ino);
    if (r == 0 && (r = lfs_open(FS, ino)) == 0 && (r = lfs_open(FS, ino)) < 0) // the entry + the open file
        lfs_release(FS, ino);
    if (r < 0) {
        fuse_reply_err(req, -r);
        UNLOCK;
        return;
    }
    lfs_stat s;
    lfs_getattr(FS, ino, &s);
    struct fuse_entry_param e;
    memset(&e, 0, sizeof(e));
    e.ino = to_fuse(ino);
    e.generation = s.generation;
    fill_stat(&s, &e.attr);
    e.attr_timeout = e.entry_timeout = 1.0;
    fuse_reply_create(req, &e, fi);
    UNLOCK;
}

static void op_read(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off, struct fuse_file_info *fi)
{
    (void)fi;
    LOCK;
    char *buf = malloc(size ? size : 1);
    long long n = buf ? lfs_read(FS, from_fuse(ino), (uint64_t)off, buf, size) : -ENOMEM;
    if (n < 0)
        fuse_reply_err(req, (int)-n);
    else
        fuse_reply_buf(req, buf, (size_t)n);
    free(buf);
    UNLOCK;
}

static void op_write(fuse_req_t req, fuse_ino_t ino, const char *buf, size_t size, off_t off,
                     struct fuse_file_info *fi)
{
    LOCK;
    long long n = (fi->flags & O_APPEND) ? lfs_append(FS, from_fuse(ino), buf, size)
                                         : lfs_write(FS, from_fuse(ino), (uint64_t)off, buf, size);
    if (n < 0)
        fuse_reply_err(req, (int)-n);
    else
        fuse_reply_write(req, (size_t)n);
    UNLOCK;
}

static void op_release(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
    (void)fi;
    LOCK;
    reply_r(req, lfs_release(FS, from_fuse(ino)));
    UNLOCK;
}

static void op_fsync(fuse_req_t req, fuse_ino_t ino, int datasync, struct fuse_file_info *fi)
{
    (void)fi;
    LOCK;
    reply_r(req, lfs_fsync(FS, from_fuse(ino), datasync));
    UNLOCK;
}

static void op_flush(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
    (void)ino;
    (void)fi;
    fuse_reply_err(req, 0);
}

typedef struct rdbuf {
    fuse_req_t req;
    char *buf;
    size_t size, len;
    bool plus;
} rdbuf;

static int rd_cb(void *ctx, const char *name, size_t len, uint64_t ino, unsigned type, uint64_t next)
{
    rdbuf *b = ctx;
    char nm[LFS_NAME_MAX + 1];
    memcpy(nm, name, len);
    nm[len] = 0;
    struct stat st;
    memset(&st, 0, sizeof(st));
    st.st_ino = to_fuse(ino);
    st.st_mode = (mode_t)(type << 12);
    size_t need = fuse_add_direntry(b->req, NULL, 0, nm, NULL, 0);
    if (b->len + need > b->size)
        return 1;
    fuse_add_direntry(b->req, b->buf + b->len, b->size - b->len, nm, &st, (off_t)next);
    b->len += need;
    return 0;
}

static void op_opendir(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
    LOCK;
    lfs_stat s;
    int r = lfs_getattr(FS, from_fuse(ino), &s);
    if (r < 0)
        fuse_reply_err(req, -r);
    else if (!S_ISDIR(s.mode))
        fuse_reply_err(req, ENOTDIR);
    else
        fuse_reply_open(req, fi);
    UNLOCK;
}

static void op_readdir(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off, struct fuse_file_info *fi)
{
    (void)fi;
    LOCK;
    rdbuf b = { req, malloc(size), size, 0, false };
    int r = b.buf ? lfs_readdir(FS, from_fuse(ino), (uint64_t)off, rd_cb, &b) : -ENOMEM;
    if (r < 0)
        fuse_reply_err(req, -r);
    else
        fuse_reply_buf(req, b.buf, b.len);
    free(b.buf);
    UNLOCK;
}

static void op_fsyncdir(fuse_req_t req, fuse_ino_t ino, int datasync, struct fuse_file_info *fi)
{
    op_fsync(req, ino, datasync, fi);
}

static void op_statfs(fuse_req_t req, fuse_ino_t ino)
{
    (void)ino;
    LOCK;
    lfs_statfs s;
    lfs_stat_fs(FS, &s);
    struct statvfs v;
    memset(&v, 0, sizeof(v));
    v.f_bsize = v.f_frsize = s.block_size;
    v.f_blocks = s.blocks;
    v.f_bfree = v.f_bavail = s.free_blocks;
    v.f_files = s.inodes;
    v.f_ffree = v.f_favail = s.free_inodes;
    v.f_namemax = s.name_max;
    fuse_reply_statfs(req, &v);
    UNLOCK;
}

static void op_setxattr(fuse_req_t req, fuse_ino_t ino, const char *name, const char *value, size_t size, int flags)
{
    LOCK;
    unsigned f = (flags & XATTR_CREATE ? LFS_XATTR_CREATE : 0) | (flags & XATTR_REPLACE ? LFS_XATTR_REPLACE : 0);
    reply_r(req, lfs_setxattr(FS, from_fuse(ino), name, value, size, f));
    UNLOCK;
}

static void op_getxattr(fuse_req_t req, fuse_ino_t ino, const char *name, size_t size)
{
    LOCK;
    char *buf = size ? malloc(size) : NULL;
    long long n = lfs_getxattr(FS, from_fuse(ino), name, buf, size);
    if (n < 0)
        fuse_reply_err(req, (int)-n);
    else if (size == 0)
        fuse_reply_xattr(req, (size_t)n);
    else
        fuse_reply_buf(req, buf, (size_t)n);
    free(buf);
    UNLOCK;
}

static void op_listxattr(fuse_req_t req, fuse_ino_t ino, size_t size)
{
    LOCK;
    char *buf = size ? malloc(size) : NULL;
    long long n = lfs_listxattr(FS, from_fuse(ino), buf, size);
    if (n < 0)
        fuse_reply_err(req, (int)-n);
    else if (size == 0)
        fuse_reply_xattr(req, (size_t)n);
    else
        fuse_reply_buf(req, buf, (size_t)n);
    free(buf);
    UNLOCK;
}

static void op_removexattr(fuse_req_t req, fuse_ino_t ino, const char *name)
{
    LOCK;
    reply_r(req, lfs_removexattr(FS, from_fuse(ino), name));
    UNLOCK;
}

static void op_fallocate(fuse_req_t req, fuse_ino_t ino, int mode, off_t off, off_t len, struct fuse_file_info *fi)
{
    (void)fi;
    LOCK;
    unsigned m = (mode & FALLOC_FL_KEEP_SIZE ? LFS_FALLOC_KEEP_SIZE : 0) |
                 (mode & FALLOC_FL_PUNCH_HOLE ? LFS_FALLOC_PUNCH_HOLE : 0);
    if (mode & ~(FALLOC_FL_KEEP_SIZE | FALLOC_FL_PUNCH_HOLE))
        fuse_reply_err(req, EOPNOTSUPP);
    else
        reply_r(req, lfs_fallocate(FS, from_fuse(ino), m, (uint64_t)off, (uint64_t)len));
    UNLOCK;
}

static void op_lseek(fuse_req_t req, fuse_ino_t ino, off_t off, int whence, struct fuse_file_info *fi)
{
    (void)fi;
    LOCK;
    if (whence != SEEK_DATA && whence != SEEK_HOLE) {
        fuse_reply_err(req, EINVAL);
        UNLOCK;
        return;
    }
    long long r = lfs_seek_data(FS, from_fuse(ino), (uint64_t)off, whence == SEEK_HOLE);
    if (r < 0)
        fuse_reply_err(req, (int)-r);
    else
        fuse_reply_lseek(req, (off_t)r);
    UNLOCK;
}

static void op_destroy(void *u)
{
    (void)u;
    LOCK;
    int r = lfs_unmount(FS);
    if (r < 0)
        fprintf(stderr, "lumenfs-fuse: unmount: %s\n", lfs_strerror(r));
    FS = NULL;
    UNLOCK;
}

static const struct fuse_lowlevel_ops OPS = {
    .destroy = op_destroy, .lookup = op_lookup, .forget = op_forget, .forget_multi = op_forget_multi,
    .getattr = op_getattr, .setattr = op_setattr,
    .readlink = op_readlink, .mknod = op_mknod, .mkdir = op_mkdir, .unlink = op_unlink, .rmdir = op_rmdir,
    .symlink = op_symlink, .rename = op_rename, .link = op_link, .open = op_open, .read = op_read,
    .write = op_write, .flush = op_flush, .release = op_release, .fsync = op_fsync, .opendir = op_opendir,
    .readdir = op_readdir, .fsyncdir = op_fsyncdir, .statfs = op_statfs, .setxattr = op_setxattr,
    .getxattr = op_getxattr, .listxattr = op_listxattr, .removexattr = op_removexattr, .create = op_create,
    .fallocate = op_fallocate, .lseek = op_lseek,
};

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: lumenfs-fuse image mountpoint [-f] [-d] [-o options]\n"
                        "  -o ro             read-only\n  -o data=journal   journal file data for this mount\n");
        return 2;
    }
    const char *image = argv[1];
    unsigned mflags = 0;
    // pull our own -o options out; pass the rest to FUSE
    char **fargv = calloc((size_t)argc + 4, sizeof(char *));
    int fargc = 0;
    fargv[fargc++] = argv[0];
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) {
            char *opts = strdup(argv[++i]), *keep = calloc(strlen(opts) + 1, 1), *save = NULL;
            for (char *t = strtok_r(opts, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
                if (!strcmp(t, "data=journal"))
                    mflags |= LFS_MOUNT_DATA_JOURNAL;
                else if (!strcmp(t, "data=ordered"))
                    mflags |= LFS_MOUNT_DATA_ORDERED;
                else {
                    if (!strcmp(t, "ro"))
                        mflags |= LFS_MOUNT_RDONLY;
                    if (*keep)
                        strcat(keep, ",");
                    strcat(keep, t);
                }
            }
            if (*keep) {
                fargv[fargc++] = "-o";
                fargv[fargc++] = keep;
            }
        } else
            fargv[fargc++] = argv[i];
    }
    fargv[fargc++] = "-o";
    fargv[fargc++] = "default_permissions,fsname=lumenfs,subtype=lumenfs";
    int r = fdev_open(&DEV, image, !(mflags & LFS_MOUNT_RDONLY), 0);
    if (r < 0) {
        fprintf(stderr, "lumenfs-fuse: %s: %s\n", image, strerror(-r));
        return 1;
    }
    BDEV = fdev_bdev(&DEV);
    lfs_mount_info mi;
    if ((r = lfs_mount(&BDEV, mflags, &FS, &mi)) < 0) {
        fprintf(stderr, "lumenfs-fuse: %s: %s\n", image, lfs_strerror(r));
        return 1;
    }
    if (mi.replayed || mi.orphans)
        fprintf(stderr, "lumenfs-fuse: recovered %u transactions, %u orphans\n", mi.replayed_tx, mi.orphans);
    struct fuse_args args = FUSE_ARGS_INIT(fargc, fargv);
    struct fuse_cmdline_opts opts;
    if (fuse_parse_cmdline(&args, &opts) != 0 || !opts.mountpoint) {
        fprintf(stderr, "lumenfs-fuse: bad arguments\n");
        lfs_unmount(FS);
        return 2;
    }
    struct fuse_session *se = fuse_session_new(&args, &OPS, sizeof(OPS), NULL);
    if (!se || fuse_set_signal_handlers(se) != 0 || fuse_session_mount(se, opts.mountpoint) != 0) {
        fprintf(stderr, "lumenfs-fuse: cannot mount on %s\n", opts.mountpoint);
        lfs_unmount(FS);
        return 1;
    }
    fuse_daemonize(opts.foreground);
    int ret = opts.singlethread ? fuse_session_loop(se) : fuse_session_loop_mt(se, NULL);
    fuse_session_unmount(se);
    fuse_remove_signal_handlers(se);
    fuse_session_destroy(se);
    free(opts.mountpoint);
    fuse_opt_free_args(&args);
    if (FS)
        lfs_unmount(FS);
    close(DEV.fd);
    return ret ? 1 : 0;
}
