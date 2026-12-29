// SPDX-License-Identifier: MIT
// mkfs, mount, unmount, statfs.
#include "lfs_internal.h"

static int dev_write(const lfs_bdev *d, uint64_t blk, uint32_t n, const void *buf)
{
    return d->write(d->ctx, blk, n, buf);
}

/* ---------------- geometry ---------------- */

typedef struct geom {
    uint64_t blocks;
    uint32_t groups, ipg, gdt, journal;
} geom;

static uint32_t round16(uint64_t v) { return (uint32_t)((v + 15) / 16 * 16); }

static int compute_geom(uint64_t dev_blocks, const lfs_mkfs_opts *o, geom *g)
{
    uint64_t blocks = dev_blocks;
    uint32_t bpi = o && o->bytes_per_inode ? o->bytes_per_inode : 16384;
    if (bpi < LFS_BLOCK_SIZE / 4 || bpi > 1u << 26)
        return -EINVAL;
    for (int iter = 0; iter < 4; iter++) {
        if (blocks < LFS_MIN_BLOCKS)
            return -ENOSPC;
        uint64_t groups = (blocks + LFS_BLOCKS_PER_GROUP - 1) / LFS_BLOCKS_PER_GROUP;
        if (groups > UINT32_MAX)
            return -EFBIG;
        uint64_t span = blocks < LFS_BLOCKS_PER_GROUP ? blocks : LFS_BLOCKS_PER_GROUP;
        uint64_t ipg = round16(span * LFS_BLOCK_SIZE / bpi);
        if (ipg < 16)
            ipg = 16;
        if (ipg > 8192 && !(o && o->bytes_per_inode))
            ipg = 8192;
        if (ipg > LFS_BLOCKS_PER_GROUP)
            ipg = LFS_BLOCKS_PER_GROUP;
        uint32_t itb = (uint32_t)(ipg / LFS_INODES_PER_BLOCK);
        uint32_t gdt = (uint32_t)((groups + LFS_GD_PER_BLOCK - 1) / LFS_GD_PER_BLOCK);
        uint64_t last = blocks - (groups - 1) * LFS_BLOCKS_PER_GROUP;
        uint64_t last_fixed = 2 + itb + (groups == 1 ? 1 + gdt : 0) + 1 /* backup sb */;
        if (groups > 1 && last < last_fixed + 16) { // drop a runt last group
            blocks = (groups - 1) * LFS_BLOCKS_PER_GROUP;
            continue;
        }
        uint64_t g0 = groups == 1 ? blocks : LFS_BLOCKS_PER_GROUP;
        uint64_t g0_fixed = 1 + gdt + 2 + itb + (groups == 1 ? 1 : 0);
        uint64_t j = o && o->journal_blocks ? o->journal_blocks : blocks / 64;
        if (!(o && o->journal_blocks)) {
            if (j < 256)
                j = 256;
            if (j > 16384)
                j = 16384;
        }
        if (j < 64 || g0 < g0_fixed + 32 || j > (g0 - g0_fixed) / 2)
            return -ENOSPC;
        g->blocks = blocks;
        g->groups = (uint32_t)groups;
        g->ipg = (uint32_t)ipg;
        g->gdt = gdt;
        g->journal = (uint32_t)j;
        return 0;
    }
    return -ENOSPC;
}

static void bset(uint8_t *m, uint32_t i) { m[i >> 3] |= (uint8_t)(1u << (i & 7)); }

/* ---------------- mkfs ---------------- */

int lfs_mkfs(const lfs_bdev *dev, const lfs_mkfs_opts *o)
{
    geom g;
    int r = compute_geom(dev->blocks, o, &g);
    if (r < 0)
        return r;
    lfs_super sb;
    memset(&sb, 0, sizeof(sb));
    memcpy(sb.magic, LFS_MAGIC, 8);
    sb.version_major = LFS_VERSION_MAJOR;
    sb.version_minor = LFS_VERSION_MINOR;
    sb.block_size = LFS_BLOCK_SIZE;
    sb.block_count = g.blocks;
    sb.blocks_per_group = LFS_BLOCKS_PER_GROUP;
    sb.inodes_per_group = g.ipg;
    sb.group_count = g.groups;
    sb.inode_count = (uint64_t)g.groups * g.ipg;
    sb.gdt_blocks = g.gdt;
    sb.journal_blocks = g.journal;
    sb.feature_compat = 0;
    sb.feature_incompat = LFS_INCOMPAT_SUPPORTED;
    if (o) {
        memcpy(sb.uuid, o->uuid, 16);
        memcpy(sb.hash_seed, o->hash_seed, 16);
        if (o->label)
            strncpy(sb.label, o->label, sizeof(sb.label) - 1);
        sb.default_data_mode = o->data_mode == LFS_DATA_JOURNAL ? LFS_DATA_JOURNAL : LFS_DATA_ORDERED;
    }
    int64_t now = 0;
    uint32_t ns = 0;
    if (o && o->time)
        now = o->time;
    else if (dev->now)
        dev->now(dev->ctx, &now, &ns);
    sb.mkfs_time = sb.write_time = now;
    sb.state = LFS_STATE_CLEAN;
    sb.next_generation = 1;
    sb.root_ino = LFS_ROOT_INO;
    sb.orphan_ino = LFS_ORPHAN_INO;
    lfs_layout l0 = lfs_group_layout(&sb, 0);
    sb.journal_start = l0.inode_table + l0.inode_table_blocks;

    // A throwaway fs object gives us the checksum helpers.
    lfs_fs *fs = calloc(1, sizeof(*fs));
    lfs_group_desc *gd = calloc(g.groups, sizeof(*gd));
    uint8_t *buf = malloc(LFS_BLOCK_SIZE * 64), *bm = malloc(LFS_BLOCK_SIZE), *im = malloc(LFS_BLOCK_SIZE);
    if (!fs || !gd || !buf || !bm || !im) {
        r = -ENOMEM;
        goto out;
    }
    fs->sb = sb;
    fs->dev = *dev;
    memset(buf, 0, LFS_BLOCK_SIZE * 64);

    uint64_t total_free_blocks = 0, total_free_inodes = 0;
    for (uint32_t gi = 0; gi < g.groups && r == 0; gi++) {
        lfs_layout l = lfs_group_layout(&sb, gi);
        // zero the inode table
        for (uint32_t b = 0; b < l.inode_table_blocks && r == 0; b += 64) {
            uint32_t n = lfs_min32(64, l.inode_table_blocks - b);
            r = dev_write(dev, l.inode_table + b, n, buf);
        }
        memset(bm, 0, LFS_BLOCK_SIZE);
        uint32_t used = 0;
        for (uint64_t b = l.start; b < l.data_start; b++, used++)
            bset(bm, (uint32_t)(b - l.start));
        if (gi == g.groups - 1) { // backup superblock
            bset(bm, (uint32_t)(sb.block_count - 1 - l.start));
            used++;
        }
        for (uint32_t i = (uint32_t)l.blocks; i < LFS_BLOCKS_PER_GROUP; i++)
            bset(bm, i);
        memset(im, 0, LFS_BLOCK_SIZE);
        uint32_t iused = 0;
        if (gi == 0)
            for (uint32_t i = 0; i < LFS_FIRST_INO - 1; i++, iused++)
                bset(im, i);
        for (uint32_t i = g.ipg; i < LFS_BLOCK_SIZE * 8; i++)
            bset(im, i);
        gd[gi].block_bitmap = l.block_bitmap;
        gd[gi].inode_bitmap = l.inode_bitmap;
        gd[gi].inode_table = l.inode_table;
        gd[gi].free_blocks = (uint32_t)(l.blocks - used);
        gd[gi].free_inodes = g.ipg - iused;
        gd[gi].dirs = gi == 0 ? 2 : 0;
        gd[gi].flags = LFS_GD_TABLE_ZEROED;
        gd[gi].block_bitmap_csum = lfs_bitmap_csum(fs, l.block_bitmap, bm);
        gd[gi].inode_bitmap_csum = lfs_bitmap_csum(fs, l.inode_bitmap, im);
        gd[gi].csum = lfs_gd_csum(&sb, gi, &gd[gi]);
        total_free_blocks += gd[gi].free_blocks;
        total_free_inodes += gd[gi].free_inodes;
        if (r == 0)
            r = dev_write(dev, l.block_bitmap, 1, bm);
        if (r == 0)
            r = dev_write(dev, l.inode_bitmap, 1, im);
    }
    // the descriptor table
    for (uint32_t b = 0; b < g.gdt && r == 0; b++) {
        memset(bm, 0, LFS_BLOCK_SIZE);
        for (uint32_t i = 0; i < LFS_GD_PER_BLOCK; i++) {
            uint64_t gi = (uint64_t)b * LFS_GD_PER_BLOCK + i;
            if (gi < g.groups)
                memcpy(bm + i * sizeof(lfs_group_desc), &gd[gi], sizeof(lfs_group_desc));
        }
        r = dev_write(dev, 1 + b, 1, bm);
    }
    // the journal: zeroed, then its superblock
    for (uint32_t b = 0; b < g.journal && r == 0; b += 64)
        r = dev_write(dev, sb.journal_start + b, lfs_min32(64, g.journal - b), buf);
    if (r == 0) {
        memset(bm, 0, LFS_BLOCK_SIZE);
        lfs_journal_super js = { .magic = LFS_JSB_MAGIC, .version = 1, .tail_seq = 1, .tail = 1,
                                 .blocks = g.journal };
        memcpy(bm, &js, sizeof(js));
        lfs_block_csum_set(fs, sb.journal_start, bm);
        r = dev_write(dev, sb.journal_start, 1, bm);
    }
    // root (2) and orphan (5) directories in the zeroed table
    if (r == 0) {
        memset(bm, 0, LFS_BLOCK_SIZE);
        uint64_t dirs[2] = { LFS_ROOT_INO, LFS_ORPHAN_INO };
        uint16_t modes[2] = { (uint16_t)(S_IFDIR_ | 0755), (uint16_t)(S_IFDIR_ | 0700) };
        for (int i = 0; i < 2; i++) {
            lfs_inode in;
            memset(&in, 0, sizeof(in));
            in.mode = modes[i];
            in.links = 2;
            if (dirs[i] == LFS_ROOT_INO && o) {
                in.uid = o->root_uid;
                in.gid = o->root_gid;
            }
            in.atime = in.mtime = in.ctime = in.btime = now;
            in.atime_ns = in.mtime_ns = in.ctime_ns = in.btime_ns = ns;
            in.generation = 1;
            lfs_dir_init(&in, dirs[i]); // root's ".." is itself; the orphan directory is not linked anywhere
            in.csum = lfs_inode_csum(&sb, dirs[i], &in);
            memcpy(bm + (dirs[i] - 1) * LFS_INODE_SIZE, &in, sizeof(in));
        }
        r = dev_write(dev, l0.inode_table, 1, bm);
    }
    // superblocks: primary (preserving the boot area) and backup
    if (r == 0) {
        sb.free_blocks = total_free_blocks;
        sb.free_inodes = total_free_inodes;
        sb.csum = lfs_super_csum(&sb);
        if ((r = dev->read(dev->ctx, 0, 1, bm)) == 0) {
            memset(bm + LFS_SUPER_OFFSET, 0, LFS_BLOCK_SIZE - LFS_SUPER_OFFSET);
            memcpy(bm + LFS_SUPER_OFFSET, &sb, sizeof(sb));
            r = dev_write(dev, 0, 1, bm);
        }
        if (r == 0) {
            memset(bm, 0, LFS_BLOCK_SIZE);
            memcpy(bm + LFS_SUPER_OFFSET, &sb, sizeof(sb));
            r = dev_write(dev, sb.block_count - 1, 1, bm);
        }
    }
    if (r == 0 && dev->flush)
        r = dev->flush(dev->ctx);
out:
    free(fs);
    free(gd);
    free(buf);
    free(bm);
    free(im);
    return r;
}

/* ---------------- mount ---------------- */

bool lfs_super_ok(const lfs_super *sb, uint64_t dev_blocks)
{
    if (memcmp(sb->magic, LFS_MAGIC, 8) || sb->block_size != LFS_BLOCK_SIZE || sb->csum != lfs_super_csum(sb))
        return false;
    if (sb->blocks_per_group != LFS_BLOCKS_PER_GROUP || sb->inodes_per_group == 0 ||
        sb->inodes_per_group % LFS_INODES_PER_BLOCK || sb->inodes_per_group > LFS_BLOCKS_PER_GROUP)
        return false;
    if (sb->block_count < LFS_MIN_BLOCKS || sb->block_count > dev_blocks)
        return false;
    uint64_t groups = (sb->block_count + LFS_BLOCKS_PER_GROUP - 1) / LFS_BLOCKS_PER_GROUP;
    if (sb->group_count != groups || sb->inode_count != groups * sb->inodes_per_group)
        return false;
    if (sb->gdt_blocks != (groups + LFS_GD_PER_BLOCK - 1) / LFS_GD_PER_BLOCK)
        return false;
    lfs_layout l0 = lfs_group_layout(sb, 0);
    if (sb->journal_start != l0.inode_table + l0.inode_table_blocks || sb->journal_blocks < 64 ||
        l0.data_start >= l0.start + l0.blocks)
        return false;
    lfs_layout ll = lfs_group_layout(sb, sb->group_count - 1);
    if (ll.data_start + 1 >= ll.start + ll.blocks)
        return false;
    if (sb->root_ino != LFS_ROOT_INO || sb->orphan_ino != LFS_ORPHAN_INO)
        return false;
    return true;
}

/* Read the primary superblock, falling back to the backup in the device's last block. */
int lfs_read_super(const lfs_bdev *dev, lfs_super *sb, bool *used_backup)
{
    uint8_t *b = malloc(LFS_BLOCK_SIZE);
    if (!b)
        return -ENOMEM;
    *used_backup = false;
    int r = dev->read(dev->ctx, 0, 1, b);
    if (r == 0) {
        memcpy(sb, b + LFS_SUPER_OFFSET, sizeof(*sb));
        if (!memcmp(sb->magic, LFS_MAGIC, 8) && sb->version_major != LFS_VERSION_MAJOR) {
            free(b);
            return -ENOTSUP;
        }
        if (!lfs_super_ok(sb, dev->blocks)) {
            r = dev->read(dev->ctx, dev->blocks - 1, 1, b);
            memcpy(sb, b + LFS_SUPER_OFFSET, sizeof(*sb));
            if (r == 0 && lfs_super_ok(sb, dev->blocks) && sb->block_count == dev->blocks)
                *used_backup = true;
            else
                r = memcmp(sb->magic, LFS_MAGIC, 8) ? -EINVAL : -EUCLEAN;
        }
    }
    free(b);
    return r;
}

int lfs_load_gdt(lfs_fs *fs)
{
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
            memcpy(&fs->gd[g], b + k * sizeof(lfs_group_desc), sizeof(lfs_group_desc));
            lfs_layout l = lfs_group_layout(&fs->sb, (uint32_t)g);
            const lfs_group_desc *d = &fs->gd[g];
            if (d->csum != lfs_gd_csum(&fs->sb, (uint32_t)g, d) || d->block_bitmap != l.block_bitmap ||
                d->inode_bitmap != l.inode_bitmap || d->inode_table != l.inode_table ||
                d->free_blocks > l.blocks || d->free_inodes > fs->sb.inodes_per_group) {
                r = -EUCLEAN;
                break;
            }
        }
    }
    free(b);
    return r;
}

lfs_fs *lfs_fs_alloc(const lfs_bdev *dev, const lfs_super *sb)
{
    lfs_fs *fs = calloc(1, sizeof(*fs));
    if (!fs)
        return NULL;
    fs->dev = *dev;
    fs->sb = *sb;
    fs->gd = calloc(sb->group_count, sizeof(lfs_group_desc));
    fs->gd_dirty = calloc(sb->group_count, 1);
    fs->committed = calloc(sb->group_count, sizeof(uint8_t *));
    if (!fs->gd || !fs->gd_dirty || !fs->committed) {
        free(fs->gd);
        free(fs->gd_dirty);
        free(fs->committed);
        free(fs);
        return NULL;
    }
    uint32_t j = sb->journal_blocks;
    fs->max_tx = j - 2 - (j - 2 + LFS_JDESC_MAX) / (LFS_JDESC_MAX + 1) - 1;
    return fs;
}

void lfs_fs_free(lfs_fs *fs)
{
    lfs_cache_destroy(fs);
    lfs_committed_reset(fs);
    free(fs->committed);
    free(fs->gd);
    free(fs->gd_dirty);
    free(fs->open);
    free(fs);
}

/* Would replay apply anything? (read-only check) */
int lfs_needs_replay(lfs_fs *fs, bool *need)
{
    *need = false;
    uint8_t *b = malloc(LFS_BLOCK_SIZE);
    if (!b)
        return -ENOMEM;
    int r = fs->dev.read(fs->dev.ctx, fs->sb.journal_start, 1, b);
    lfs_journal_super js;
    memcpy(&js, b, sizeof(js));
    if (r == 0 && (js.magic != LFS_JSB_MAGIC || !lfs_block_csum_ok(fs, fs->sb.journal_start, b) || js.tail < 1 ||
                   js.tail >= fs->sb.journal_blocks))
        r = -EUCLEAN;
    if (r == 0 && (r = fs->dev.read(fs->dev.ctx, fs->sb.journal_start + js.tail, 1, b)) == 0) {
        uint32_t magic;
        uint64_t seq;
        memcpy(&magic, b, 4);
        memcpy(&seq, b + 8, 8);
        *need = magic == LFS_JDESC_MAGIC && seq == js.tail_seq &&
                lfs_block_csum_ok(fs, fs->sb.journal_start + js.tail, b);
        fs->jseq = js.tail_seq;
    }
    free(b);
    return r;
}

int lfs_mount(const lfs_bdev *dev, unsigned flags, lfs_fs **out, lfs_mount_info *info)
{
    lfs_mount_info mi = { 0 };
    *out = NULL;
    if (!dev || !dev->read || !dev->write || dev->blocks < LFS_MIN_BLOCKS)
        return -EINVAL;
    lfs_super sb;
    bool backup;
    int r = lfs_read_super(dev, &sb, &backup);
    if (r < 0)
        return r;
    if (sb.feature_incompat & ~LFS_INCOMPAT_SUPPORTED)
        return -ENOTSUP;
    bool rdonly = flags & LFS_MOUNT_RDONLY;
    if ((sb.feature_ro_compat & ~LFS_RO_COMPAT_SUPPORTED) && !rdonly)
        return -EROFS;
    lfs_fs *fs = lfs_fs_alloc(dev, &sb);
    if (!fs)
        return -ENOMEM;
    fs->rdonly = rdonly;
    mi.was_unclean = !(sb.state & LFS_STATE_CLEAN);
    if (rdonly) {
        bool need;
        if ((r = lfs_needs_replay(fs, &need)) < 0)
            goto fail;
        if (need) {
            r = -EROFS; // committed transactions are waiting: mount read-write (or run fsck) to recover
            goto fail;
        }
    } else {
        if ((r = lfs_journal_replay(fs, &mi.replayed_tx)) < 0)
            goto fail;
        mi.replayed = mi.replayed_tx > 0;
        if (mi.replayed) { // the journal may have rewritten the superblock and descriptors
            lfs_super nsb;
            bool b2;
            uint64_t jseq = fs->jseq;
            if ((r = lfs_read_super(dev, &nsb, &b2)) < 0)
                goto fail;
            lfs_fs_free(fs);
            if (!(fs = lfs_fs_alloc(dev, &nsb))) {
                r = -ENOMEM;
                goto fail;
            }
            fs->jseq = jseq;
        }
    }
    if ((r = lfs_load_gdt(fs)) < 0)
        goto fail;
    for (uint32_t g = 0; g < fs->sb.group_count; g++)
        fs->free_total += fs->gd[g].free_blocks;
    fs->reserve = fs->sb.block_count / 1024;
    if (fs->reserve < 32)
        fs->reserve = 32;
    if (fs->reserve > 8192)
        fs->reserve = 8192;
    fs->data_mode = fs->sb.default_data_mode;
    if (flags & LFS_MOUNT_DATA_JOURNAL)
        fs->data_mode = LFS_DATA_JOURNAL;
    if (flags & LFS_MOUNT_DATA_ORDERED)
        fs->data_mode = LFS_DATA_ORDERED;
    lfs_inode root;
    if ((r = lfs_iget(fs, LFS_ROOT_INO, &root)) < 0 || !IS_DIR(root.mode)) {
        r = r < 0 ? r : -EUCLEAN;
        goto fail;
    }
    if (backup || (fs->sb.state & LFS_STATE_ERRORS))
        fs->errors = true;
    if (!rdonly) {
        int64_t now;
        uint32_t ns;
        lfs_now(fs, &now, &ns);
        fs->sb.state &= ~LFS_STATE_CLEAN;
        if (backup)
            fs->sb.state |= LFS_STATE_ERRORS;
        fs->sb.mount_count++;
        fs->sb.mount_time = now;
        fs->sb_dirty = true;
        if ((r = lfs_commit(fs)) < 0)
            goto fail;
        fs->privileged++;
        if (!(flags & LFS_MOUNT_NO_ORPHANS) && (r = lfs_orphans_process(fs, &mi.orphans)) < 0) {
            fs->privileged--;
            goto fail;
        }
        fs->privileged--;
    }
    *out = fs;
    if (info)
        *info = mi;
    return 0;
fail:
    if (fs)
        lfs_fs_free(fs);
    return r;
}

int lfs_write_backup_super(lfs_fs *fs)
{
    uint8_t *b = calloc(1, LFS_BLOCK_SIZE);
    if (!b)
        return -ENOMEM;
    lfs_super sb = fs->sb;
    sb.csum = lfs_super_csum(&sb);
    memcpy(b + LFS_SUPER_OFFSET, &sb, sizeof(sb));
    int r = fs->dev.write(fs->dev.ctx, fs->sb.block_count - 1, 1, b);
    free(b);
    return r;
}

int lfs_unmount(lfs_fs *fs)
{
    if (!fs)
        return 0;
    int r = 0;
    if (!fs->rdonly) {
        r = lfs_commit(fs);
        if (r == 0) {
            int64_t now;
            uint32_t ns;
            lfs_now(fs, &now, &ns);
            fs->sb.write_time = now;
            if (!fs->errors)
                fs->sb.state |= LFS_STATE_CLEAN;
            fs->sb_dirty = true;
            r = lfs_commit(fs);
        }
        if (r == 0)
            r = lfs_write_backup_super(fs);
        if (r == 0 && fs->dev.flush)
            r = fs->dev.flush(fs->dev.ctx);
    }
    lfs_fs_free(fs);
    return r;
}

int lfs_sync(lfs_fs *fs) { return lfs_commit(fs); }

const lfs_super *lfs_superblock(const lfs_fs *fs) { return &fs->sb; }

int lfs_stat_fs(lfs_fs *fs, lfs_statfs *st)
{
    uint64_t fi = 0;
    for (uint32_t g = 0; g < fs->sb.group_count; g++)
        fi += fs->gd[g].free_inodes;
    st->blocks = fs->sb.block_count;
    st->free_blocks = fs->free_total > fs->reserve ? fs->free_total - fs->reserve : 0; // what writers can use
    st->inodes = fs->sb.inode_count;
    st->free_inodes = fi;
    st->block_size = LFS_BLOCK_SIZE;
    st->name_max = LFS_NAME_MAX;
    return 0;
}

int lfs_set_label(lfs_fs *fs, const char *label)
{
    if (fs->rdonly)
        return -EROFS;
    if (strlen(label) >= sizeof(fs->sb.label))
        return -ENAMETOOLONG;
    memset(fs->sb.label, 0, sizeof(fs->sb.label));
    memcpy(fs->sb.label, label, strlen(label));
    fs->sb_dirty = true;
    return lfs_commit(fs);
}

int lfs_set_default_data_mode(lfs_fs *fs, uint32_t mode)
{
    if (fs->rdonly)
        return -EROFS;
    if (mode != LFS_DATA_ORDERED && mode != LFS_DATA_JOURNAL)
        return -EINVAL;
    fs->sb.default_data_mode = mode;
    fs->sb_dirty = true;
    return lfs_commit(fs);
}
