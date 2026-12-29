// SPDX-License-Identifier: MIT
// POSIX semantics suite (PLAN.md §5.8): runs against any directory — validated on the host's filesystem, then run
// on LumenFS through lumenfs-fuse (and later the Core and Linux drivers). usage: posix_suite DIR
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

static const char *ROOT;
static int failures, checks;
static char cur[64];

#define CHECK(cond)                                                                                                \
    do {                                                                                                           \
        checks++;                                                                                                  \
        if (!(cond)) {                                                                                             \
            failures++;                                                                                            \
            fprintf(stderr, "  FAIL %s:%d [%s] %s (errno %d %s)\n", __FILE__, __LINE__, cur, #cond, errno,         \
                    strerror(errno));                                                                              \
        }                                                                                                          \
    } while (0)

static char *P(const char *rel)
{
    static char buf[8][4096];
    static int k;
    k = (k + 1) % 8;
    snprintf(buf[k], sizeof(buf[k]), "%s/%s", ROOT, rel);
    return buf[k];
}

static void write_all(int fd, const void *b, size_t n)
{
    CHECK(write(fd, b, n) == (ssize_t)n);
}

static void t_basic(void)
{
    int fd = open(P("basic"), O_CREAT | O_EXCL | O_RDWR, 0640);
    CHECK(fd >= 0);
    CHECK(open(P("basic"), O_CREAT | O_EXCL | O_RDWR, 0640) < 0 && errno == EEXIST);
    write_all(fd, "hello", 5);
    CHECK(pwrite(fd, "J", 1, 10000) == 1);
    char b[16] = { 0 };
    CHECK(pread(fd, b, 5, 0) == 5 && !memcmp(b, "hello", 5));
    CHECK(pread(fd, b, 4, 9998) == 3 && b[0] == 0 && b[1] == 0 && b[2] == 'J');
    struct stat st;
    CHECK(fstat(fd, &st) == 0 && st.st_size == 10001 && (st.st_mode & 0777) == 0640 && S_ISREG(st.st_mode));
    CHECK(ftruncate(fd, 3) == 0 && fstat(fd, &st) == 0 && st.st_size == 3);
    CHECK(ftruncate(fd, 9000) == 0 && pread(fd, b, 4, 2) == 4 && b[0] == 'l' && b[1] == 0);
    CHECK(fsync(fd) == 0 && fdatasync(fd) == 0);
    close(fd);
    CHECK(truncate(P("basic"), 0) == 0 && stat(P("basic"), &st) == 0 && st.st_size == 0);
    CHECK(open(P("nope/x"), O_RDONLY) < 0 && errno == ENOENT);
    CHECK(open(P("basic/x"), O_RDONLY) < 0 && errno == ENOTDIR);
}

static void t_append(void)
{
    int a = open(P("append"), O_CREAT | O_WRONLY | O_APPEND, 0644), b = open(P("append"), O_WRONLY | O_APPEND);
    CHECK(a >= 0 && b >= 0);
    for (int i = 0; i < 100; i++) {
        write_all(a, "A", 1);
        write_all(b, "BB", 2);
    }
    close(a);
    close(b);
    struct stat st;
    CHECK(stat(P("append"), &st) == 0 && st.st_size == 300); // no write overwrote another
    char buf[300];
    int fd = open(P("append"), O_RDONLY);
    CHECK(read(fd, buf, 300) == 300);
    close(fd);
    int na = 0;
    for (int i = 0; i < 300; i++)
        na += buf[i] == 'A';
    CHECK(na == 100 && buf[0] == 'A' && buf[1] == 'B');
}

static void t_sparse(void)
{
    int fd = open(P("sparse"), O_CREAT | O_RDWR, 0644);
    CHECK(fd >= 0);
    CHECK(pwrite(fd, "end", 3, 1LL << 30) == 3);
    struct stat st;
    CHECK(fstat(fd, &st) == 0 && st.st_size == (1LL << 30) + 3 && st.st_blocks <= 64);
    off_t d = lseek(fd, 0, SEEK_DATA), h = lseek(fd, 0, SEEK_HOLE);
    CHECK(d >= (1LL << 30) - 65536 && d <= (1LL << 30)); // block-granular
    CHECK(h == 0);
    char b[4] = { 1, 1, 1, 1 };
    CHECK(pread(fd, b, 4, 12345678) == 4 && !b[0] && !b[3]);
    // punch a hole into real data
    char big[65536];
    memset(big, 'x', sizeof(big));
    CHECK(pwrite(fd, big, sizeof(big), 0) == (ssize_t)sizeof(big));
    CHECK(fstat(fd, &st) == 0);
    blkcnt_t before = st.st_blocks;
    CHECK(fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 8192, 32768) == 0);
    CHECK(fstat(fd, &st) == 0 && st.st_blocks < before && st.st_size == (1LL << 30) + 3);
    CHECK(pread(fd, b, 4, 8192 + 100) == 4 && !b[0]);
    CHECK(pread(fd, b, 4, 8190) == 4 && b[0] == 'x' && b[1] == 'x' && b[2] == 0);
    CHECK(fallocate(fd, 0, 2LL << 30, 1 << 20) == 0 && fstat(fd, &st) == 0 && st.st_size == (2LL << 30) + (1 << 20));
    close(fd);
    unlink(P("sparse"));
}

static void t_links(void)
{
    int fd = open(P("orig"), O_CREAT | O_WRONLY, 0644);
    write_all(fd, "data", 4);
    close(fd);
    CHECK(link(P("orig"), P("hard")) == 0);
    struct stat st;
    CHECK(stat(P("orig"), &st) == 0 && st.st_nlink == 2);
    CHECK(link(P("orig"), P("hard")) < 0 && errno == EEXIST);
    CHECK(unlink(P("orig")) == 0 && stat(P("hard"), &st) == 0 && st.st_nlink == 1 && st.st_size == 4);
    CHECK(mkdir(P("ldir"), 0755) == 0);
    CHECK(link(P("ldir"), P("ldir2")) < 0 && (errno == EPERM || errno == EISDIR));
    CHECK(symlink("hard", P("sym")) == 0);
    char t[64] = { 0 };
    CHECK(readlink(P("sym"), t, sizeof(t)) == 4 && !memcmp(t, "hard", 4));
    CHECK(lstat(P("sym"), &st) == 0 && S_ISLNK(st.st_mode) && stat(P("sym"), &st) == 0 && S_ISREG(st.st_mode));
    char longt[2000];
    memset(longt, 'q', sizeof(longt) - 1);
    longt[sizeof(longt) - 1] = 0;
    CHECK(symlink(longt, P("longsym")) == 0);
    char rb[2100];
    CHECK(readlink(P("longsym"), rb, sizeof(rb)) == 1999 && !memcmp(rb, longt, 1999));
}

static void t_dirs(void)
{
    CHECK(mkdir(P("dd"), 0755) == 0);
    CHECK(mkdir(P("dd"), 0755) < 0 && errno == EEXIST);
    CHECK(mkdir(P("dd/sub"), 0755) == 0 && mkdir(P("dd/sub2"), 0755) == 0);
    struct stat st;
    CHECK(stat(P("dd"), &st) == 0 && st.st_nlink == 4);
    CHECK(rmdir(P("dd")) < 0 && (errno == ENOTEMPTY || errno == EEXIST));
    CHECK(rmdir(P("dd/sub2")) == 0 && stat(P("dd"), &st) == 0 && st.st_nlink == 3);
    CHECK(mkdir(P("many"), 0755) == 0);
    char name[64];
    for (int i = 0; i < 2000; i++) {
        snprintf(name, sizeof(name), "many/entry-%04d", i);
        int fd = open(P(name), O_CREAT | O_WRONLY, 0644);
        CHECK(fd >= 0);
        close(fd);
    }
    DIR *d = opendir(P("many"));
    CHECK(d != NULL);
    static bool seen[2000];
    memset(seen, 0, sizeof(seen));
    int n = 0, dots = 0;
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) {
            dots++;
            continue;
        }
        int i = atoi(e->d_name + 6);
        CHECK(i >= 0 && i < 2000 && !seen[i]);
        if (i >= 0 && i < 2000)
            seen[i] = true;
        n++;
    }
    if (d)
        closedir(d);
    CHECK(n == 2000 && dots == 2);
    for (int i = 0; i < 2000; i++) {
        snprintf(name, sizeof(name), "many/entry-%04d", i);
        CHECK(unlink(P(name)) == 0);
    }
    CHECK(rmdir(P("many")) == 0);
}

static atomic_bool stop;
static atomic_int reader_misses, reader_reads;

static void *reader(void *arg)
{
    const char *path = arg; // not P(): its buffers are not thread-safe
    while (!stop) {
        int fd = open(path, O_RDONLY);
        if (fd < 0)
            reader_misses++;
        else {
            char c;
            if (read(fd, &c, 1) == 1)
                reader_reads++;
            close(fd);
        }
    }
    return NULL;
}

static void t_rename(void)
{
    int fd = open(P("target"), O_CREAT | O_WRONLY, 0644);
    write_all(fd, "0", 1);
    close(fd);
    pthread_t th;
    static char target[4096];
    snprintf(target, sizeof(target), "%s/target", ROOT);
    pthread_create(&th, NULL, reader, target);
    for (int i = 0; i < 300; i++) { // replace "target" atomically, over and over
        fd = open(P("tmp"), O_CREAT | O_TRUNC | O_WRONLY, 0644);
        char c = (char)('a' + i % 26);
        write_all(fd, &c, 1);
        close(fd);
        CHECK(rename(P("tmp"), P("target")) == 0);
    }
    stop = true;
    pthread_join(th, NULL);
    CHECK(reader_misses == 0); // the name never disappeared
    CHECK(reader_reads > 0);
    CHECK(mkdir(P("ra"), 0755) == 0 && mkdir(P("ra/b"), 0755) == 0 && mkdir(P("rc"), 0755) == 0);
    CHECK(rename(P("ra"), P("ra/b/inside")) < 0 && errno == EINVAL);
    fd = open(P("rc/f"), O_CREAT | O_WRONLY, 0644);
    close(fd);
    CHECK(rename(P("ra"), P("rc")) < 0 && (errno == ENOTEMPTY || errno == EEXIST));
    CHECK(rename(P("ra"), P("target")) < 0 && errno == ENOTDIR);
    CHECK(rename(P("target"), P("ra")) < 0 && errno == EISDIR);
    CHECK(renameat2(AT_FDCWD, P("target"), AT_FDCWD, P("rc/f"), RENAME_NOREPLACE) < 0 && errno == EEXIST);
    CHECK(renameat2(AT_FDCWD, P("target"), AT_FDCWD, P("ra"), RENAME_EXCHANGE) == 0);
    struct stat st;
    CHECK(stat(P("target"), &st) == 0 && S_ISDIR(st.st_mode) && stat(P("ra"), &st) == 0 && S_ISREG(st.st_mode));
    CHECK(stat(P("target/b"), &st) == 0);
    CHECK(rename(P("rc/f"), P("rc/f")) == 0);
}

static void t_xattrs(void)
{
    int fd = open(P("x"), O_CREAT | O_WRONLY, 0644);
    close(fd);
    CHECK(setxattr(P("x"), "user.one", "1", 1, 0) == 0);
    CHECK(setxattr(P("x"), "user.one", "2", 1, XATTR_CREATE) < 0 && errno == EEXIST);
    CHECK(setxattr(P("x"), "user.two", "2", 1, XATTR_REPLACE) < 0 && errno == ENODATA);
    char big[1500];
    memset(big, 7, sizeof(big));
    CHECK(setxattr(P("x"), "user.big", big, sizeof(big), 0) == 0);
    char v[2000];
    CHECK(getxattr(P("x"), "user.big", v, sizeof(v)) == (ssize_t)sizeof(big) && !memcmp(v, big, sizeof(big)));
    CHECK(getxattr(P("x"), "user.one", NULL, 0) == 1);
    CHECK(getxattr(P("x"), "user.zero", v, sizeof(v)) < 0 && errno == ENODATA);
    char list[256];
    ssize_t n = listxattr(P("x"), list, sizeof(list));
    CHECK(n >= (ssize_t)(strlen("user.one") + strlen("user.big") + 2));
    CHECK(removexattr(P("x"), "user.one") == 0 && removexattr(P("x"), "user.one") < 0 && errno == ENODATA);
}

static void t_unlink_open(void)
{
    struct statvfs before, during, after;
    statvfs(ROOT, &before);
    int fd = open(P("ghost"), O_CREAT | O_RDWR, 0644);
    static char buf[1 << 20];
    memset(buf, 'g', sizeof(buf));
    for (int i = 0; i < 8; i++)
        write_all(fd, buf, sizeof(buf));
    CHECK(unlink(P("ghost")) == 0);
    struct stat st;
    CHECK(stat(P("ghost"), &st) < 0 && errno == ENOENT);
    CHECK(fstat(fd, &st) == 0 && st.st_size == 8 << 20 && st.st_nlink == 0);
    char c;
    CHECK(pread(fd, &c, 1, 5 << 20) == 1 && c == 'g');
    CHECK(pwrite(fd, "h", 1, 0) == 1);
    statvfs(ROOT, &during);
    close(fd);
    usleep(200000);
    statvfs(ROOT, &after);
    CHECK(after.f_bfree >= during.f_bfree + ((8u << 20) / during.f_frsize) * 9 / 10); // space came back
    (void)before;
}

static void t_attrs(void)
{
    int fd = open(P("attr"), O_CREAT | O_WRONLY, 0600);
    close(fd);
    CHECK(chmod(P("attr"), 0751) == 0);
    struct stat st;
    CHECK(stat(P("attr"), &st) == 0 && (st.st_mode & 07777) == 0751);
    struct timespec ts[2] = { { 1000000000, 123456789 }, { 1100000000, 987654321 } };
    CHECK(utimensat(AT_FDCWD, P("attr"), ts, 0) == 0);
    CHECK(stat(P("attr"), &st) == 0 && st.st_atim.tv_sec == 1000000000 && st.st_mtim.tv_sec == 1100000000 &&
          st.st_mtim.tv_nsec == 987654321);
    time_t now = time(NULL);
    CHECK(utimensat(AT_FDCWD, P("attr"), NULL, 0) == 0 && stat(P("attr"), &st) == 0 &&
          st.st_mtim.tv_sec >= now - 5 && st.st_mtim.tv_sec <= now + 5);
    if (geteuid() == 0) {
        CHECK(chown(P("attr"), 1234, 5678) == 0 && stat(P("attr"), &st) == 0 && st.st_uid == 1234 &&
              st.st_gid == 5678);
        CHECK(mkfifo(P("fifo"), 0600) == 0 && stat(P("fifo"), &st) == 0 && S_ISFIFO(st.st_mode));
    }
    struct statvfs v;
    CHECK(statvfs(ROOT, &v) == 0 && v.f_namemax >= 255 && v.f_blocks > 0);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: posix_suite DIR\n");
        return 2;
    }
    char base[4096];
    snprintf(base, sizeof(base), "%s/posix-suite-%d", argv[1], getpid());
    if (mkdir(base, 0755) < 0) {
        perror(base);
        return 2;
    }
    ROOT = base;
    struct {
        const char *name;
        void (*fn)(void);
    } tests[] = { { "basic", t_basic },   { "append", t_append },   { "sparse", t_sparse },
                  { "links", t_links },   { "dirs", t_dirs },       { "rename", t_rename },
                  { "xattrs", t_xattrs }, { "unlink-open", t_unlink_open }, { "attrs", t_attrs } };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        snprintf(cur, sizeof(cur), "%s", tests[i].name);
        int before = failures;
        tests[i].fn();
        printf("  %-12s %s\n", tests[i].name, failures == before ? "ok" : "FAILED");
    }
    printf("posix_suite: %d checks, %d failures on %s\n", checks, failures, argv[1]);
    return failures ? 1 : 0;
}
