#ifndef ORBIT_TEST_SHIM_RAND_H
#define ORBIT_TEST_SHIM_RAND_H

#include <stdint.h>

static inline int RAND_bytes(unsigned char *buf, int num) {
    static uint64_t seed = 0x9e3779b97f4a7c15ULL;
    for (int i = 0; i < num; i++) {
        seed ^= seed >> 12;
        seed ^= seed << 25;
        seed ^= seed >> 27;
        buf[i] = (unsigned char)((seed * 0x2545F4914F6CDD1DULL) >> 56);
    }
    return 1;
}

#endif
