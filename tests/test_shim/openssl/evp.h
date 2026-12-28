#ifndef ORBIT_TEST_SHIM_EVP_H
#define ORBIT_TEST_SHIM_EVP_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define EVP_MAX_MD_SIZE 64

typedef struct { int dummy; } EVP_MD;

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    unsigned char buf[64];
    size_t buflen;
} EVP_MD_CTX;

static inline uint32_t test_sha256_rotr(uint32_t x, unsigned n) {
    return (x >> n) | (x << (32u - n));
}

static inline void test_sha256_transform(EVP_MD_CTX *ctx, const unsigned char block[64]) {
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = test_sha256_rotr(w[i - 15], 7) ^ test_sha256_rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = test_sha256_rotr(w[i - 2], 17) ^ test_sha256_rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = test_sha256_rotr(e, 6) ^ test_sha256_rotr(e, 11) ^ test_sha256_rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + k[i] + w[i];
        uint32_t S0 = test_sha256_rotr(a, 2) ^ test_sha256_rotr(a, 13) ^ test_sha256_rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static inline const EVP_MD *EVP_sha256(void) {
    static const EVP_MD md = {0};
    return &md;
}

static inline EVP_MD_CTX *EVP_MD_CTX_new(void) {
    return calloc(1, sizeof(EVP_MD_CTX));
}

static inline void EVP_MD_CTX_free(EVP_MD_CTX *ctx) {
    free(ctx);
}

static inline int EVP_DigestInit_ex(EVP_MD_CTX *ctx, const EVP_MD *type, void *impl) {
    (void)type; (void)impl;
    if (!ctx) return 0;
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->bitlen = 0;
    ctx->buflen = 0;
    return 1;
}

static inline int EVP_DigestUpdate(EVP_MD_CTX *ctx, const void *data, size_t len) {
    if (!ctx) return 0;
    const unsigned char *p = (const unsigned char *)data;
    for (size_t i = 0; i < len; i++) {
        ctx->buf[ctx->buflen++] = p[i];
        if (ctx->buflen == 64) {
            test_sha256_transform(ctx, ctx->buf);
            ctx->bitlen += 512;
            ctx->buflen = 0;
        }
    }
    return 1;
}

static inline int EVP_DigestFinal_ex(EVP_MD_CTX *ctx, unsigned char *md, unsigned int *s) {
    if (!ctx || !md) return 0;
    uint64_t total_bits = ctx->bitlen + (uint64_t)ctx->buflen * 8u;
    ctx->buf[ctx->buflen++] = 0x80;
    if (ctx->buflen > 56) {
        while (ctx->buflen < 64) ctx->buf[ctx->buflen++] = 0;
        test_sha256_transform(ctx, ctx->buf);
        ctx->buflen = 0;
    }
    while (ctx->buflen < 56) ctx->buf[ctx->buflen++] = 0;
    for (int i = 0; i < 8; i++)
        ctx->buf[56 + i] = (unsigned char)(total_bits >> (56 - i * 8));
    test_sha256_transform(ctx, ctx->buf);
    for (int i = 0; i < 8; i++) {
        md[i * 4] = (unsigned char)(ctx->state[i] >> 24);
        md[i * 4 + 1] = (unsigned char)(ctx->state[i] >> 16);
        md[i * 4 + 2] = (unsigned char)(ctx->state[i] >> 8);
        md[i * 4 + 3] = (unsigned char)(ctx->state[i]);
    }
    if (s) *s = 32;
    return 1;
}

static inline int EVP_Digest(const void *data, size_t count, unsigned char *md,
                             unsigned int *size, const EVP_MD *type, void *impl) {
    EVP_MD_CTX ctx;
    if (!EVP_DigestInit_ex(&ctx, type, impl)) return 0;
    if (!EVP_DigestUpdate(&ctx, data, count)) return 0;
    return EVP_DigestFinal_ex(&ctx, md, size);
}

#endif
