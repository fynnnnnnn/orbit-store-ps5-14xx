#define _GNU_SOURCE
#define _DARWIN_C_SOURCE
#include "art_disk.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef ART_DISK_BUDGET
#define ART_DISK_BUDGET (256u * 1024u * 1024u)
#endif
#ifndef ART_DISK_ENTRIES
#define ART_DISK_ENTRIES 2048
#endif
#define IMAGE_LIMIT (12u * 1024u * 1024u)
#define HEADER_SIZE 40
#define ATIME_TOUCH_INTERVAL 86400 /* Skip futimens() unless mtime is > 24 h old. */

enum { SLOT_EMPTY = 0, SLOT_USED = 1, SLOT_TOMBSTONE = 2 };
typedef struct {
    uint8_t state;
    unsigned char hash[32];
    uint64_t bytes;
    time_t mtime;
} IndexSlot;

typedef struct {
    unsigned char hash[32];
    uint64_t bytes;
    time_t mtime;
} Victim;

static int directory = -1;
static unsigned dir_refs;
static bool dir_closing;
static bool trimming;
static unsigned serial;
static IndexSlot *slots;
static size_t slot_cap, slot_count, slot_tombstones;
static unsigned long long disk_bytes;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t drained = PTHREAD_COND_INITIALIZER;

static bool digest(const void *bytes, size_t size, unsigned char out[32]) {
    unsigned n = 0;
    return EVP_Digest(bytes, size, out, &n, EVP_sha256(), NULL) == 1 && n == 32;
}

static void hex_encode(const unsigned char hash[32], char out[65]) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < 32; i++) {
        out[2 * i] = hex[hash[i] >> 4];
        out[2 * i + 1] = hex[hash[i] & 0x0fu];
    }
    out[64] = 0;
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool hex_decode(const char hex[64], unsigned char out[32]) {
    for (size_t i = 0; i < 32; i++) {
        int hi = hex_nibble(hex[2 * i]);
        int lo = hex_nibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (unsigned char)((hi << 4) | lo);
    }
    return true;
}

void art_disk_key(const char *text, char out[65]) {
    unsigned char hash[32];
    out[0] = 0;
    if (!text || !digest(text, strlen(text), hash)) return;
    hex_encode(hash, out);
}

static bool filename_hash(const char *name, unsigned char out[32]) {
    return strlen(name) == 68 && !strcmp(name + 64, ".img") && hex_decode(name, out);
}

static size_t hash_index(const unsigned char hash[32], size_t mask) {
    uint64_t h = 0;
    memcpy(&h, hash, sizeof h);
    return (size_t)(h & (uint64_t)mask);
}

static void index_clear_locked(void) {
    free(slots);
    slots = NULL;
    slot_cap = 0;
    slot_count = 0;
    slot_tombstones = 0;
    disk_bytes = 0;
}

static bool index_grow_locked(size_t min_cap) {
    size_t cap = slot_cap ? slot_cap : 64;
    while (cap < min_cap) cap <<= 1;
    IndexSlot *next = calloc(cap, sizeof *next);
    if (!next) return false;
    size_t mask = cap - 1;
    for (size_t i = 0; i < slot_cap; i++) {
        if (slots[i].state != SLOT_USED) continue;
        size_t pos = hash_index(slots[i].hash, mask);
        while (next[pos].state == SLOT_USED) pos = (pos + 1) & mask;
        next[pos] = slots[i];
    }
    free(slots);
    slots = next;
    slot_cap = cap;
    slot_tombstones = 0;
    return true;
}

static IndexSlot *index_find_locked(const unsigned char hash[32]) {
    if (!slot_cap || !slot_count) return NULL;
    size_t mask = slot_cap - 1;
    size_t pos = hash_index(hash, mask);
    for (size_t probe = 0; probe < slot_cap; probe++) {
        IndexSlot *s = &slots[pos];
        if (s->state == SLOT_EMPTY) return NULL;
        if (s->state == SLOT_USED && !memcmp(s->hash, hash, 32)) return s;
        pos = (pos + 1) & mask;
    }
    return NULL;
}

static void index_put_locked(const unsigned char hash[32], uint64_t bytes, time_t mtime) {
    IndexSlot *existing = index_find_locked(hash);
    if (existing) {
        if (disk_bytes >= existing->bytes) disk_bytes -= existing->bytes;
        else disk_bytes = 0;
        existing->bytes = bytes;
        existing->mtime = mtime;
        disk_bytes += bytes;
        return;
    }
    if (!slot_cap || (slot_count + slot_tombstones + 1) * 10 >= slot_cap * 6) {
        size_t target = slot_count * 2 + 64;
        if (target < slot_cap && slot_tombstones > slot_count) target = slot_cap;
        else if (target <= slot_cap) target = slot_cap * 2;
        if (!index_grow_locked(target)) return;
    }
    size_t mask = slot_cap - 1;
    size_t pos = hash_index(hash, mask);
    while (slots[pos].state == SLOT_USED) pos = (pos + 1) & mask;
    if (slots[pos].state == SLOT_TOMBSTONE && slot_tombstones) slot_tombstones--;
    slots[pos].state = SLOT_USED;
    memcpy(slots[pos].hash, hash, 32);
    slots[pos].bytes = bytes;
    slots[pos].mtime = mtime;
    slot_count++;
    disk_bytes += bytes;
}

static void index_remove_locked(const unsigned char hash[32]) {
    IndexSlot *s = index_find_locked(hash);
    if (!s) return;
    if (disk_bytes >= s->bytes) disk_bytes -= s->bytes;
    else disk_bytes = 0;
    s->state = SLOT_TOMBSTONE;
    if (slot_count) slot_count--;
    slot_tombstones++;
}

static int oldest_victim(const void *a, const void *b) {
    const Victim *x = a, *y = b;
    return (x->mtime > y->mtime) - (x->mtime < y->mtime);
}

static void close_dir_locked(void) {
    dir_closing = true;
    while (dir_refs > 0)
        pthread_cond_wait(&drained, &mutex);
    if (directory >= 0) {
        close(directory);
        directory = -1;
    }
    index_clear_locked();
    trimming = false;
    dir_closing = false;
}

static void release_dir(void) {
    pthread_mutex_lock(&mutex);
    if (dir_refs > 0 && --dir_refs == 0 && dir_closing)
        pthread_cond_broadcast(&drained);
    pthread_mutex_unlock(&mutex);
}

/* Evicts oldest entries using the in-memory index, running unlinkat() without holding mutex. */
static void trim_indexed(int dfd, const unsigned char *keep_hash) {
    Victim *victims = NULL;
    size_t count = 0;

    pthread_mutex_lock(&mutex);
    if (trimming || dir_closing || (slot_count <= ART_DISK_ENTRIES && disk_bytes <= ART_DISK_BUDGET)) {
        pthread_mutex_unlock(&mutex);
        return;
    }
    trimming = true;
    size_t n = slot_count;
    Victim *all = n ? malloc(n * sizeof *all) : NULL;
    if (!all) {
        trimming = false;
        pthread_mutex_unlock(&mutex);
        return;
    }
    size_t filled = 0;
    for (size_t i = 0; i < slot_cap && filled < n; i++) {
        if (slots[i].state != SLOT_USED) continue;
        if (keep_hash && !memcmp(slots[i].hash, keep_hash, 32)) continue;
        memcpy(all[filled].hash, slots[i].hash, 32);
        all[filled].bytes = slots[i].bytes;
        all[filled].mtime = slots[i].mtime;
        filled++;
    }
    if (filled > 1) qsort(all, filled, sizeof *all, oldest_victim);
    size_t cur_count = slot_count;
    unsigned long long cur_bytes = disk_bytes;
    while (count < filled && (cur_count > ART_DISK_ENTRIES || cur_bytes > ART_DISK_BUDGET)) {
        index_remove_locked(all[count].hash);
        if (cur_count) cur_count--;
        if (cur_bytes >= all[count].bytes) cur_bytes -= all[count].bytes;
        else cur_bytes = 0;
        count++;
    }
    victims = all;
    pthread_mutex_unlock(&mutex);

    for (size_t i = 0; i < count; i++) {
        char key[65], name[69];
        hex_encode(victims[i].hash, key);
        snprintf(name, sizeof name, "%s.img", key);
        unlinkat(dfd, name, 0);
    }
    free(victims);

    pthread_mutex_lock(&mutex);
    trimming = false;
    pthread_mutex_unlock(&mutex);
}

void art_disk_open(const char *state_dir) {
    pthread_mutex_lock(&mutex);
    close_dir_locked();
    pthread_mutex_unlock(&mutex);

    int new_dir = -1;
    int root = state_dir && *state_dir ? open(state_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW) : -1;
    if (root >= 0) {
        if (!mkdirat(root, "art", 0700) || errno == EEXIST)
            new_dir = openat(root, "art", O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        close(root);
    }
    if (new_dir < 0) return;

    /* Scan once on startup to remove stale temps/bad files and seed the in-memory index. */
    Victim *rows = NULL;
    size_t count = 0, capacity = 0;
    unsigned long long total_bytes = 0;
    int scan_fd = openat(new_dir, ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    DIR *dir = scan_fd < 0 ? NULL : fdopendir(scan_fd);
    if (!dir && scan_fd >= 0) close(scan_fd);
    if (dir) {
        time_t now = time(NULL);
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            struct stat st;
            size_t length = strlen(entry->d_name);
            if (length > 70 && entry->d_name[0] == '.' &&
                strspn(entry->d_name + 1, "0123456789abcdef") == 64 &&
                entry->d_name[65] == '.' && !strcmp(entry->d_name + length - 4, ".tmp") &&
                !fstatat(new_dir, entry->d_name, &st, AT_SYMLINK_NOFOLLOW) &&
                S_ISREG(st.st_mode) && now - st.st_mtime > 86400) {
                unlinkat(new_dir, entry->d_name, 0);
                continue;
            }
            unsigned char hash[32];
            if (!filename_hash(entry->d_name, hash) ||
                fstatat(new_dir, entry->d_name, &st, AT_SYMLINK_NOFOLLOW) ||
                !S_ISREG(st.st_mode))
                continue;
            if (st.st_size <= HEADER_SIZE || st.st_size > (off_t)(IMAGE_LIMIT + HEADER_SIZE)) {
                unlinkat(new_dir, entry->d_name, 0);
                continue;
            }
            if (count == capacity) {
                size_t next = capacity ? capacity * 2 : 64;
                Victim *grown = realloc(rows, next * sizeof *rows);
                if (!grown) break;
                rows = grown;
                capacity = next;
            }
            memcpy(rows[count].hash, hash, 32);
            rows[count].bytes = (uint64_t)st.st_size;
            rows[count].mtime = st.st_mtime;
            total_bytes += (uint64_t)st.st_size;
            count++;
        }
        closedir(dir);
    }

    size_t start = 0;
    if (count > 1 && (total_bytes > ART_DISK_BUDGET || count > ART_DISK_ENTRIES))
        qsort(rows, count, sizeof *rows, oldest_victim);
    while (start < count && (total_bytes > ART_DISK_BUDGET || count - start > ART_DISK_ENTRIES)) {
        char key[65], name[69];
        hex_encode(rows[start].hash, key);
        snprintf(name, sizeof name, "%s.img", key);
        if (!unlinkat(new_dir, name, 0))
            total_bytes -= rows[start].bytes;
        start++;
    }

    pthread_mutex_lock(&mutex);
    close_dir_locked();
    directory = new_dir;
    if (count > start) {
        size_t need = (count - start) * 2 + 64;
        (void)index_grow_locked(need);
        for (size_t i = start; i < count; i++)
            index_put_locked(rows[i].hash, rows[i].bytes, rows[i].mtime);
    }
    pthread_mutex_unlock(&mutex);
    free(rows);
}

void art_disk_close(void) {
    pthread_mutex_lock(&mutex);
    close_dir_locked();
    pthread_mutex_unlock(&mutex);
}

bool art_disk_has(const char *url) {
    if (!url || !*url) return false;
    unsigned char hash[32];
    if (!digest(url, strlen(url), hash)) return false;
    pthread_mutex_lock(&mutex);
    bool found = directory >= 0 && !dir_closing && index_find_locked(hash) != NULL;
    pthread_mutex_unlock(&mutex);
    return found;
}

static bool io_all(int fd, void *bytes, size_t size, bool writing) {
    unsigned char *p = bytes;
    while (size) {
        ssize_t n = writing ? write(fd, p, size) : read(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n;
        size -= (size_t)n;
    }
    return true;
}

bool art_disk_load(const char *url, unsigned char **data, size_t *size) {
    *data = NULL;
    *size = 0;
    if (!url || !*url) return false;
    unsigned char hash[32];
    if (!digest(url, strlen(url), hash)) return false;

    pthread_mutex_lock(&mutex);
    if (directory < 0 || dir_closing) {
        pthread_mutex_unlock(&mutex);
        return false;
    }
    IndexSlot *slot = index_find_locked(hash);
    if (!slot) {
        pthread_mutex_unlock(&mutex);
        return false;
    }
    int dfd = directory;
    time_t cached_mtime = slot->mtime;
    dir_refs++;
    pthread_mutex_unlock(&mutex);

    char key[65], name[69];
    hex_encode(hash, key);
    snprintf(name, sizeof name, "%s.img", key);

    int fd = openat(dfd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    struct stat st;
    unsigned char header[HEADER_SIZE], *bytes = NULL;
    size_t n = 0;
    bool ok = false;
    time_t now = 0;
    if (fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) &&
        st.st_size > HEADER_SIZE && st.st_size <= (off_t)(IMAGE_LIMIT + HEADER_SIZE)) {
        n = (size_t)st.st_size - HEADER_SIZE;
        bytes = malloc(n);
        /* Verify magic header and exact byte count; skip per-hit SHA-256 over image payload. */
        ok = bytes && io_all(fd, header, sizeof header, false) &&
             !memcmp(header, "ORBITART", 8) && io_all(fd, bytes, n, false);
        if (ok) {
            now = time(NULL);
            if (now - st.st_mtime >= ATIME_TOUCH_INTERVAL || st.st_mtime > now)
                (void)futimens(fd, NULL);
        }
    }
    if (fd >= 0) {
        close(fd);
        if (!ok) unlinkat(dfd, name, 0);
    }

    if (ok) {
        if (now > cached_mtime) {
            pthread_mutex_lock(&mutex);
            IndexSlot *s = index_find_locked(hash);
            if (s && now > s->mtime) s->mtime = now;
            if (dir_refs > 0 && --dir_refs == 0 && dir_closing)
                pthread_cond_broadcast(&drained);
            pthread_mutex_unlock(&mutex);
        } else {
            release_dir();
        }
        *data = bytes;
        *size = n;
        return true;
    }

    free(bytes);
    pthread_mutex_lock(&mutex);
    index_remove_locked(hash);
    if (dir_refs > 0 && --dir_refs == 0 && dir_closing)
        pthread_cond_broadcast(&drained);
    pthread_mutex_unlock(&mutex);
    return false;
}

void art_disk_save(const char *url, const unsigned char *data, size_t size) {
    if (!url || !*url || !data || !size || size > IMAGE_LIMIT ||
        size + HEADER_SIZE > ART_DISK_BUDGET)
        return;
    unsigned char hash[32], header[HEADER_SIZE];
    memcpy(header, "ORBITART", 8);
    if (!digest(url, strlen(url), hash) || !digest(data, size, header + 8)) return;

    pthread_mutex_lock(&mutex);
    if (directory < 0 || dir_closing) {
        pthread_mutex_unlock(&mutex);
        return;
    }
    int dfd = directory;
    unsigned seq = ++serial;
    dir_refs++;
    pthread_mutex_unlock(&mutex);

    char key[65], name[69], temp[100];
    hex_encode(hash, key);
    snprintf(name, sizeof name, "%s.img", key);
    snprintf(temp, sizeof temp, ".%s.%ld.%u.tmp", key, (long)getpid(), seq);

    int fd = openat(dfd, temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    bool saved = false;
    if (fd >= 0) {
        /* Replaceable cache: atomic temp-file rename without blocking fsync(). */
        bool ok = io_all(fd, header, sizeof header, true) &&
                  io_all(fd, (void *)data, size, true);
        if (close(fd)) ok = false;
        if (ok) ok = !renameat(dfd, temp, dfd, name);
        if (!ok) unlinkat(dfd, temp, 0);
        else saved = true;
    }

    if (saved) {
        time_t now = time(NULL);
        pthread_mutex_lock(&mutex);
        index_put_locked(hash, (uint64_t)(size + HEADER_SIZE), now);
        bool need_trim = !trimming && !dir_closing &&
                         (slot_count > ART_DISK_ENTRIES || disk_bytes > ART_DISK_BUDGET);
        pthread_mutex_unlock(&mutex);
        if (need_trim) trim_indexed(dfd, hash);
    }

    release_dir();
}
