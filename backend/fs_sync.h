#ifndef ORBIT_FS_SYNC_H
#define ORBIT_FS_SYNC_H

#include <errno.h>
#include <stdbool.h>
#include <unistd.h>

typedef enum {
    ORBIT_SYNC_OK = 0,
    ORBIT_SYNC_UNSUPPORTED = 1,
    ORBIT_SYNC_ERROR = -1,
} OrbitSyncResult;

static inline OrbitSyncResult orbit_sync_fd(int fd, bool directory, int *err_out) {
    if (err_out) *err_out = 0;
    int rc;
    do rc = fsync(fd);
    while (rc != 0 && errno == EINTR);
    if (rc == 0)
        return ORBIT_SYNC_OK;
    int err = errno;
    if (err_out) *err_out = err;
    /* External exFAT / non-POSIX drives (such as PS5 USB storage) may reject
     * directory fsync with EINVAL/EOPNOTSUPP/ENOSYS/EBADF; do not block operations. */
    if (directory && (err == EINVAL || err == EOPNOTSUPP || err == ENOSYS || err == EBADF
#if defined(ENOTSUP) && ENOTSUP != EOPNOTSUPP
                      || err == ENOTSUP
#endif
                      ))
        return ORBIT_SYNC_UNSUPPORTED;
    return ORBIT_SYNC_ERROR;
}

static inline bool orbit_sync_dir_failed(int fd, int *err_out) {
    return orbit_sync_fd(fd, true, err_out) == ORBIT_SYNC_ERROR;
}

static inline bool orbit_sync_file_failed(int fd, int *err_out) {
    return orbit_sync_fd(fd, false, err_out) == ORBIT_SYNC_ERROR;
}

#endif
