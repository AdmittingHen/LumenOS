/* SPDX-License-Identifier: MIT
 * liblumenfs — the LumenFS implementation shared by mkfs, fsck, the FUSE tool, the Core kernel driver and the
 * installer (docs/lumenfs-format.md). No OS calls: storage, time and memory come from the caller (block-device ops;
 * malloc/free/memcpy from the C library, which the Core kernel provides too).
 *
 * The API is inode-based, like a VFS: path walking is the caller's (lfs_resolve is a convenience for tools).
 * All functions return 0 / a byte count, or a negative errno. -EUCLEAN means on-disk corruption was detected
 * (the volume is then marked as needing fsck). Single-threaded: callers serialise (the FUSE tool and the Core
 * driver hold one lock per volume).
 */
#ifndef LUMEN_LUMENFS_H
#define LUMEN_LUMENFS_H
#include <lumen/lumenfs_format.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct lfs_bdev {
    void *ctx;
    uint64_t blocks; /* device size in 4 KiB blocks */
    int (*read)(void *ctx, uint64_t block, uint32_t count, void *buf);
    int (*write)(void *ctx, uint64_t block, uint32_t count, const void *buf);
    int (*flush)(void *ctx); /* everything written before is durable when this returns */
    void (*now)(void *ctx, int64_t *sec, uint32_t *nsec); /* may be NULL: time 0 */
} lfs_bdev;

typedef struct lfs_fs lfs_fs;

/* ---------------- mkfs ---------------- */

typedef struct lfs_mkfs_opts {
    const char *label;
    uint8_t uuid[16];          /* caller supplies randomness (all zero is allowed but discouraged) */
    uint8_t hash_seed[16];
    uint32_t bytes_per_inode;  /* 0: 16384 */
    uint32_t journal_blocks;   /* 0: default (1/64 of the volume, 256..16384) */
    uint32_t data_mode;        /* LFS_DATA_ORDERED or LFS_DATA_JOURNAL */
    int64_t time;              /* creation time; 0: now() */
    uint32_t root_uid, root_gid; /* owner of the root directory */
} lfs_mkfs_opts;

int lfs_mkfs(const lfs_bdev *dev, const lfs_mkfs_opts *opts);

/* ---------------- mount ---------------- */

enum {
    LFS_MOUNT_RDONLY = 1u << 0,      /* no writes at all (journal not replayed: fails if replay is needed) */
    LFS_MOUNT_DATA_JOURNAL = 1u << 1,
    LFS_MOUNT_DATA_ORDERED = 1u << 2, /* override the volume default */
    LFS_MOUNT_NO_ORPHANS = 1u << 3,   /* fsck: do not process the orphan list */
};

typedef struct lfs_mount_info {
    bool replayed;          /* the journal held committed transactions that were applied */
    uint32_t replayed_tx;
    uint32_t orphans;       /* orphan entries processed */
    bool was_unclean;
} lfs_mount_info;

int lfs_mount(const lfs_bdev *dev, unsigned flags, lfs_fs **out, lfs_mount_info *info);
int lfs_unmount(lfs_fs *fs); /* commits, marks clean, frees; fs is gone even on error */
int lfs_sync(lfs_fs *fs);    /* commit the running transaction */
const lfs_super *lfs_superblock(const lfs_fs *fs);

typedef struct lfs_statfs {
    uint64_t blocks, free_blocks, inodes, free_inodes;
    uint32_t block_size, name_max;
} lfs_statfs;
int lfs_stat_fs(lfs_fs *fs, lfs_statfs *st);
int lfs_set_label(lfs_fs *fs, const char *label);
int lfs_set_default_data_mode(lfs_fs *fs, uint32_t mode); /* LFS_DATA_ORDERED / LFS_DATA_JOURNAL */

/* ---------------- inodes ---------------- */

typedef struct lfs_stat {
    uint64_t ino, size, blocks; /* blocks in 512-byte units, like st_blocks */
    uint32_t mode, links, uid, gid, rdev, flags, generation;
    int64_t atime, mtime, ctime, btime;
    uint32_t atime_ns, mtime_ns, ctime_ns, btime_ns;
} lfs_stat;

int lfs_getattr(lfs_fs *fs, uint64_t ino, lfs_stat *st);

enum {
    LFS_SET_MODE = 1u << 0, LFS_SET_UID = 1u << 1, LFS_SET_GID = 1u << 2, LFS_SET_SIZE = 1u << 3,
    LFS_SET_ATIME = 1u << 4, LFS_SET_MTIME = 1u << 5, LFS_SET_ATIME_NOW = 1u << 6, LFS_SET_MTIME_NOW = 1u << 7,
    LFS_SET_FLAGS = 1u << 8,
};
typedef struct lfs_setattr {
    unsigned valid;
    uint32_t mode, uid, gid, flags; /* mode: permission bits only (type is fixed) */
    uint64_t size;
    int64_t atime, mtime;
    uint32_t atime_ns, mtime_ns;
} lfs_setattr;
int lfs_set_attr(lfs_fs *fs, uint64_t ino, const lfs_setattr *req);

/* Open counts keep unlinked-but-open inodes alive (they sit on the orphan list until the last release). */
int lfs_open(lfs_fs *fs, uint64_t ino);
int lfs_release(lfs_fs *fs, uint64_t ino);

/* ---------------- files ---------------- */

long long lfs_read(lfs_fs *fs, uint64_t ino, uint64_t off, void *buf, size_t len);
long long lfs_write(lfs_fs *fs, uint64_t ino, uint64_t off, const void *buf, size_t len);
long long lfs_append(lfs_fs *fs, uint64_t ino, const void *buf, size_t len); /* O_APPEND: atomic end-of-file */
int lfs_truncate(lfs_fs *fs, uint64_t ino, uint64_t size);
enum { LFS_FALLOC_KEEP_SIZE = 1, LFS_FALLOC_PUNCH_HOLE = 2 }; /* PUNCH requires KEEP_SIZE, as in Linux */
int lfs_fallocate(lfs_fs *fs, uint64_t ino, unsigned mode, uint64_t off, uint64_t len);
int lfs_fsync(lfs_fs *fs, uint64_t ino, bool datasync);
/* SEEK_DATA / SEEK_HOLE support: next data (or hole) offset at or after off; -ENXIO past the end. */
long long lfs_seek_data(lfs_fs *fs, uint64_t ino, uint64_t off, bool hole);

/* ---------------- namespace ---------------- */

int lfs_lookup(lfs_fs *fs, uint64_t dir, const char *name, uint64_t *ino);
/* mode includes the type: S_IFREG, S_IFIFO, S_IFCHR, S_IFBLK, S_IFSOCK (lfs_create) or is forced (mkdir). */
int lfs_create(lfs_fs *fs, uint64_t dir, const char *name, uint32_t mode, uint32_t uid, uint32_t gid, uint32_t rdev,
               uint64_t *ino);
int lfs_mkdir(lfs_fs *fs, uint64_t dir, const char *name, uint32_t mode, uint32_t uid, uint32_t gid, uint64_t *ino);
int lfs_symlink(lfs_fs *fs, uint64_t dir, const char *name, const char *target, uint32_t uid, uint32_t gid,
                uint64_t *ino);
long long lfs_readlink(lfs_fs *fs, uint64_t ino, char *buf, size_t len); /* not NUL-terminated */
int lfs_link(lfs_fs *fs, uint64_t ino, uint64_t dir, const char *name);
int lfs_unlink(lfs_fs *fs, uint64_t dir, const char *name);
int lfs_rmdir(lfs_fs *fs, uint64_t dir, const char *name);
enum { LFS_RENAME_NOREPLACE = 1, LFS_RENAME_EXCHANGE = 2 };
int lfs_rename(lfs_fs *fs, uint64_t olddir, const char *oldname, uint64_t newdir, const char *newname,
               unsigned flags);

/* readdir: calls cb for entries with cookie ≥ start ('.' = 0, '..' = 1); cb returns non-zero to stop (that entry
 * counts as not delivered: resume with its cookie). next_cookie of the last delivered entry is passed to cb. */
typedef int (*lfs_readdir_cb)(void *ctx, const char *name, size_t name_len, uint64_t ino, unsigned type,
                              uint64_t next_cookie);
int lfs_readdir(lfs_fs *fs, uint64_t dir, uint64_t start, lfs_readdir_cb cb, void *ctx);

/* Resolve an absolute path ("/a/b") without following a final symlink; intermediate symlinks are not followed
 * either (tools only). */
int lfs_resolve(lfs_fs *fs, const char *path, uint64_t *ino);

/* ---------------- extended attributes ---------------- */

enum { LFS_XATTR_CREATE = 1, LFS_XATTR_REPLACE = 2 };
/* Full names ("user.foo", "security.selinux", "system.posix_acl_access"). get/list: size 0 returns the length. */
long long lfs_getxattr(lfs_fs *fs, uint64_t ino, const char *name, void *value, size_t size);
int lfs_setxattr(lfs_fs *fs, uint64_t ino, const char *name, const void *value, size_t size, unsigned flags);
long long lfs_listxattr(lfs_fs *fs, uint64_t ino, char *list, size_t size); /* NUL-separated */
int lfs_removexattr(lfs_fs *fs, uint64_t ino, const char *name);

/* ---------------- checking ---------------- */

typedef struct lfs_fsck_report {
    unsigned errors, fixed, warnings;
    bool replayed;
    uint64_t files, dirs, used_blocks, used_inodes;
} lfs_fsck_report;
enum { LFS_FSCK_REPAIR = 1u << 0, LFS_FSCK_VERBOSE = 1u << 1 };
/* Check (and with REPAIR, fix) the volume; replays the journal first unless the device is read-only for us.
 * log may be NULL; it receives one human-readable line per finding. Returns 0 if the volume is (now) clean,
 * 1 if errors remain, or a negative errno. */
int lfs_fsck(const lfs_bdev *dev, unsigned flags, void (*log)(void *ctx, const char *line), void *log_ctx,
             lfs_fsck_report *report);

/* ---------------- helpers shared with the tools ---------------- */

uint32_t lfs_crc32c(uint32_t crc, const void *data, size_t len); /* crc = 0 to start a new checksum */
uint32_t lfs_super_checksum(const lfs_super *sb); /* for tools that edit a superblock (lumenfs-tune, tests) */
uint64_t lfs_name_hash(const uint8_t seed[16], const char *name, size_t len);
const char *lfs_strerror(int err);

#endif
