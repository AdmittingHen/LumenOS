/* SPDX-License-Identifier: MIT
 * liblumenfs internals: buffer cache, transactions, allocation, inode I/O, extent and directory trees. */
#ifndef LFS_INTERNAL_H
#define LFS_INTERNAL_H
#include <lumen/lumenfs.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#ifndef EUCLEAN
#define EUCLEAN 117
#endif

#define S_IFMT_ 0170000u
#define S_IFDIR_ 0040000u
#define S_IFREG_ 0100000u
#define S_IFLNK_ 0120000u
#define S_IFCHR_ 0020000u
#define S_IFBLK_ 0060000u
#define S_IFIFO_ 0010000u
#define S_IFSOCK_ 0140000u
#define IS_DIR(m) (((m) & S_IFMT_) == S_IFDIR_)
#define IS_REG(m) (((m) & S_IFMT_) == S_IFREG_)
#define IS_LNK(m) (((m) & S_IFMT_) == S_IFLNK_)

/* ---------------- buffers ---------------- */

enum buf_kind {
    BK_RAW,     /* no checksum handled at commit (data in data=journal mode, inode tables, block 0) */
    BK_CSUM,    /* crc32c at offset 4092 computed at commit */
    BK_BBITMAP, /* checksum lives in the group descriptor */
    BK_IBITMAP,
    BK_GDT,     /* filled from fs->gd at commit */
};

typedef struct lfs_buf {
    uint64_t blk;
    uint8_t *data;
    uint32_t refs;
    uint32_t group; /* bitmaps: owning group */
    uint8_t kind;
    bool dirty;
    bool stale; /* freed while held: destroyed on the last release */
    struct lfs_buf *hnext;
    struct lfs_buf *lprev, *lnext; /* LRU of clean, unreferenced buffers */
    struct lfs_buf *dnext;          /* dirty list */
} lfs_buf;

#define LFS_HASH_BUCKETS 4096u
#define LFS_CACHE_CLEAN_MAX 4096u /* clean buffers kept (16 MiB) */

typedef struct lfs_open_ent {
    uint64_t ino;
    uint32_t count;
} lfs_open_ent;

struct lfs_fs {
    lfs_bdev dev;
    lfs_super sb;
    bool sb_dirty, rdonly, errors;
    unsigned data_mode;
    lfs_group_desc *gd;
    uint8_t *gd_dirty;      /* one byte per group */
    uint8_t **committed;    /* per group: block bitmap as of the last commit, while blocks freed since */
    lfs_buf *hash[LFS_HASH_BUCKETS];
    lfs_buf *lru_head, *lru_tail;
    uint32_t nclean, ndirty;
    lfs_buf *dirty;
    uint64_t jseq;          /* sequence of the next transaction */
    uint32_t max_tx;        /* blocks a transaction may hold */
    lfs_open_ent *open;
    size_t nopen, capopen;
    uint32_t alloc_rotor;   /* group to start inode searches for directories */
    uint64_t free_total;    /* free blocks (sum of the descriptors) */
    uint64_t reserve;       /* blocks only deletions may use, so freeing space always works on a full disk */
    int privileged;         /* > 0 while a deletion path runs */
    bool in_orphan_processing;
};

#define TX_BUDGET 96u /* blocks one operation (or one chunk of a large one) may dirty */

/* cache.c */
int lfs_bread(lfs_fs *fs, uint64_t blk, uint8_t kind, lfs_buf **out); /* reads; verifies BK_CSUM blocks */
int lfs_bget_new(lfs_fs *fs, uint64_t blk, uint8_t kind, lfs_buf **out); /* zeroed, no read */
void lfs_brelse(lfs_fs *fs, lfs_buf *b);
void lfs_bdirty(lfs_fs *fs, lfs_buf *b);
void lfs_bforget(lfs_fs *fs, uint64_t blk); /* drop a cached block (freed), dirty or not */
int lfs_tx_begin(lfs_fs *fs, uint32_t budget);
int lfs_commit(lfs_fs *fs);
int lfs_journal_replay(lfs_fs *fs, uint32_t *ntx);
void lfs_cache_destroy(lfs_fs *fs);
int lfs_fail(lfs_fs *fs, int err); /* records corruption (EUCLEAN) and returns err */
uint32_t lfs_csum(const lfs_fs *fs, uint64_t location, const void *data, size_t len, size_t csum_off);
bool lfs_block_csum_ok(const lfs_fs *fs, uint64_t blk, const uint8_t *data);
void lfs_block_csum_set(const lfs_fs *fs, uint64_t blk, uint8_t *data);
uint32_t lfs_bitmap_csum(const lfs_fs *fs, uint64_t blk, const uint8_t *data);
void lfs_now(lfs_fs *fs, int64_t *sec, uint32_t *nsec);
int lfs_data_read(lfs_fs *fs, uint64_t pblk, uint8_t *buf);
int lfs_data_write(lfs_fs *fs, uint64_t pblk, const uint8_t *buf);
int lfs_dev_zero(lfs_fs *fs, uint64_t pblk, uint64_t count);
uint32_t lfs_super_csum(const lfs_super *sb);
uint32_t lfs_gd_csum(const lfs_super *sb, uint32_t g, const lfs_group_desc *gd);
uint32_t lfs_inode_csum(const lfs_super *sb, uint64_t ino, const lfs_inode *in);

/* alloc.c */
int lfs_balloc(lfs_fs *fs, uint64_t goal, uint32_t want, uint64_t *start, uint32_t *got); /* contiguous run */
int lfs_bfree(lfs_fs *fs, uint64_t start, uint64_t count);
int lfs_ialloc(lfs_fs *fs, uint64_t parent, bool dir, uint64_t *ino);
int lfs_ifree(lfs_fs *fs, uint64_t ino, bool dir);
bool lfs_block_in_use(lfs_fs *fs, uint64_t blk); /* fsck / tests */
/* Could n blocks be allocated right now? Tree operations check this before changing anything, so a split never
 * stops half way for lack of space. */
bool lfs_space_for(lfs_fs *fs, uint64_t n);
uint64_t lfs_space_avail(lfs_fs *fs); /* blocks the current context may allocate */
void lfs_committed_reset(lfs_fs *fs);

/* inode.c */
int lfs_iget(lfs_fs *fs, uint64_t ino, lfs_inode *in);  /* -EUCLEAN on checksum failure, -ENOENT if free */
int lfs_iget_raw(lfs_fs *fs, uint64_t ino, lfs_inode *in, bool *csum_ok);
int lfs_iput(lfs_fs *fs, uint64_t ino, lfs_inode *in);  /* computes the checksum, dirties the table block */
void lfs_touch(lfs_fs *fs, lfs_inode *in, bool a, bool m, bool c);
uint32_t lfs_open_count(lfs_fs *fs, uint64_t ino);
int lfs_inode_evict(lfs_fs *fs, uint64_t ino); /* free all blocks + the inode (links == 0, not open) */
unsigned lfs_mode_dt(uint32_t mode);

/* extent.c */
typedef struct lfs_map {
    uint64_t physical; /* 0 for a hole */
    uint32_t len;      /* blocks from lblk with the same state (hole length is up to the next extent / max) */
    bool unwritten;
} lfs_map;
int lfs_ext_init(lfs_inode *in);
int lfs_ext_map(lfs_fs *fs, lfs_inode *in, uint32_t lblk, lfs_map *m);
int lfs_ext_insert(lfs_fs *fs, uint64_t ino, lfs_inode *in, uint32_t lblk, uint32_t len, uint64_t pblk,
                   bool unwritten);
/* Remove the mapping of [lblk, lblk+len); free_data frees the data blocks. */
int lfs_ext_remove(lfs_fs *fs, uint64_t ino, lfs_inode *in, uint32_t lblk, uint64_t len, bool free_data);
/* Mark [lblk, lblk+len) written (all of it must be mapped). */
int lfs_ext_mark_written(lfs_fs *fs, uint64_t ino, lfs_inode *in, uint32_t lblk, uint32_t len);
typedef int (*lfs_ext_visit)(void *ctx, int depth, uint64_t node_blk, const lfs_extent *e);
int lfs_ext_walk(lfs_fs *fs, const lfs_inode *in, lfs_ext_visit fn, void *ctx); /* e NULL = node visit */
int lfs_ext_last(lfs_fs *fs, const lfs_inode *in, lfs_extent *e); /* 1 found, 0 empty tree, <0 error */

/* file.c */
int lfs_file_truncate_blocks(lfs_fs *fs, uint64_t ino, lfs_inode *in, uint64_t size, bool *done);
int lfs_inline_to_extents(lfs_fs *fs, uint64_t ino, lfs_inode *in);
long long lfs_file_write_raw(lfs_fs *fs, uint64_t ino, lfs_inode *in, uint64_t off, const void *buf, size_t len);

/* dir.c */
int lfs_dir_init(lfs_inode *in, uint64_t parent);
int lfs_dir_lookup(lfs_fs *fs, lfs_inode *dir, const char *name, size_t len, uint64_t *ino, unsigned *type);
int lfs_dir_add(lfs_fs *fs, uint64_t dino, lfs_inode *dir, const char *name, size_t len, uint64_t ino,
                unsigned type);
int lfs_dir_remove(lfs_fs *fs, uint64_t dino, lfs_inode *dir, const char *name, size_t len);
int lfs_dir_set(lfs_fs *fs, uint64_t dino, lfs_inode *dir, const char *name, size_t len, uint64_t ino,
                unsigned type); /* replace the target of an existing entry */
int lfs_dir_iter(lfs_fs *fs, const lfs_inode *dir, uint64_t start, lfs_readdir_cb cb, void *ctx);
int lfs_dir_free_all(lfs_fs *fs, uint64_t dino, lfs_inode *dir); /* free every node (dir must be empty) */
typedef int (*lfs_dir_node_visit)(void *ctx, uint64_t blk, const uint8_t *node);
int lfs_dir_walk_nodes(lfs_fs *fs, const lfs_inode *dir, lfs_dir_node_visit fn, void *ctx);
bool lfs_name_ok(const char *name, size_t len);
bool lfs_dir_node_valid(const uint8_t *node, int level);

/* xattr.c */
int lfs_xattr_free_all(lfs_fs *fs, uint64_t ino, lfs_inode *in);

/* mount.c */
bool lfs_super_ok(const lfs_super *sb, uint64_t dev_blocks);
int lfs_read_super(const lfs_bdev *dev, lfs_super *sb, bool *used_backup);
int lfs_load_gdt(lfs_fs *fs);
lfs_fs *lfs_fs_alloc(const lfs_bdev *dev, const lfs_super *sb);
void lfs_fs_free(lfs_fs *fs);
int lfs_needs_replay(lfs_fs *fs, bool *need);
int lfs_write_backup_super(lfs_fs *fs);

/* namei.c */
int lfs_orphan_add(lfs_fs *fs, uint64_t ino, char kind);
int lfs_orphan_remove(lfs_fs *fs, uint64_t ino, char kind);
int lfs_orphans_process(lfs_fs *fs, uint32_t *count);

static inline uint32_t lfs_min32(uint64_t a, uint64_t b) { return (uint32_t)(a < b ? a : b); }
static inline uint64_t lfs_min64(uint64_t a, uint64_t b) { return a < b ? a : b; }

#endif
