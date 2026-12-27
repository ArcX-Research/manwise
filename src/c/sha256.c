#include "manwise.h"
#include <string.h>

/* SHA-256 (FIPS 180-4), used to identify exactly which text and files were read. */
static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static uint32_t rotate(uint32_t x, unsigned n) { return (x >> n) | (x << (32U - n)); }
static void compress(mw_sha256 *h, const unsigned char *b) {
    uint32_t w[64], v[8];
    for (size_t i = 0; i < 16; i++)
        w[i] = (uint32_t)b[4*i] << 24 | (uint32_t)b[4*i+1] << 16 | (uint32_t)b[4*i+2] << 8 | (uint32_t)b[4*i+3];
    for (size_t i = 16; i < 64; i++) {
        uint32_t s0 = rotate(w[i-15], 7) ^ rotate(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = rotate(w[i-2], 17) ^ rotate(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    memcpy(v, h->state, sizeof(v));
    for (size_t i = 0; i < 64; i++) {
        uint32_t s1 = rotate(v[4], 6) ^ rotate(v[4], 11) ^ rotate(v[4], 25);
        uint32_t choose = (v[4] & v[5]) ^ (~v[4] & v[6]);
        uint32_t t1 = v[7] + s1 + choose + K[i] + w[i];
        uint32_t s0 = rotate(v[0], 2) ^ rotate(v[0], 13) ^ rotate(v[0], 22);
        uint32_t majority = (v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]);
        v[7] = v[6]; v[6] = v[5]; v[5] = v[4]; v[4] = v[3] + t1;
        v[3] = v[2]; v[2] = v[1]; v[1] = v[0]; v[0] = t1 + s0 + majority;
    }
    for (size_t i = 0; i < 8; i++) h->state[i] += v[i];
}
void mw_sha256_init(mw_sha256 *h) {
    static const uint32_t initial[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
    };
    memcpy(h->state, initial, sizeof(initial)); h->length = 0; h->used = 0;
}
void mw_sha256_update(mw_sha256 *h, const void *data, size_t size) {
    const unsigned char *p = data;
    h->length += size;
    while (size) {
        size_t n = sizeof(h->block) - h->used;
        if (n > size) n = size;
        memcpy(h->block + h->used, p, n); h->used += n; p += n; size -= n;
        if (h->used == sizeof(h->block)) { compress(h, h->block); h->used = 0; }
    }
}
void mw_sha256_final(mw_sha256 *h, char hex[65]) {
    static const char digits[] = "0123456789abcdef";
    unsigned char pad[64] = {0x80}, tail[8];
    uint64_t bits = h->length * 8U;
    for (size_t i = 0; i < 8; i++) tail[i] = (unsigned char)(bits >> (56U - 8U * i));
    mw_sha256_update(h, pad, (h->used < 56 ? 56U : 120U) - h->used);
    mw_sha256_update(h, tail, sizeof(tail));
    for (size_t i = 0; i < 32; i++) {
        unsigned byte = (h->state[i / 4] >> (24U - 8U * (i % 4))) & 255U;
        hex[2*i] = digits[byte >> 4]; hex[2*i+1] = digits[byte & 15U];
    }
    hex[64] = '\0';
}
