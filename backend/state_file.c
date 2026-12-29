/* state.json on disk. Kept apart from state.c so a download checkpoint can
 * write it without holding orbit.mutex (issue 185), and so the ordering and
 * crash-safety rules can be tested on their own (tests/state_file_driver.c). */
#ifdef ORBIT_DESKTOP
#define _POSIX_C_SOURCE 200809L
#endif
#include "state_file.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h> /* renameat */
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t save_lock = PTHREAD_MUTEX_INITIALIZER;
/* save_lock: the newest snapshot renamed into state.json, and the newest
 * whose rename a directory fsync has made durable. */
static uint64_t renamed, durable;
static double last_backup_at;
#define STATE_BACKUP_MIN_INTERVAL 30.0

static double monotonic_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

#ifdef ORBIT_TEST
/* ORBIT_TEST_STATE_SAVE_MS: storage that takes this long to save state. */
static void slow_storage(void) {
    const char *value = getenv("ORBIT_TEST_STATE_SAVE_MS");
    long ms = value ? strtol(value, NULL, 10) : 0;
    if (ms <= 0 || ms > 10000) return;
    struct timespec delay = {.tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000L};
    while (nanosleep(&delay, &delay) && errno == EINTR) {}
}
#endif

static int fsync_retry(int fd) {
    int rc;
    do rc = fsync(fd);
    while (rc != 0 && errno == EINTR);
    return rc;
}

static bool valid_state_payload(const char *data, size_t length) {
    if (!data || !length || length > ORBIT_STATE_MAX_BYTES) {
        errno = EFBIG;
        return false;
    }
    size_t start = 0, end = length;
    while (start < end && (data[start] == '\n' || data[start] == '\r' ||
                           data[start] == ' ' || data[start] == '\t'))
        start++;
    while (end > start && (data[end - 1] == '\n' || data[end - 1] == '\r' ||
                           data[end - 1] == ' ' || data[end - 1] == '\t'))
        end--;
    if (end - start < 2 || data[start] != '{' || data[end - 1] != '}') {
        errno = EINVAL;
        return false;
    }
    return true;
}

static int write_temp_and_rename(int directory, const char *tmp_name, const char *target_name,
                                 const char *data, size_t length) {
    int rc = -1;
    int fd = openat(directory, tmp_name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd >= 0) {
        size_t p = 0;
        while (p < length) {
            ssize_t w = write(fd, data + p, length - p);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) break;
            p += (size_t)w;
        }
        if (p == length && fsync_retry(fd) == 0) rc = 0;
        if (close(fd) != 0) rc = -1;
    }
    if (rc == 0)
        rc = renameat(directory, tmp_name, directory, target_name);
    if (rc != 0)
        unlinkat(directory, tmp_name, 0);
    return rc;
}

#ifdef ORBIT_TEST
void state_file_reset_for_test(void) {
    pthread_mutex_lock(&save_lock);
    renamed = durable = 0;
    last_backup_at = 0;
    pthread_mutex_unlock(&save_lock);
}
#endif

int state_file_sync_backup(int directory, const char *data, size_t length) {
    if (!valid_state_payload(data, length))
        return -1;
    pthread_mutex_lock(&save_lock);
    int rc = write_temp_and_rename(directory, "state.bak.tmp", "state.json.bak", data, length);
    if (rc == 0) rc = fsync_retry(directory);
    pthread_mutex_unlock(&save_lock);
    return rc;
}

int state_file_write_recovered(int directory, const char *data, size_t length) {
    if (!valid_state_payload(data, length))
        return -1;
    pthread_mutex_lock(&save_lock);
    int rc = write_temp_and_rename(directory, "state.tmp", "state.json", data, length);
    if (rc == 0) rc = fsync_retry(directory);
    pthread_mutex_unlock(&save_lock);
    return rc;
}

static int state_file_write_impl(int directory, uint64_t generation, const char *data,
                                 size_t length, bool force_backup) {
    if (!valid_state_payload(data, length))
        return -1;
    int rc = -1;
    pthread_mutex_lock(&save_lock);
    if (generation <= durable) {
        rc = 0;
    } else if (generation <= renamed) {
        /* A newer file is in place but its rename may not be durable yet:
         * never put older content back, finish making the newer one durable. */
        rc = fsync_retry(directory);
        if (rc == 0) durable = renamed;
    } else {
#ifdef ORBIT_TEST
        slow_storage();
#endif
        rc = write_temp_and_rename(directory, "state.tmp", "state.json", data, length);
        if (rc == 0) {
            renamed = generation;
            rc = fsync_retry(directory);
            if (rc == 0) {
                durable = generation;
                double now = monotonic_now();
                bool want_backup = force_backup || last_backup_at == 0 ||
                                   now - last_backup_at >= STATE_BACKUP_MIN_INTERVAL;
                /* Atomically mirror the last known-good snapshot to state.json.bak.
                 * A backup failure leaves the previous intact backup untouched. */
                if (want_backup &&
                    write_temp_and_rename(directory, "state.bak.tmp", "state.json.bak",
                                          data, length) == 0) {
                    if (fsync_retry(directory) == 0)
                        last_backup_at = now;
                }
            }
        }
    }
    pthread_mutex_unlock(&save_lock);
    return rc;
}

int state_file_write(int directory, uint64_t generation, const char *data, size_t length) {
    return state_file_write_impl(directory, generation, data, length, true);
}

int state_file_write_checkpoint(int directory, uint64_t generation, const char *data, size_t length) {
    return state_file_write_impl(directory, generation, data, length, false);
}
