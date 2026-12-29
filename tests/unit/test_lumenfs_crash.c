// SPDX-License-Identifier: MIT
// LumenFS crash consistency (PLAN.md §5.8): record every block write and flush of a random workload, then rebuild the
// device at thousands of random cut points — everything before the last flush applied, a random subset of the writes
// after it (a device may persist unflushed writes in any order) — and require that:
//   * the image mounts (journal replay + orphan processing) and every file can be read,
//   * fsck then finds no errors,
//   * every file that was fsync'ed before the last flush is present with exactly its content,
//   * a second crash during recovery is also survivable.
// LUMENFS_CRASH_ITERS sets the number of cut points per data mode (default 1500).
#define _GNU_SOURCE
#include "lumenfs/memdev.h"
#include "unit/check.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define BLOCKS 1024u /* 4 MiB: the smallest volume, so the journal (256 blocks) wraps often */

static uint32_t rng;
static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

typedef struct seal {
    char name[16];
    uint32_t size, seed;
    size_t flush_idx; /* the log index of the flush that made it durable */
} seal;

static seal seals[2048];
static int nseals;

static void fill(uint8_t *buf, uint32_t size, uint32_t seed)
{
    uint32_t s = seed * 2654435761u + 1;
    for (uint32_t i = 0; i < size; i++) {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        buf[i] = (uint8_t)s;
    }
}

static size_t last_flush(const memdev *d)
{
    for (size_t i = d->nops; i-- > 0;)
        if (d->ops[i].block == UINT64_MAX)
            return i;
    return 0;
}

/* ---------------- workload ---------------- */

static void print_line(void *ctx, const char *line)
{
    (void)ctx;
    fprintf(stderr, "      fsck: %s\n", line);
}

static void dump_node(memdev *d, uint64_t blk, int level, int indent)
{
    const uint8_t *n = d->mem + blk * LFS_BLOCK_SIZE;
    const lfs_dir_node *h = (const lfs_dir_node *)n;
    fprintf(stderr, "%*snode %llu level %u count %u used %u prev %llu next %llu\n", indent, "", (unsigned long long)blk,
            h->level, h->count, h->used, (unsigned long long)h->prev, (unsigned long long)h->next);
    if (h->level == 0) {
        uint32_t off = 0;
        for (int i = 0; i < h->count; i++) {
            const uint8_t *e = n + 32 + off;
            uint64_t hash, ino;
            memcpy(&hash, e, 8);
            memcpy(&ino, e + 8, 8);
            fprintf(stderr, "%*s  %016llx %.*s -> %llu\n", indent, "", (unsigned long long)hash, e[17], e + 18,
                    (unsigned long long)ino);
            off += 18 + e[17];
        }
        return;
    }
    for (int i = 0; i < h->count; i++) {
        uint64_t key, child;
        memcpy(&key, n + 32 + 16 * i, 8);
        memcpy(&child, n + 32 + 16 * i + 8, 8);
        fprintf(stderr, "%*s  key %016llx\n", indent, "", (unsigned long long)key);
        dump_node(d, child, level - 1, indent + 4);
    }
}

static int verify_seals(lfs_fs *fs)
{
    uint64_t sealed, ino;
    static uint8_t want[60000], got[60000];
    if (lfs_lookup(fs, LFS_ROOT_INO, "sealed", &sealed) != 0)
        return -1;
    for (int i = 0; i < nseals; i++) {
        if (lfs_lookup(fs, sealed, seals[i].name, &ino) != 0)
            return i;
        fill(want, seals[i].size, seals[i].seed);
        long long n = lfs_read(fs, ino, 0, got, sizeof(got));
        if (n != seals[i].size || memcmp(want, got, seals[i].size))
            return i;
    }
    return -1;
}

static void workload(lfs_fs *fs, memdev *d, int steps)
{
    bool debug = getenv("LUMENFS_CRASH_DEBUG") != NULL;
    static uint8_t buf[300000];
    uint64_t sealed, work;
    CHECK_EQ(lfs_mkdir(fs, LFS_ROOT_INO, "sealed", 0755, 0, 0, &sealed), 0);
    CHECK_EQ(lfs_mkdir(fs, LFS_ROOT_INO, "work", 0755, 0, 0, &work), 0);
    uint64_t sub = work;
    char a[32], b[32];
    for (int step = 0; step < steps; step++) {
        uint32_t op = rnd() % 16;
        snprintf(a, sizeof(a), "f%u", rnd() % 24);
        snprintf(b, sizeof(b), "f%u", rnd() % 24);
        uint64_t ino;
        switch (op) {
        case 0: case 1: { // a sealed file: written once, fsync'ed, never touched again
            if (nseals >= 2048)
                break;
            seal *s = &seals[nseals];
            snprintf(s->name, sizeof(s->name), "s%d", nseals);
            s->size = rnd() % 3 == 0 ? rnd() % 100 : rnd() % 60000;
            s->seed = rnd();
            if (lfs_create(fs, sealed, s->name, S_IFREG | 0644, 0, 0, 0, &ino) != 0)
                break;
            fill(buf, s->size, s->seed);
            if (lfs_write(fs, ino, 0, buf, s->size) != (long long)s->size)
                break; // ENOSPC: not sealed
            CHECK_EQ(lfs_fsync(fs, ino, false), 0);
            s->flush_idx = last_flush(d);
            nseals++;
            break;
        }
        case 2: case 3: case 4: { // create or overwrite part of a work file
            bool created = false;
            if (lfs_lookup(fs, sub, a, &ino) != 0) {
                if (lfs_create(fs, sub, a, S_IFREG | 0644, 0, 0, 0, &ino) != 0)
                    break;
                created = true;
            }
            uint64_t chk;
            if (debug && created && lfs_lookup(fs, sub, a, &chk) != 0)
                fprintf(stderr, "step %d: lookup fails right after create\n", step);
            uint32_t len = rnd() % 4 == 0 ? rnd() % sizeof(buf) : rnd() % 20000;
            fill(buf, len, rnd());
            uint64_t woff = rnd() % 100000;
            if (debug && step == 429)
                fprintf(stderr, "step 429: sub=%llu a=%s ino=%llu created=%d len=%u off=%llu\n", (unsigned long long)sub,
                        a, (unsigned long long)ino, created, len, (unsigned long long)woff);
            long long wr = lfs_write(fs, ino, woff, buf, len);
            if (debug && step == 429) {
                uint64_t c2;
                fprintf(stderr, "step 429: write ret %lld, lookup now %d\n", wr, lfs_lookup(fs, sub, a, &c2));
            }
            if (debug && created && lfs_lookup(fs, sub, a, &chk) != 0)
                fprintf(stderr, "step %d: lookup fails after write (off %llu len %u ret %lld)\n", step,
                        (unsigned long long)woff, len, wr);
            break;
        }
        case 5:
            if (lfs_lookup(fs, sub, a, &ino) == 0)
                lfs_truncate(fs, ino, rnd() % 50000);
            break;
        case 6:
            lfs_unlink(fs, sub, a);
            break;
        case 7: // rename within or across directories, sometimes over an existing file
            lfs_rename(fs, sub, a, rnd() % 2 ? sub : work, b, rnd() % 5 == 0 ? LFS_RENAME_EXCHANGE : 0);
            break;
        case 8: { // directories come and go
            uint64_t nd;
            if (lfs_mkdir(fs, work, a, 0755, 0, 0, &nd) == 0 && rnd() % 2)
                sub = nd;
            else if (lfs_rmdir(fs, work, a) == 0 && sub != work) {
                uint64_t chk;
                if (lfs_lookup(fs, work, a, &chk) != 0)
                    sub = work; // a removed directory cannot hold files
            }
            lfs_stat st;
            if (lfs_getattr(fs, sub, &st) != 0 || st.links == 0)
                sub = work;
            break;
        }
        case 9:
            if (lfs_lookup(fs, sub, a, &ino) == 0)
                lfs_link(fs, ino, sub, b);
            break;
        case 10:
            lfs_symlink(fs, sub, a, rnd() % 2 ? "/short/target" : "/a/very/long/target/that/does/not/fit/inline/in/the/inode/and/needs/its/own/block/xxxxxxxxxxxxxxxxxxxxxxxxx", 0, 0, NULL);
            break;
        case 11:
            if (lfs_lookup(fs, sub, a, &ino) == 0) {
                char v[600];
                memset(v, (int)rnd(), sizeof(v));
                lfs_setxattr(fs, ino, rnd() % 2 ? "user.small" : "user.big", v, rnd() % 2 ? 4 : sizeof(v), 0);
            }
            break;
        case 12:
            if (lfs_lookup(fs, sub, a, &ino) == 0)
                lfs_fallocate(fs, ino, rnd() % 2 ? LFS_FALLOC_KEEP_SIZE : LFS_FALLOC_KEEP_SIZE | LFS_FALLOC_PUNCH_HOLE,
                              rnd() % 60000, 1 + rnd() % 40000);
            break;
        case 13: // unlinked while open: an orphan, released later (or never, before the crash)
            if (lfs_lookup(fs, sub, a, &ino) == 0 && lfs_open(fs, ino) == 0) {
                lfs_unlink(fs, sub, a);
                if (rnd() % 3)
                    lfs_release(fs, ino);
            }
            break;
        case 14:
            lfs_sync(fs);
            break;
        default:
            if (lfs_lookup(fs, sub, a, &ino) == 0) {
                fill(buf, 3000, rnd());
                lfs_append(fs, ino, buf, 3000);
            }
            break;
        }
        if (debug) {
            uint64_t pre_i;
            int pre = lfs_lookup(fs, sub, a, &pre_i);
            int sr = lfs_sync(fs);
            uint64_t post_i;
            int post = lfs_lookup(fs, sub, a, &post_i);
            if (pre != post || sr)
                fprintf(stderr, "step %d: lookup %d -> %d across sync (sync %d)\n", step, pre, post, sr);
            bool saved = d->log;
            d->log = false;
            lfs_bdev db = md_bdev(d);
            lfs_fsck_report rep;
            lfs_fsck(&db, 0, NULL, NULL, &rep);
            d->log = saved;
            if (rep.errors) {
                fprintf(stderr, "step %d op %u (a=%s b=%s): fsck finds %u errors (lookup pre %d post %d)\n", step, op, a, b, rep.errors, pre, post);
                uint64_t li;
                int lr = lfs_lookup(fs, sub, a, &li);
                lfs_stat sst;
                lfs_getattr(fs, sub, &sst);
                fprintf(stderr, "  sub=%llu links=%u lookup(%s)=%d ino=%llu\n", (unsigned long long)sub, sst.links, a, lr,
                        (unsigned long long)li);
                uint64_t par;
                lfs_lookup(fs, sub, "..", &par);
                fprintf(stderr, "  parent of sub: %llu (work=%llu)\n", (unsigned long long)par, (unsigned long long)work);
                {
                    lfs_super sb;
                    memcpy(&sb, d->mem + LFS_SUPER_OFFSET, sizeof(sb));
                    lfs_layout l = lfs_group_layout(&sb, 0);
                    lfs_inode di;
                    memcpy(&di, d->mem + l.inode_table * LFS_BLOCK_SIZE + (sub - 1) * LFS_INODE_SIZE, sizeof(di));
                    const lfs_dir_root *dr = (const lfs_dir_root *)di.data;
                    fprintf(stderr, "  dir root %llu depth %u entries %llu; hash(f21)=%016llx\n",
                            (unsigned long long)dr->root, dr->depth, (unsigned long long)dr->entries,
                            (unsigned long long)lfs_name_hash(sb.hash_seed, a, strlen(a)));
                    if (dr->root)
                        dump_node(d, dr->root, (int)dr->depth, 2);
                }
                lfs_fsck(&db, 0, print_line, NULL, &rep);
                exit(1);
            }
            int bad = verify_seals(fs);
            if (bad >= 0) {
                fprintf(stderr, "step %d op %u (a=%s b=%s): seal %s broken\n", step, op, a, b, seals[bad].name);
                exit(1);
            }
        }
    }
}

/* ---------------- verification ---------------- */

typedef struct walkctx {
    lfs_fs *fs;
    int depth;
    bool ok;
} walkctx;

static int walk_cb(void *ctx, const char *name, size_t len, uint64_t ino, unsigned type, uint64_t next);

static void walk_dir(walkctx *w, uint64_t dir)
{
    if (w->depth++ > 16)
        return;
    lfs_readdir(w->fs, dir, 2, walk_cb, w);
    w->depth--;
}

static int walk_cb(void *ctx, const char *name, size_t len, uint64_t ino, unsigned type, uint64_t next)
{
    (void)name;
    (void)len;
    (void)next;
    walkctx *w = ctx;
    static uint8_t buf[1 << 16];
    lfs_stat st;
    if (lfs_getattr(w->fs, ino, &st) != 0) {
        w->ok = false;
        return 0;
    }
    if (type == LFS_DT_DIR)
        walk_dir(w, ino);
    else if (type == LFS_DT_REG) {
        for (uint64_t off = 0; off < st.size; off += sizeof(buf))
            if (lfs_read(w->fs, ino, off, buf, sizeof(buf)) < 0) {
                w->ok = false;
                break;
            }
        char xl[256];
        lfs_listxattr(w->fs, ino, xl, sizeof(xl));
    } else if (type == LFS_DT_LNK) {
        char t[4096];
        if (lfs_readlink(w->fs, ino, t, sizeof(t)) < 0)
            w->ok = false;
    }
    return 0;
}

static unsigned fsck_errors(memdev *img)
{
    lfs_bdev b = md_bdev(img);
    lfs_fsck_report rep;
    int r = lfs_fsck(&b, 0, NULL, NULL, &rep);
    if (r < 0)
        return 1000;
    return rep.errors;
}


static void dump_fsck(memdev *img)
{
    static int dumps;
    if (dumps++ >= 3)
        return;
    lfs_bdev b = md_bdev(img);
    lfs_fsck_report rep;
    lfs_fsck(&b, 0, print_line, NULL, &rep);
}

static bool check_image(memdev *img, size_t durable_flush, int iter)
{
    lfs_bdev b = md_bdev(img);
    lfs_fs *fs;
    lfs_mount_info mi;
    int r = lfs_mount(&b, 0, &fs, &mi);
    if (r != 0) {
        CHECK_MSG(false, "cut %d: mount failed: %s", iter, lfs_strerror(r));
        return false;
    }
    walkctx w = { fs, 0, true };
    walk_dir(&w, LFS_ROOT_INO);
    CHECK_MSG(w.ok, "cut %d: unreadable file after recovery", iter);
    // durability: every seal made durable before the image's last flush
    uint64_t sealed;
    static uint8_t want[60000], got[60000];
    bool have_dir = lfs_lookup(fs, LFS_ROOT_INO, "sealed", &sealed) == 0;
    for (int i = 0; i < nseals; i++) {
        if (seals[i].flush_idx > durable_flush)
            continue;
        uint64_t ino;
        CHECK_MSG(have_dir && lfs_lookup(fs, sealed, seals[i].name, &ino) == 0, "cut %d: fsync'ed %s is missing", iter,
                  seals[i].name);
        if (!have_dir || lfs_lookup(fs, sealed, seals[i].name, &ino) != 0)
            continue;
        fill(want, seals[i].size, seals[i].seed);
        long long n = lfs_read(fs, ino, 0, got, sizeof(got));
        CHECK_MSG(n == seals[i].size && !memcmp(want, got, seals[i].size), "cut %d: fsync'ed %s has wrong content",
                  iter, seals[i].name);
    }
    CHECK_EQ(lfs_unmount(fs), 0);
    unsigned e = fsck_errors(img);
    CHECK_MSG(e == 0, "cut %d: fsck found %u errors after recovery", iter, e);
    if (e)
        dump_fsck(img);
    return e == 0;
}

static void crash_run(uint32_t data_mode, uint32_t seed, int iters)
{
    rng = seed;
    nseals = 0;
    memdev *d = md_new(BLOCKS);
    lfs_bdev b = md_bdev(d);
    lfs_mkfs_opts o = md_mkfs_opts();
    o.data_mode = data_mode;
    CHECK_EQ(lfs_mkfs(&b, &o), 0);
    uint8_t *base = malloc((size_t)BLOCKS * LFS_BLOCK_SIZE);
    memcpy(base, d->mem, (size_t)BLOCKS * LFS_BLOCK_SIZE);
    d->log = true;
    lfs_fs *fs;
    CHECK_EQ(lfs_mount(&b, 0, &fs, NULL), 0);
    workload(fs, d, 1200);
    { // sanity before any crash: the live volume has every sealed file intact
        uint64_t sealed, ino;
        static uint8_t want[60000], got[60000];
        CHECK_EQ(lfs_lookup(fs, LFS_ROOT_INO, "sealed", &sealed), 0);
        for (int i = 0; i < nseals; i++) {
            CHECK_EQ(lfs_lookup(fs, sealed, seals[i].name, &ino), 0);
            fill(want, seals[i].size, seals[i].seed);
            long long n = lfs_read(fs, ino, 0, got, sizeof(got));
            CHECK_MSG(n == seals[i].size && !memcmp(want, got, seals[i].size), "live: %s (%u bytes, ino %llu) differs",
                      seals[i].name, seals[i].size, (unsigned long long)ino);
        }
    }
    // crash without unmounting: whatever is in the log is all the device ever saw
    d->log = false;
    d->fail_after = -1; // tear down the in-memory state without letting anything more reach the device
    lfs_unmount(fs);
    d->fail_after = 0;
    size_t nops = d->nops;
    // flush positions
    size_t *flushes = malloc(sizeof(size_t) * (nops + 1));
    size_t nfl = 0;
    for (size_t i = 0; i < nops; i++)
        if (d->ops[i].block == UINT64_MAX)
            flushes[nfl++] = i;
    // cut points, ascending, so the durable prefix can be advanced incrementally
    size_t *cuts = malloc(sizeof(size_t) * (size_t)iters);
    for (int i = 0; i < iters; i++)
        cuts[i] = (size_t)(((uint64_t)rnd() << 16 ^ rnd()) % (nops + 1));
    for (int i = 1; i < iters; i++) { // insertion sort
        size_t x = cuts[i];
        int j = i;
        while (j > 0 && cuts[j - 1] > x) {
            cuts[j] = cuts[j - 1];
            j--;
        }
        cuts[j] = x;
    }
    cuts[iters - 1] = nops; // always include "everything written"
    uint8_t *durable = malloc((size_t)BLOCKS * LFS_BLOCK_SIZE);
    memcpy(durable, base, (size_t)BLOCKS * LFS_BLOCK_SIZE);
    size_t applied = 0; // ops [0, applied) are in `durable`
    memdev *img = md_new(BLOCKS);
    int failures = 0, reorder_cases = 0, recovery_crashes = 0;
    for (int it = 0; it < iters && failures < 3; it++) {
        size_t cut = cuts[it];
        // the last flush before the cut
        size_t lf = 0;
        bool have_lf = false;
        for (size_t k = nfl; k-- > 0;)
            if (flushes[k] < cut) {
                lf = flushes[k];
                have_lf = true;
                break;
            }
        size_t durable_end = have_lf ? lf + 1 : 0;
        for (; applied < durable_end; applied++)
            if (d->ops[applied].block != UINT64_MAX)
                memcpy(durable + d->ops[applied].block * LFS_BLOCK_SIZE, d->ops[applied].data, LFS_BLOCK_SIZE);
        memcpy(img->mem, durable, (size_t)BLOCKS * LFS_BLOCK_SIZE);
        // writes after the last flush: any subset may have reached the media
        bool all = rnd() % 4 == 0;
        for (size_t k = durable_end; k < cut; k++) {
            if (d->ops[k].block == UINT64_MAX)
                continue;
            if (all || rnd() % 2)
                memcpy(img->mem + d->ops[k].block * LFS_BLOCK_SIZE, d->ops[k].data, LFS_BLOCK_SIZE);
            else
                reorder_cases++;
        }
        // sometimes crash again in the middle of recovery
        if (rnd() % 8 == 0) {
            img->fail_after = 1 + (int)(rnd() % 12);
            lfs_bdev ib = md_bdev(img);
            lfs_fs *x;
            if (lfs_mount(&ib, 0, &x, NULL) == 0)
                lfs_unmount(x); // writes fail: this tears down without a clean unmount
            img->fail_after = 0;
            recovery_crashes++;
        }
        if (!check_image(img, have_lf ? lf : 0, it))
            failures++;
    }
    printf("    %s: %zu block writes, %zu flushes, %d cuts, %d skipped unflushed writes, %d crashes during "
           "recovery, %d seals\n",
           data_mode == LFS_DATA_JOURNAL ? "data=journal" : "data=ordered", nops - nfl, nfl, iters, reorder_cases,
           recovery_crashes, nseals);
    md_free(img);
    free(durable);
    free(cuts);
    free(flushes);
    free(base);
    md_free(d);
}

static int iters_from_env(void)
{
    const char *e = getenv("LUMENFS_CRASH_ITERS");
    int n = e ? atoi(e) : 0;
    return n > 0 ? n : 1500;
}

static void crash_ordered(void) { crash_run(LFS_DATA_ORDERED, 0xC0FFEE, iters_from_env()); }
static void crash_journal(void) { crash_run(LFS_DATA_JOURNAL, 0xBADC0DE, iters_from_env()); }
static void crash_ordered_seed2(void) { crash_run(LFS_DATA_ORDERED, 0x5EED2, iters_from_env() / 2); }

int main(void)
{
    RUN(crash_ordered);
    RUN(crash_journal);
    RUN(crash_ordered_seed2);
    return check_report("unit.lumenfs_crash");
}
