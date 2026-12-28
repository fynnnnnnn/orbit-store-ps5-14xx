#ifndef ORBIT_TEST_POSIX_H
#define ORBIT_TEST_POSIX_H

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>

#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0
#endif
#ifndef AT_SYMLINK_NOFOLLOW
#define AT_SYMLINK_NOFOLLOW 0x100
#endif
#ifndef EOPNOTSUPP
#define EOPNOTSUPP 130
#endif
#ifndef ENOTSUP
#define ENOTSUP EOPNOTSUPP
#endif
#ifndef EFBIG
#define EFBIG 27
#endif
#ifndef ENXIO
#define ENXIO 6
#endif
#endif

#define TEST_DIRFD_BASE 10000
#define TEST_DIRFD_MAX 64

typedef struct {
    bool in_use;
    char path[512];
} TestDirSlot;

static pthread_mutex_t g_test_io_lock = PTHREAD_MUTEX_INITIALIZER;
static TestDirSlot g_test_dirs[TEST_DIRFD_MAX];

typedef struct {
    int fsync_err;
    int fsync_remaining;
    bool fsync_dir_only;
    bool fsync_file_only;
    int fsync_calls;
    int fsync_dir_calls;
    int fsync_file_calls;

    int write_err;
    int write_remaining;

    int close_err;
    int close_remaining;

    bool statvfs_override;
    uint64_t statvfs_free_bytes;
} TestFaults;

static TestFaults g_test_faults;

static inline void test_fault_reset(void) {
    pthread_mutex_lock(&g_test_io_lock);
    memset(&g_test_faults, 0, sizeof g_test_faults);
    pthread_mutex_unlock(&g_test_io_lock);
}

static inline void test_fault_fsync(bool dir_only, bool file_only, int err, int count) {
    pthread_mutex_lock(&g_test_io_lock);
    g_test_faults.fsync_dir_only = dir_only;
    g_test_faults.fsync_file_only = file_only;
    g_test_faults.fsync_err = err;
    g_test_faults.fsync_remaining = count;
    pthread_mutex_unlock(&g_test_io_lock);
}

static inline void test_fault_write(int err, int count) {
    pthread_mutex_lock(&g_test_io_lock);
    g_test_faults.write_err = err;
    g_test_faults.write_remaining = count;
    pthread_mutex_unlock(&g_test_io_lock);
}

static inline void test_fault_close(int err, int count) {
    pthread_mutex_lock(&g_test_io_lock);
    g_test_faults.close_err = err;
    g_test_faults.close_remaining = count;
    pthread_mutex_unlock(&g_test_io_lock);
}

static inline void test_fault_statvfs(bool enabled, uint64_t free_bytes) {
    pthread_mutex_lock(&g_test_io_lock);
    g_test_faults.statvfs_override = enabled;
    g_test_faults.statvfs_free_bytes = free_bytes;
    pthread_mutex_unlock(&g_test_io_lock);
}

static inline bool test_is_dirfd(int fd) {
#ifdef _WIN32
    if (fd < TEST_DIRFD_BASE || fd >= TEST_DIRFD_BASE + TEST_DIRFD_MAX) return false;
    pthread_mutex_lock(&g_test_io_lock);
    bool ok = g_test_dirs[fd - TEST_DIRFD_BASE].in_use;
    pthread_mutex_unlock(&g_test_io_lock);
    return ok;
#else
    struct stat st;
    return fd >= 0 && fstat(fd, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static inline int test_open_dir(const char *path) {
#ifdef _WIN32
    pthread_mutex_lock(&g_test_io_lock);
    for (int i = 0; i < TEST_DIRFD_MAX; i++) {
        if (!g_test_dirs[i].in_use) {
            g_test_dirs[i].in_use = true;
            snprintf(g_test_dirs[i].path, sizeof g_test_dirs[i].path, "%s", path);
            pthread_mutex_unlock(&g_test_io_lock);
            return TEST_DIRFD_BASE + i;
        }
    }
    pthread_mutex_unlock(&g_test_io_lock);
    errno = EMFILE;
    return -1;
#else
    return open(path, O_RDONLY | O_DIRECTORY);
#endif
}

static inline void test_close_dir(int dfd) {
#ifdef _WIN32
    if (dfd < TEST_DIRFD_BASE || dfd >= TEST_DIRFD_BASE + TEST_DIRFD_MAX) return;
    pthread_mutex_lock(&g_test_io_lock);
    g_test_dirs[dfd - TEST_DIRFD_BASE].in_use = false;
    g_test_dirs[dfd - TEST_DIRFD_BASE].path[0] = 0;
    pthread_mutex_unlock(&g_test_io_lock);
#else
    if (dfd >= 0) close(dfd);
#endif
}

#ifdef _WIN32
static inline int test_resolve_dirfd(int dirfd, const char *name, char *out, size_t cap) {
    if (!name || !*name) { errno = EINVAL; return -1; }
    if (dirfd < TEST_DIRFD_BASE || dirfd >= TEST_DIRFD_BASE + TEST_DIRFD_MAX) {
        errno = EBADF;
        return -1;
    }
    pthread_mutex_lock(&g_test_io_lock);
    if (!g_test_dirs[dirfd - TEST_DIRFD_BASE].in_use) {
        pthread_mutex_unlock(&g_test_io_lock);
        errno = EBADF;
        return -1;
    }
    int n = snprintf(out, cap, "%s/%s", g_test_dirs[dirfd - TEST_DIRFD_BASE].path, name);
    pthread_mutex_unlock(&g_test_io_lock);
    if (n <= 0 || (size_t)n >= cap) { errno = ENAMETOOLONG; return -1; }
    return 0;
}

typedef struct test_stat {
    dev_t st_dev;
    ino_t st_ino;
    unsigned short st_mode;
    short st_nlink;
    int64_t st_size;
    int64_t st_blocks;
    time_t st_mtime;
} test_stat_t;

static inline void test_fill_stat(test_stat_t *dst, const struct _stat64 *src) {
    memset(dst, 0, sizeof *dst);
    dst->st_dev = (dev_t)src->st_dev;
    dst->st_ino = (ino_t)src->st_ino;
    dst->st_mode = src->st_mode;
    dst->st_nlink = src->st_nlink ? src->st_nlink : 1;
    dst->st_size = src->st_size;
    dst->st_blocks = (src->st_size + 511) / 512;
    dst->st_mtime = (time_t)src->st_mtime;
}

static inline int test_fstat(int fd, test_stat_t *st) {
    struct _stat64 s64;
    if (_fstat64(fd, &s64) != 0) return -1;
    test_fill_stat(st, &s64);
    return 0;
}

static inline int test_fstatat(int dirfd, const char *name, test_stat_t *st, int flags) {
    (void)flags;
    char full[768];
    if (test_resolve_dirfd(dirfd, name, full, sizeof full) != 0) return -1;
    struct _stat64 s64;
    if (_stat64(full, &s64) != 0) return -1;
    test_fill_stat(st, &s64);
    return 0;
}

static inline int test_openat(int dirfd, const char *name, int flags, ...) {
    int mode = 0600;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    char full[768];
    if (test_resolve_dirfd(dirfd, name, full, sizeof full) != 0) return -1;
    int win_flags = (flags & ~(O_NOFOLLOW | O_DIRECTORY | O_NONBLOCK)) | _O_BINARY;
    int win_mode = (mode & 0200) ? (_S_IREAD | _S_IWRITE) : _S_IREAD;
    return _open(full, win_flags, win_mode);
}

static inline int test_renameat(int olddir, const char *oldname, int newdir, const char *newname) {
    char a[768], b[768];
    if (test_resolve_dirfd(olddir, oldname, a, sizeof a) != 0) return -1;
    if (test_resolve_dirfd(newdir, newname, b, sizeof b) != 0) return -1;
    if (!MoveFileExA(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DWORD e = GetLastError();
        errno = (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) ? ENOENT : EIO;
        return -1;
    }
    return 0;
}

static inline int test_unlinkat(int dirfd, const char *name, int flags) {
    (void)flags;
    char full[768];
    if (test_resolve_dirfd(dirfd, name, full, sizeof full) != 0) return -1;
    return _unlink(full);
}

static inline int test_linkat(int olddir, const char *oldname, int newdir, const char *newname, int flags) {
    (void)flags;
    char a[768], b[768];
    if (test_resolve_dirfd(olddir, oldname, a, sizeof a) != 0) return -1;
    if (test_resolve_dirfd(newdir, newname, b, sizeof b) != 0) return -1;
    if (!CreateHardLinkA(b, a, NULL)) {
        DWORD e = GetLastError();
        if (e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS) errno = EEXIST;
        else errno = EOPNOTSUPP;
        return -1;
    }
    return 0;
}

static inline int64_t test_lseek(int fd, int64_t offset, int whence) {
    return _lseeki64(fd, offset, whence);
}

static inline ssize_t test_pwrite(int fd, const void *buf, size_t count, int64_t offset) {
    pthread_mutex_lock(&g_test_io_lock);
    int err = 0;
    if (g_test_faults.write_remaining > 0) {
        g_test_faults.write_remaining--;
        err = g_test_faults.write_err;
    }
    if (err) {
        pthread_mutex_unlock(&g_test_io_lock);
        errno = err;
        return -1;
    }
    int64_t pos = _lseeki64(fd, offset, SEEK_SET);
    ssize_t w = pos >= 0 ? (ssize_t)_write(fd, buf, (unsigned int)count) : -1;
    pthread_mutex_unlock(&g_test_io_lock);
    return w;
}

static inline int test_fstatvfs(int fd, struct statvfs *fs) {
    (void)fd;
    pthread_mutex_lock(&g_test_io_lock);
    bool ov = g_test_faults.statvfs_override;
    uint64_t fb = g_test_faults.statvfs_free_bytes;
    pthread_mutex_unlock(&g_test_io_lock);
    memset(fs, 0, sizeof *fs);
    fs->f_bsize = 4096;
    fs->f_frsize = 4096;
    uint64_t bytes = ov ? fb : (1024ULL * 1024ULL * 1024ULL);
    fs->f_bavail = bytes / 4096;
    fs->f_bfree = fs->f_bavail;
    fs->f_blocks = (2ULL * 1024ULL * 1024ULL * 1024ULL) / 4096;
    return 0;
}
#else
static inline int test_fstatvfs(int fd, struct statvfs *fs) {
    pthread_mutex_lock(&g_test_io_lock);
    bool ov = g_test_faults.statvfs_override;
    uint64_t fb = g_test_faults.statvfs_free_bytes;
    pthread_mutex_unlock(&g_test_io_lock);
    if (ov) {
        memset(fs, 0, sizeof *fs);
        fs->f_bsize = 4096;
        fs->f_frsize = 4096;
        fs->f_bavail = fb / 4096;
        fs->f_bfree = fs->f_bavail;
        fs->f_blocks = fs->f_bavail + 1024;
        return 0;
    }
    return fstatvfs(fd, fs);
}
#endif

static inline int test_fsync(int fd) {
    bool is_dir = test_is_dirfd(fd);
    pthread_mutex_lock(&g_test_io_lock);
    g_test_faults.fsync_calls++;
    if (is_dir) g_test_faults.fsync_dir_calls++;
    else g_test_faults.fsync_file_calls++;
    bool match = g_test_faults.fsync_remaining > 0 &&
                 (!g_test_faults.fsync_dir_only || is_dir) &&
                 (!g_test_faults.fsync_file_only || !is_dir);
    int err = 0;
    if (match) {
        g_test_faults.fsync_remaining--;
        err = g_test_faults.fsync_err;
    }
    pthread_mutex_unlock(&g_test_io_lock);
    if (err) {
        errno = err;
        return -1;
    }
#ifdef _WIN32
    if (is_dir) return 0;
    return _commit(fd);
#else
    return fsync(fd);
#endif
}

static inline ssize_t test_write(int fd, const void *buf, size_t count) {
    pthread_mutex_lock(&g_test_io_lock);
    int err = 0;
    if (g_test_faults.write_remaining > 0) {
        g_test_faults.write_remaining--;
        err = g_test_faults.write_err;
    }
    pthread_mutex_unlock(&g_test_io_lock);
    if (err) {
        errno = err;
        return -1;
    }
#ifdef _WIN32
    return (ssize_t)_write(fd, buf, (unsigned int)count);
#else
    return write(fd, buf, count);
#endif
}

static inline int test_close(int fd) {
    if (test_is_dirfd(fd)) {
        test_close_dir(fd);
        return 0;
    }
    pthread_mutex_lock(&g_test_io_lock);
    int err = 0;
    if (g_test_faults.close_remaining > 0) {
        g_test_faults.close_remaining--;
        err = g_test_faults.close_err;
    }
    pthread_mutex_unlock(&g_test_io_lock);
#ifdef _WIN32
    int rc = _close(fd);
#else
    int rc = close(fd);
#endif
    if (err) {
        errno = err;
        return -1;
    }
    return rc;
}

static inline int test_make_tempdir(char *out, size_t cap, const char *tag) {
    static unsigned counter = 0;
    counter++;
#ifdef _WIN32
    const char *base = getenv("TEMP");
    if (!base || !*base) base = ".";
    snprintf(out, cap, "%s/orbit_test_%s_%lu_%u", base, tag,
             (unsigned long)GetCurrentProcessId(), counter);
    if (_mkdir(out) != 0 && errno != EEXIST) return -1;
    return 0;
#else
    snprintf(out, cap, "/tmp/orbit_test_%s_%lu_%u", tag, (unsigned long)getpid(), counter);
    if (mkdir(out, 0700) != 0 && errno != EEXIST) return -1;
    return 0;
#endif
}

static inline void test_rmdir_tree(const char *path) {
    DIR *d = opendir(path);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char child[768];
        snprintf(child, sizeof child, "%s/%s", path, e->d_name);
#ifdef _WIN32
        struct _stat64 st;
        if (_stat64(child, &st) == 0 && (st.st_mode & _S_IFDIR))
            test_rmdir_tree(child);
        else
            _unlink(child);
#else
        struct stat st;
        if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode))
            test_rmdir_tree(child);
        else
            unlink(child);
#endif
    }
    closedir(d);
#ifdef _WIN32
    _rmdir(path);
#else
    rmdir(path);
#endif
}

static inline int test_write_file(const char *dir, const char *name, const void *data, size_t len) {
    char full[768];
    snprintf(full, sizeof full, "%s/%s", dir, name);
    FILE *f = fopen(full, "wb");
    if (!f) return -1;
    size_t w = len ? fwrite(data, 1, len, f) : 0;
    int rc = (w == len && fflush(f) == 0) ? 0 : -1;
    if (fclose(f) != 0) rc = -1;
    return rc;
}

static inline char *test_read_file(const char *dir, const char *name, size_t *len_out) {
    char full[768];
    snprintf(full, sizeof full, "%s/%s", dir, name);
    FILE *f = fopen(full, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    if (n < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = calloc((size_t)n + 1, 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = n ? fread(buf, 1, (size_t)n, f) : 0;
    fclose(f);
    if (got != (size_t)n) { free(buf); return NULL; }
    if (len_out) *len_out = (size_t)n;
    return buf;
}

static inline bool test_file_exists(const char *dir, const char *name) {
    char full[768];
    snprintf(full, sizeof full, "%s/%s", dir, name);
    FILE *f = fopen(full, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static inline int test_count_files_prefix(const char *dir, const char *prefix) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int count = 0;
    size_t plen = strlen(prefix);
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strncmp(e->d_name, prefix, plen)) count++;
    }
    closedir(d);
    return count;
}

/* Redirect production C file I/O calls to the fault-injectable shim. */
#ifdef ORBIT_TEST_HOOK_IO
#define fsync test_fsync
#define write test_write
#define close test_close
#define fstatvfs test_fstatvfs
#ifdef _WIN32
#define stat test_stat
#define fstat test_fstat
#define fstatat test_fstatat
#define openat test_openat
#define renameat test_renameat
#define unlinkat test_unlinkat
#define linkat test_linkat
#define lseek test_lseek
#define pwrite test_pwrite
#endif
#endif

#endif
