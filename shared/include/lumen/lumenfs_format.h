/* SPDX-License-Identifier: MIT
 * LumenFS on-disk structures, version 1.0 — the C form of docs/lumenfs-format.md.
 * Shared by liblumenfs, the tools, the Core driver and the Linux driver. No OS dependencies.
 * Structures are stored as-is: both editions are x86-64 (little-endian); this is checked at compile time.
 */
#ifndef LUMEN_LUMENFS_FORMAT_H
#define LUMEN_LUMENFS_FORMAT_H
#include <stddef.h>
#include <stdint.h>

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "LumenFS structures are stored in host order; add byte swapping for big-endian hosts"
#endif

#define LFS_BLOCK_SIZE        4096u
#define LFS_BLOCK_SHIFT       12
#define LFS_BLOCKS_PER_GROUP  32768u
#define LFS_INODE_SIZE        256u
#define LFS_INODES_PER_BLOCK  (LFS_BLOCK_SIZE / LFS_INODE_SIZE)
#define LFS_SUPER_OFFSET      1024u
#define LFS_MAGIC             "LUMENFS"
#define LFS_VERSION_MAJOR     1
#define LFS_VERSION_MINOR     0
#define LFS_MIN_BLOCKS        1024u /* 4 MiB */

#define LFS_ROOT_INO          2u
#define LFS_ORPHAN_INO        5u
#define LFS_FIRST_INO         11u

#define LFS_COMPAT_XATTR      (1u << 0)
#define LFS_INCOMPAT_EXTENTS  (1u << 0)
#define LFS_INCOMPAT_DIRBTREE (1u << 1)
#define LFS_INCOMPAT_INLINE   (1u << 2)
#define LFS_INCOMPAT_SNAPSHOTS (1u << 31) /* reserved for copy-on-write snapshots */
#define LFS_INCOMPAT_SUPPORTED (LFS_INCOMPAT_EXTENTS | LFS_INCOMPAT_DIRBTREE | LFS_INCOMPAT_INLINE)
#define LFS_RO_COMPAT_SUPPORTED 0u
#define LFS_COMPAT_SUPPORTED  LFS_COMPAT_XATTR

#define LFS_STATE_CLEAN       (1u << 0)
#define LFS_STATE_ERRORS      (1u << 1)

#define LFS_DATA_ORDERED      0u
#define LFS_DATA_JOURNAL      1u

typedef struct lfs_super {
    char magic[8];
    uint16_t version_major, version_minor;
    uint32_t block_size;
    uint64_t block_count, inode_count, free_blocks, free_inodes;
    uint32_t blocks_per_group, inodes_per_group, group_count, gdt_blocks;
    uint64_t journal_start;
    uint32_t journal_blocks;
    uint32_t feature_compat, feature_ro_compat, feature_incompat;
    uint8_t uuid[16];
    char label[64];
    uint8_t hash_seed[16];
    int64_t mkfs_time, mount_time, write_time;
    uint32_t mount_count, state, default_data_mode, next_generation;
    uint64_t root_ino, orphan_ino;
    uint8_t reserved[780];
    uint32_t csum;
} lfs_super;

typedef struct lfs_group_desc {
    uint64_t block_bitmap, inode_bitmap, inode_table;
    uint32_t free_blocks, free_inodes, dirs, flags;
    uint32_t block_bitmap_csum, inode_bitmap_csum;
    uint8_t reserved[12];
    uint32_t csum;
} lfs_group_desc;
#define LFS_GD_PER_BLOCK (LFS_BLOCK_SIZE / sizeof(lfs_group_desc))
#define LFS_GD_TABLE_ZEROED (1u << 0)

#define LFS_INODE_DATA_SIZE   112u
#define LFS_INODE_XATTR_SIZE  44u
#define LFS_INLINE_MAX        LFS_INODE_DATA_SIZE

#define LFS_IFL_INLINE        (1u << 0)
#define LFS_IFL_EXTENTS       (1u << 1)
#define LFS_IFL_DIR_BTREE     (1u << 2)
#define LFS_IFL_IMMUTABLE     (1u << 4)
#define LFS_IFL_APPEND        (1u << 5)
#define LFS_IFL_NOATIME       (1u << 6)

typedef struct lfs_inode {
    uint16_t mode, links;
    uint32_t uid, gid, flags;
    uint64_t size, blocks;
    int64_t atime, mtime, ctime, btime;
    uint32_t atime_ns, mtime_ns, ctime_ns, btime_ns;
    uint32_t generation, rdev;
    uint64_t xattr_block;
    uint8_t data[LFS_INODE_DATA_SIZE];
    uint8_t xattr_inline[LFS_INODE_XATTR_SIZE];
    uint32_t csum;
} lfs_inode;

/* ---- extent trees ---- */
#define LFS_EXT_MAGIC      0xE57Au
#define LFS_EXT_UNWRITTEN  0x80000000u
#define LFS_EXT_MAX_LEN    0x7FFFFFFFu
#define LFS_EXT_ROOT_MAX   6u
#define LFS_EXT_NODE_MAX   254u

typedef struct lfs_ext_header {
    uint16_t magic, entries, max, depth;
    uint64_t reserved;
} lfs_ext_header;

typedef struct lfs_extent { /* depth 0 */
    uint32_t logical, len;
    uint64_t physical;
} lfs_extent;

typedef struct lfs_ext_index { /* depth > 0 */
    uint32_t logical, reserved;
    uint64_t child;
} lfs_ext_index;

/* ---- directories ---- */
#define LFS_DIR_LEAF_MAGIC  0x4C44524Cu
#define LFS_DIR_INNER_MAGIC 0x4C445249u
#define LFS_DIR_HDR         32u
#define LFS_DIR_SPACE       (LFS_BLOCK_SIZE - LFS_DIR_HDR - 4u) /* bytes 32..4091 */
#define LFS_NAME_MAX        255u

typedef struct lfs_dir_root { /* in the directory inode's data */
    uint64_t root, parent, entries;
    uint32_t depth, reserved;
} lfs_dir_root;

typedef struct lfs_dir_node {
    uint32_t magic;
    uint16_t level, count;
    uint32_t used, reserved;
    uint64_t next, prev;
} lfs_dir_node;

#define LFS_DIRENT_FIXED 18u /* hash 8, ino 8, type 1, name_len 1 */

/* DT_* values, as in <dirent.h> */
#define LFS_DT_UNKNOWN 0
#define LFS_DT_FIFO    1
#define LFS_DT_CHR     2
#define LFS_DT_DIR     4
#define LFS_DT_BLK     6
#define LFS_DT_REG     8
#define LFS_DT_LNK     10
#define LFS_DT_SOCK    12

/* ---- xattrs ---- */
#define LFS_XATTR_MAGIC 0x58415452u
#define LFS_XATTR_HDR   16u
enum { LFS_XA_USER = 1, LFS_XA_TRUSTED, LFS_XA_SECURITY, LFS_XA_ACL_ACCESS, LFS_XA_ACL_DEFAULT, LFS_XA_SYSTEM };

/* ---- journal ---- */
#define LFS_JSB_MAGIC   0x4C4A5342u
#define LFS_JDESC_MAGIC 0x4C4A4453u
#define LFS_JCOMMIT_MAGIC 0x4C4A434Du
#define LFS_JDESC_MAX   507u

typedef struct lfs_journal_super {
    uint32_t magic, version;
    uint64_t tail_seq;
    uint32_t tail, blocks;
} lfs_journal_super;

typedef struct lfs_journal_desc {
    uint32_t magic, reserved;
    uint64_t seq;
    uint32_t count, reserved2;
    uint64_t reserved3;
    /* uint64_t target[count] from byte 32 */
} lfs_journal_desc;

typedef struct lfs_journal_commit {
    uint32_t magic, reserved;
    uint64_t seq;
    uint32_t log_blocks, data_csum;
    int64_t time;
} lfs_journal_commit;

#define LFS_BLOCK_CSUM_OFF 4092u /* every 4 KiB metadata block keeps its csum here */

/* ---- layout checks ---- */
#ifdef __cplusplus
#define LFS_SA static_assert
#else
#define LFS_SA _Static_assert
#endif
LFS_SA(sizeof(lfs_super) == 1024, "superblock size");
LFS_SA(offsetof(lfs_super, journal_start) == 64, "superblock layout");
LFS_SA(offsetof(lfs_super, uuid) == 88, "superblock layout");
LFS_SA(offsetof(lfs_super, hash_seed) == 168, "superblock layout");
LFS_SA(offsetof(lfs_super, root_ino) == 224, "superblock layout");
LFS_SA(offsetof(lfs_super, csum) == 1020, "superblock layout");
LFS_SA(sizeof(lfs_group_desc) == 64, "group descriptor size");
LFS_SA(offsetof(lfs_group_desc, csum) == 60, "group descriptor layout");
LFS_SA(sizeof(lfs_inode) == LFS_INODE_SIZE, "inode size");
LFS_SA(offsetof(lfs_inode, generation) == 80, "inode layout");
LFS_SA(offsetof(lfs_inode, data) == 96, "inode layout");
LFS_SA(offsetof(lfs_inode, xattr_inline) == 208, "inode layout");
LFS_SA(offsetof(lfs_inode, csum) == 252, "inode layout");
LFS_SA(sizeof(lfs_ext_header) == 16 && sizeof(lfs_extent) == 16 && sizeof(lfs_ext_index) == 16, "extent sizes");
LFS_SA(16 + LFS_EXT_ROOT_MAX * 16 == LFS_INODE_DATA_SIZE, "extent root fits the inode");
LFS_SA(16 + LFS_EXT_NODE_MAX * 16 <= LFS_BLOCK_CSUM_OFF, "extent node fits a block");
LFS_SA(sizeof(lfs_dir_root) == 32 && sizeof(lfs_dir_node) == LFS_DIR_HDR, "directory sizes");
LFS_SA(sizeof(lfs_journal_desc) == 32 && 32 + LFS_JDESC_MAX * 8 <= LFS_BLOCK_CSUM_OFF, "journal descriptor");
#undef LFS_SA

/* Group layout, computable from the superblock alone. */
typedef struct lfs_layout {
    uint64_t start, blocks;      /* first block of the group and its length */
    uint64_t block_bitmap, inode_bitmap, inode_table;
    uint32_t inode_table_blocks;
    uint64_t data_start;         /* first block after the group's fixed metadata (and the journal in group 0) */
} lfs_layout;

static inline lfs_layout lfs_group_layout(const lfs_super *sb, uint32_t g)
{
    lfs_layout l;
    l.start = (uint64_t)g * sb->blocks_per_group;
    uint64_t end = l.start + sb->blocks_per_group;
    if (end > sb->block_count)
        end = sb->block_count;
    l.blocks = end - l.start;
    uint64_t p = l.start + (g == 0 ? 1 + sb->gdt_blocks : 0);
    l.block_bitmap = p;
    l.inode_bitmap = p + 1;
    l.inode_table = p + 2;
    l.inode_table_blocks = sb->inodes_per_group / LFS_INODES_PER_BLOCK;
    l.data_start = l.inode_table + l.inode_table_blocks;
    if (g == 0)
        l.data_start += sb->journal_blocks;
    return l;
}

#endif
