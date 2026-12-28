#ifndef ORBIT_TEST_SHIM_STATVFS_H
#define ORBIT_TEST_SHIM_STATVFS_H

#ifdef _WIN32
#include <stdint.h>
struct statvfs {
    unsigned long f_bsize;
    unsigned long f_frsize;
    uint64_t f_blocks;
    uint64_t f_bfree;
    uint64_t f_bavail;
};
#else
#include_next <sys/statvfs.h>
#endif

#endif
