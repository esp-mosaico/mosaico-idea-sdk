/* SHA-256 for the host tests' frozen vectors: a test feeds a module's outputs
 * over its whole domain into a digest and compares the hex digest with the
 * one recorded when the module was proven equal to its reference. The byte
 * order of a value is fixed (little endian), so a digest means the same on
 * every host. Header-only; FIPS 180-4. */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
  uint32_t h[8];
  uint64_t length;
  uint8_t block[64];
  size_t used;
} test_digest_t;

static const uint32_t k_test_digest_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u};

static inline uint32_t test_digest_rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static inline void test_digest_block(test_digest_t *d, const uint8_t *p) {
  uint32_t w[64];
  for (int i = 0; i < 16; i++) {
    w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 |
           p[4 * i + 3];
  }
  for (int i = 16; i < 64; i++) {
    const uint32_t s0 = test_digest_rotr(w[i - 15], 7) ^ test_digest_rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    const uint32_t s1 = test_digest_rotr(w[i - 2], 17) ^ test_digest_rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = d->h[0], b = d->h[1], c = d->h[2], e0 = d->h[3], e = d->h[4], f = d->h[5], g = d->h[6],
           h = d->h[7];
  for (int i = 0; i < 64; i++) {
    const uint32_t s1 = test_digest_rotr(e, 6) ^ test_digest_rotr(e, 11) ^ test_digest_rotr(e, 25);
    const uint32_t t1 = h + s1 + ((e & f) ^ (~e & g)) + k_test_digest_k[i] + w[i];
    const uint32_t s0 = test_digest_rotr(a, 2) ^ test_digest_rotr(a, 13) ^ test_digest_rotr(a, 22);
    const uint32_t t2 = s0 + ((a & b) ^ (a & c) ^ (b & c));
    h = g;
    g = f;
    f = e;
    e = e0 + t1;
    e0 = c;
    c = b;
    b = a;
    a = t1 + t2;
  }
  d->h[0] += a;
  d->h[1] += b;
  d->h[2] += c;
  d->h[3] += e0;
  d->h[4] += e;
  d->h[5] += f;
  d->h[6] += g;
  d->h[7] += h;
}

static inline void test_digest_init(test_digest_t *d) {
  static const uint32_t init[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                   0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
  memcpy(d->h, init, sizeof init);
  d->length = 0;
  d->used = 0;
}

static inline void test_digest_bytes(test_digest_t *d, const void *data, size_t n) {
  const uint8_t *p = data;
  d->length += n;
  while (n) {
    const size_t take = 64 - d->used < n ? 64 - d->used : n;
    memcpy(d->block + d->used, p, take);
    d->used += take;
    p += take;
    n -= take;
    if (d->used == 64) {
      test_digest_block(d, d->block);
      d->used = 0;
    }
  }
}

/* A value as 4 little-endian bytes, whatever its type's width. */
static inline void test_digest_u32(test_digest_t *d, uint32_t v) {
  const uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
  test_digest_bytes(d, b, 4);
}
static inline void test_digest_i32(test_digest_t *d, int32_t v) { test_digest_u32(d, (uint32_t)v); }

/* The hex digest (65 bytes with the terminator). */
static inline void test_digest_hex(test_digest_t *d, char out[65]) {
  const uint64_t bits = d->length * 8;
  const uint8_t one = 0x80, zero = 0;
  test_digest_bytes(d, &one, 1);
  while (d->used != 56) test_digest_bytes(d, &zero, 1);
  uint8_t tail[8];
  for (int i = 0; i < 8; i++) tail[i] = (uint8_t)(bits >> (56 - 8 * i));
  test_digest_bytes(d, tail, 8);
  for (int i = 0; i < 8; i++) snprintf(out + 8 * i, 9, "%08x", d->h[i]);
}

/* Compare a digest with its frozen value; print both and return whether they match. */
static inline int test_digest_check(test_digest_t *d, const char *name, const char *frozen) {
  char hex[65];
  test_digest_hex(d, hex);
  const int ok = strcmp(hex, frozen) == 0;
  printf("%s %s: %s%s%s\n", ok ? "frozen" : "CHANGED", name, hex, ok ? "" : ", frozen ", ok ? "" : frozen);
  fflush(stdout);
  return ok;
}
