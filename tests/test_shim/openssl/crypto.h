#ifndef ORBIT_TEST_SHIM_CRYPTO_H
#define ORBIT_TEST_SHIM_CRYPTO_H

#include <stddef.h>
#include <string.h>

static inline void OPENSSL_cleanse(void *ptr, size_t len) {
    volatile unsigned char *p = (volatile unsigned char *)ptr;
    while (len--) *p++ = 0;
}

#endif
