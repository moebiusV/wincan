/*
 * light.h -- the light link: an encrypted, authenticated connection that needs no library.
 *
 * candled (Linux) and wincan (Windows) both include this header.  It is for the candles of a home candled carried through a box that has only
 * sshd (candled(8), THE LIGHT LINK; candle-protocol(7)).  It holds SHA-256, HMAC and HKDF (RFC 6234, 2104, 5869), ChaCha20-Poly1305 (RFC 8439),
 * X25519 (RFC 7748), the handshake and the records.  It does no input or output and reads no clock and no random source: the caller gives it the
 * time step and 32 random bytes, so the same code runs on every system and the tests are repeatable.  tests/test_light.c checks every
 * primitive against OpenSSL and the RFCs' examples.
 *
 * The handshake, one round trip (C the client, S the server; both hold the same 32-byte seed, named by an 8-byte key id):
 *
 *   C to S   "CNDL" | version 1 | key id (8) | step (8) | e_c (32)
 *   S to C   step (8) | e_s (32) | tag (16)
 *
 * step is Unix time / 30.  tk = HMAC-SHA256(seed, "candle light totp" | client's step) is the TOTP value at full width.  e_c and e_s are
 * throwaway X25519 public keys.  prk = HKDF-Extract(tk, X25519(e, e')), and the two keys are HKDF-Expand(prk, "candle light v1" | h) where
 * h = SHA-256 of everything sent in the clear.  The tag is the server's first record, empty.  A record is
 * length (4, big endian) | ciphertext (length) | tag (16), its nonce a counter that is never sent, the length authenticated.
 */
#ifndef LIGHT_H
#define LIGHT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    LIGHT_KEY = 32, LIGHT_ID = 8, LIGHT_TAG = 16,
    LIGHT_HELLO = 4 + 1 + LIGHT_ID + 8 + 32,            /* the client's hello */
    LIGHT_REPLY = 8 + 32 + LIGHT_TAG,                   /* the server's reply */
    LIGHT_LEN = 4,                                      /* the length in front of a record */
    LIGHT_MAX_RECORD = (1 << 20) + 9,                   /* a relay frame of the largest payload */
    LIGHT_STEP_S = 30, LIGHT_SKEW = 1,                  /* the TOTP step, and how many steps off a client's clock may be */
    LIGHT_VERSION = 1
};

/* overwrite a secret so that the compiler cannot drop the writes */
static inline void light_wipe(void *p, size_t n) { volatile uint8_t *v = (volatile uint8_t *)p; while (n--) *v++ = 0; }

/* 1 if equal, in a time that does not depend on where they differ */
static inline int light_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    unsigned d = 0;
    for (size_t i = 0; i < n; i++) d |= (unsigned)(a[i] ^ b[i]);
    return d == 0;
}

static inline uint32_t light_le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static inline void light_put_le32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static inline void light_put_le64(uint8_t *p, uint64_t v) { light_put_le32(p, (uint32_t)v); light_put_le32(p + 4, (uint32_t)(v >> 32)); }
static inline uint32_t light_be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3]; }
static inline void light_put_be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static inline uint64_t light_be64(const uint8_t *p) { return ((uint64_t)light_be32(p) << 32) | light_be32(p + 4); }
static inline void light_put_be64(uint8_t *p, uint64_t v) { light_put_be32(p, (uint32_t)(v >> 32)); light_put_be32(p + 4, (uint32_t)v); }

/* ------------------------------------------------------------------ SHA-256, HMAC, HKDF */

typedef struct { uint32_t h[8]; uint64_t n; uint8_t buf[64]; size_t fill; } LightSha;

static inline uint32_t light_ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static inline void light_sha_block(uint32_t h[8], const uint8_t *p)
{
    static const uint32_t k[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; i++) w[i] = light_be32(p + 4 * i);
    for (int i = 16; i < 64; i++) {
        uint32_t a = w[i - 15], b = w[i - 2];
        w[i] = w[i - 16] + (light_ror(a, 7) ^ light_ror(a, 18) ^ (a >> 3)) + w[i - 7] + (light_ror(b, 17) ^ light_ror(b, 19) ^ (b >> 10));
    }
    memcpy(v, h, sizeof v);
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = v[7] + (light_ror(v[4], 6) ^ light_ror(v[4], 11) ^ light_ror(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
        uint32_t t2 = (light_ror(v[0], 2) ^ light_ror(v[0], 13) ^ light_ror(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        v[7] = v[6]; v[6] = v[5]; v[5] = v[4]; v[4] = v[3] + t1; v[3] = v[2]; v[2] = v[1]; v[1] = v[0]; v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) h[i] += v[i];
}

static inline void light_sha_init(LightSha *s)
{
    static const uint32_t h0[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    memcpy(s->h, h0, sizeof h0); s->n = 0; s->fill = 0;
}

static inline void light_sha_update(LightSha *s, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    s->n += len;
    while (len) {
        size_t take = 64 - s->fill; if (take > len) take = len;
        memcpy(s->buf + s->fill, p, take); s->fill += take; p += take; len -= take;
        if (s->fill == 64) { light_sha_block(s->h, s->buf); s->fill = 0; }
    }
}

static inline void light_sha_final(LightSha *s, uint8_t out[32])
{
    uint64_t bits = s->n * 8;
    uint8_t pad[72] = { 0x80 };
    size_t npad = (s->fill < 56 ? 56 : 120) - s->fill;
    light_put_be64(pad + npad, bits);
    light_sha_update(s, pad, npad + 8);
    for (int i = 0; i < 8; i++) light_put_be32(out + 4 * i, s->h[i]);
    light_wipe(s, sizeof *s);
}

static inline void light_sha256(const void *data, size_t len, uint8_t out[32]) { LightSha s; light_sha_init(&s); light_sha_update(&s, data, len); light_sha_final(&s, out); }

/* HMAC-SHA256 of the two pieces m1 and m2 (either may be empty) */
static inline void light_hmac(const uint8_t *key, size_t klen, const void *m1, size_t n1, const void *m2, size_t n2, uint8_t out[32])
{
    uint8_t k[64] = { 0 }, pad[64], inner[32];
    LightSha s;
    if (klen > 64) light_sha256(key, klen, k); else if (klen) memcpy(k, key, klen);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    light_sha_init(&s); light_sha_update(&s, pad, 64); if (n1) light_sha_update(&s, m1, n1); if (n2) light_sha_update(&s, m2, n2); light_sha_final(&s, inner);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    light_sha_init(&s); light_sha_update(&s, pad, 64); light_sha_update(&s, inner, 32); light_sha_final(&s, out);
    light_wipe(k, sizeof k); light_wipe(pad, sizeof pad); light_wipe(inner, sizeof inner);
}

static inline void light_hkdf_extract(const uint8_t *salt, size_t slen, const uint8_t *ikm, size_t ilen, uint8_t prk[32])
{
    light_hmac(salt, slen, ikm, ilen, NULL, 0, prk);
}

/* HKDF-Expand with SHA-256; n at most 255 * 32, info at most 128 bytes */
static inline int light_hkdf_expand(const uint8_t prk[32], const void *info, size_t ilen, uint8_t *out, size_t n)
{
    uint8_t t[32], msg[129];
    size_t tl = 0;
    if (ilen > 128 || n > 255 * 32) return -1;
    if (ilen) memcpy(msg, info, ilen);
    for (uint8_t i = 1; n; i++) {
        size_t take = n < 32 ? n : 32;
        msg[ilen] = i;
        light_hmac(prk, 32, t, tl, msg, ilen + 1, t);
        tl = 32;
        memcpy(out, t, take); out += take; n -= take;
    }
    light_wipe(t, sizeof t);
    return 0;
}

/* ------------------------------------------------------------------ ChaCha20 (RFC 8439): the keyed XOR pad */

static inline uint32_t light_rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

static inline void light_quarter(uint32_t *x, int a, int b, int c, int d)
{
    x[a] += x[b]; x[d] = light_rol(x[d] ^ x[a], 16); x[c] += x[d]; x[b] = light_rol(x[b] ^ x[c], 12);
    x[a] += x[b]; x[d] = light_rol(x[d] ^ x[a], 8);  x[c] += x[d]; x[b] = light_rol(x[b] ^ x[c], 7);
}

static inline void light_chacha_block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], uint8_t out[64])
{
    uint32_t in[16], x[16];
    in[0] = 0x61707865; in[1] = 0x3320646e; in[2] = 0x79622d32; in[3] = 0x6b206574;
    for (int i = 0; i < 8; i++) in[4 + i] = light_le32(key + 4 * i);
    in[12] = counter;
    for (int i = 0; i < 3; i++) in[13 + i] = light_le32(nonce + 4 * i);
    memcpy(x, in, sizeof x);
    for (int i = 0; i < 10; i++) {
        light_quarter(x, 0, 4, 8, 12); light_quarter(x, 1, 5, 9, 13); light_quarter(x, 2, 6, 10, 14); light_quarter(x, 3, 7, 11, 15);
        light_quarter(x, 0, 5, 10, 15); light_quarter(x, 1, 6, 11, 12); light_quarter(x, 2, 7, 8, 13); light_quarter(x, 3, 4, 9, 14);
    }
    for (int i = 0; i < 16; i++) light_put_le32(out + 4 * i, x[i] + in[i]);
    light_wipe(in, sizeof in); light_wipe(x, sizeof x);
}

static inline void light_chacha_xor(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], uint8_t *data, size_t n)
{
    uint8_t block[64];
    while (n) {
        size_t take = n < 64 ? n : 64;
        light_chacha_block(key, counter++, nonce, block);
        for (size_t i = 0; i < take; i++) data[i] ^= block[i];
        data += take; n -= take;
    }
    light_wipe(block, sizeof block);
}

/* ------------------------------------------------------------------ Poly1305, five 26-bit limbs */

typedef struct { uint32_t r[5], h[5], pad[4]; uint8_t buf[16]; size_t fill; } LightPoly;

static inline void light_poly_init(LightPoly *p, const uint8_t key[32])
{
    p->r[0] = light_le32(key) & 0x3ffffff;
    p->r[1] = (light_le32(key + 3) >> 2) & 0x3ffff03;
    p->r[2] = (light_le32(key + 6) >> 4) & 0x3ffc0ff;
    p->r[3] = (light_le32(key + 9) >> 6) & 0x3f03fff;
    p->r[4] = (light_le32(key + 12) >> 8) & 0x00fffff;
    for (int i = 0; i < 5; i++) p->h[i] = 0;
    for (int i = 0; i < 4; i++) p->pad[i] = light_le32(key + 16 + 4 * i);
    p->fill = 0;
}

static inline void light_poly_block(LightPoly *p, const uint8_t m[16], uint32_t hibit)
{
    const uint32_t r0 = p->r[0], r1 = p->r[1], r2 = p->r[2], r3 = p->r[3], r4 = p->r[4], s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
    uint32_t h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4], c;
    h0 += light_le32(m) & 0x3ffffff;
    h1 += (light_le32(m + 3) >> 2) & 0x3ffffff;
    h2 += (light_le32(m + 6) >> 4) & 0x3ffffff;
    h3 += (light_le32(m + 9) >> 6) & 0x3ffffff;
    h4 += (light_le32(m + 12) >> 8) | hibit;
    uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
    uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
    uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
    uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
    uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;
    c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffff;
    d1 += c; c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffff;
    d2 += c; c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffff;
    d3 += c; c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffff;
    d4 += c; c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffff;
    h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffff; h1 += c;
    p->h[0] = h0; p->h[1] = h1; p->h[2] = h2; p->h[3] = h3; p->h[4] = h4;
}

static inline void light_poly_update(LightPoly *p, const uint8_t *m, size_t n)
{
    while (n) {
        size_t take = 16 - p->fill; if (take > n) take = n;
        memcpy(p->buf + p->fill, m, take); p->fill += take; m += take; n -= take;
        if (p->fill == 16) { light_poly_block(p, p->buf, 1u << 24); p->fill = 0; }
    }
}

static inline void light_poly_final(LightPoly *p, uint8_t tag[16])
{
    if (p->fill) {
        p->buf[p->fill] = 1;
        memset(p->buf + p->fill + 1, 0, 15 - p->fill);
        light_poly_block(p, p->buf, 0);
    }
    uint32_t h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4], c, g0, g1, g2, g3, g4, mask;
    c = h1 >> 26; h1 &= 0x3ffffff;
    h2 += c; c = h2 >> 26; h2 &= 0x3ffffff;
    h3 += c; c = h3 >> 26; h3 &= 0x3ffffff;
    h4 += c; c = h4 >> 26; h4 &= 0x3ffffff;
    h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffff;
    h1 += c;
    g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffff;
    g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffff;
    g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffff;
    g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffff;
    g4 = h4 + c - (1u << 26);
    mask = (g4 >> 31) - 1;                              /* all ones if h >= 2^130 - 5: then take g */
    h0 = (h0 & ~mask) | (g0 & mask); h1 = (h1 & ~mask) | (g1 & mask); h2 = (h2 & ~mask) | (g2 & mask);
    h3 = (h3 & ~mask) | (g3 & mask); h4 = (h4 & ~mask) | (g4 & mask);
    uint32_t w0 = h0 | (h1 << 26), w1 = (h1 >> 6) | (h2 << 20), w2 = (h2 >> 12) | (h3 << 14), w3 = (h3 >> 18) | (h4 << 8);
    uint64_t f;
    f = (uint64_t)w0 + p->pad[0];              light_put_le32(tag, (uint32_t)f);
    f = (uint64_t)w1 + p->pad[1] + (f >> 32);  light_put_le32(tag + 4, (uint32_t)f);
    f = (uint64_t)w2 + p->pad[2] + (f >> 32);  light_put_le32(tag + 8, (uint32_t)f);
    f = (uint64_t)w3 + p->pad[3] + (f >> 32);  light_put_le32(tag + 12, (uint32_t)f);
    light_wipe(p, sizeof *p);
}

/* ------------------------------------------------------------------ ChaCha20-Poly1305, the AEAD */

static inline void light_tag(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t an, const uint8_t *ct, size_t n, uint8_t tag[16])
{
    static const uint8_t zero[16] = { 0 };
    uint8_t block[64], lens[16];
    LightPoly p;
    light_chacha_block(key, 0, nonce, block);
    light_poly_init(&p, block);
    if (an) light_poly_update(&p, aad, an);
    light_poly_update(&p, zero, (16 - an % 16) % 16);
    if (n) light_poly_update(&p, ct, n);
    light_poly_update(&p, zero, (16 - n % 16) % 16);
    light_put_le64(lens, an); light_put_le64(lens + 8, n);
    light_poly_update(&p, lens, 16);
    light_poly_final(&p, tag);
    light_wipe(block, sizeof block);
}

/* encrypt data in place and give its tag */
static inline void light_aead_seal(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t an, uint8_t *data, size_t n, uint8_t tag[16])
{
    light_chacha_xor(key, 1, nonce, data, n);
    light_tag(key, nonce, aad, an, data, n, tag);
}

/* check the tag, then decrypt in place; 0, or -1 with the data untouched */
static inline int light_aead_open(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t an, uint8_t *data, size_t n, const uint8_t tag[16])
{
    uint8_t want[16];
    light_tag(key, nonce, aad, an, data, n, want);
    if (!light_equal(want, tag, 16)) return -1;
    light_chacha_xor(key, 1, nonce, data, n);
    return 0;
}

/* ------------------------------------------------------------------ X25519 (RFC 7748), sixteen 16-bit limbs, constant time (after TweetNaCl) */

typedef int64_t LightFe[16];

static inline void light_fe_carry(LightFe o)
{
    for (int i = 0; i < 16; i++) {
        o[i] += (int64_t)1 << 16;
        int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * 65536;
    }
}

static inline void light_fe_swap(LightFe p, LightFe q, int b)
{
    int64_t c = ~((int64_t)b - 1);
    for (int i = 0; i < 16; i++) { int64_t t = c & (p[i] ^ q[i]); p[i] ^= t; q[i] ^= t; }
}

static inline void light_fe_add(LightFe o, const LightFe a, const LightFe b) { for (int i = 0; i < 16; i++) o[i] = a[i] + b[i]; }
static inline void light_fe_sub(LightFe o, const LightFe a, const LightFe b) { for (int i = 0; i < 16; i++) o[i] = a[i] - b[i]; }

static inline void light_fe_mul(LightFe o, const LightFe a, const LightFe b)
{
    int64_t t[31] = { 0 };
    for (int i = 0; i < 16; i++) for (int j = 0; j < 16; j++) t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; i++) o[i] = t[i];
    light_fe_carry(o); light_fe_carry(o);
}

static inline void light_fe_pack(uint8_t out[32], const LightFe n)
{
    LightFe t, m;
    memcpy(t, n, sizeof t);
    light_fe_carry(t); light_fe_carry(t); light_fe_carry(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) { m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1); m[i - 1] &= 0xffff; }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        light_fe_swap(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) { out[2 * i] = (uint8_t)t[i]; out[2 * i + 1] = (uint8_t)(t[i] >> 8); }
}

/* out = scalar * point */
static inline void light_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
    static const LightFe a24 = { 0xdb41, 1 };
    uint8_t z[32];
    LightFe x, a = { 1 }, b, c = { 0 }, d = { 1 }, e, f;
    memcpy(z, scalar, 32);
    z[31] = (uint8_t)((z[31] & 127) | 64); z[0] &= 248;
    for (int i = 0; i < 16; i++) x[i] = point[2 * i] + ((int64_t)point[2 * i + 1] << 8);
    x[15] &= 0x7fff;
    memcpy(b, x, sizeof b);
    for (int i = 254; i >= 0; i--) {
        int r = (z[i >> 3] >> (i & 7)) & 1;
        light_fe_swap(a, b, r); light_fe_swap(c, d, r);
        light_fe_add(e, a, c); light_fe_sub(a, a, c); light_fe_add(c, b, d); light_fe_sub(b, b, d);
        light_fe_mul(d, e, e); light_fe_mul(f, a, a); light_fe_mul(a, c, a); light_fe_mul(c, b, e);
        light_fe_add(e, a, c); light_fe_sub(a, a, c); light_fe_mul(b, a, a); light_fe_sub(c, d, f);
        light_fe_mul(a, c, a24); light_fe_add(a, a, d); light_fe_mul(c, c, a); light_fe_mul(a, d, f);
        light_fe_mul(d, b, x); light_fe_mul(b, e, e);
        light_fe_swap(a, b, r); light_fe_swap(c, d, r);
    }
    /* c = 1 / c, by Fermat */
    memcpy(e, c, sizeof e);
    for (int i = 253; i >= 0; i--) { light_fe_mul(e, e, e); if (i != 2 && i != 4) light_fe_mul(e, e, c); }
    light_fe_mul(a, a, e);
    light_fe_pack(out, a);
    light_wipe(z, sizeof z);
}

static inline void light_x25519_base(uint8_t out[32], const uint8_t scalar[32])
{
    static const uint8_t nine[32] = { 9 };
    light_x25519(out, scalar, nine);
}

/* ------------------------------------------------------------------ the handshake */

typedef struct { uint8_t key[32]; uint64_t n; } LightDir;              /* one direction: its key and the next record's number */
typedef struct { LightDir send, recv; } LightSession;

typedef struct {                                                       /* what the client keeps between its hello and the reply */
    uint8_t seed[32], secret[32], hello[LIGHT_HELLO];
    uint64_t step;
} LightClient;

static inline uint64_t light_step(uint64_t unix_s) { return unix_s / LIGHT_STEP_S; }

static inline void light_totp(const uint8_t seed[32], uint64_t step, uint8_t tk[32])
{
    static const char label[] = "candle light totp";
    uint8_t s[8];
    light_put_be64(s, step);
    light_hmac(seed, 32, label, sizeof label - 1, s, 8, tk);
}

/* the two keys of a session; clear is everything sent in the clear.  -1 if the other end's public key gives an all-zero shared secret */
static inline int light_keys(const uint8_t seed[32], uint64_t step, const uint8_t secret[32], const uint8_t peer[32],
                             const uint8_t *hello, const uint8_t *reply_head, uint8_t c2s[32], uint8_t s2c[32])
{
    static const uint8_t zero[32] = { 0 };
    static const char label[] = "candle light v1";
    uint8_t dh[32], tk[32], prk[32], info[sizeof label - 1 + 32], okm[64];
    LightSha s;
    light_x25519(dh, secret, peer);
    if (light_equal(dh, zero, 32)) return -1;
    light_totp(seed, step, tk);
    light_hkdf_extract(tk, 32, dh, 32, prk);
    memcpy(info, label, sizeof label - 1);
    light_sha_init(&s); light_sha_update(&s, hello, LIGHT_HELLO); light_sha_update(&s, reply_head, 8 + 32); light_sha_final(&s, info + sizeof label - 1);
    light_hkdf_expand(prk, info, sizeof info, okm, 64);
    memcpy(c2s, okm, 32); memcpy(s2c, okm + 32, 32);
    light_wipe(dh, sizeof dh); light_wipe(tk, sizeof tk); light_wipe(prk, sizeof prk); light_wipe(okm, sizeof okm);
    return 0;
}

static inline void light_nonce(uint64_t n, uint8_t nonce[12]) { memset(nonce, 0, 4); light_put_le64(nonce + 4, n); }

/* make the hello; random is 32 bytes from the system's random source, used for this connection only */
static inline void light_client_hello(LightClient *c, const uint8_t id[LIGHT_ID], const uint8_t seed[32], uint64_t unix_s,
                                      const uint8_t random[32], uint8_t hello[LIGHT_HELLO])
{
    memcpy(c->seed, seed, 32); memcpy(c->secret, random, 32);
    c->step = light_step(unix_s);
    memcpy(hello, "CNDL", 4); hello[4] = LIGHT_VERSION;
    memcpy(hello + 5, id, LIGHT_ID);
    light_put_be64(hello + 5 + LIGHT_ID, c->step);
    light_x25519_base(hello + 5 + LIGHT_ID + 8, random);
    memcpy(c->hello, hello, LIGHT_HELLO);
}

/* The server's reply proves that it holds the seed.  0: the session is ready.  -1: not our server (or the wrong key).  1: our server, but the two
 * clocks are too far apart and it will close; either way *clock_off_s (if not NULL, set when the result is 0 or 1) is server's time less ours.
 * The client's state is wiped. */
static inline int light_client_finish(LightClient *c, const uint8_t reply[LIGHT_REPLY], LightSession *s, long long *clock_off_s)
{
    uint8_t c2s[32], s2c[32], nonce[12];
    int rc = -1;
    light_nonce(0, nonce);
    if (light_keys(c->seed, c->step, c->secret, reply + 8, c->hello, reply, c2s, s2c) == 0 &&
        light_aead_open(s2c, nonce, NULL, 0, NULL, 0, reply + 8 + 32) == 0) {
        long long off = (long long)(light_be64(reply) - c->step);
        memcpy(s->send.key, c2s, 32); s->send.n = 0;
        memcpy(s->recv.key, s2c, 32); s->recv.n = 1;                   /* record 0 was the server's proof */
        if (clock_off_s) *clock_off_s = off * LIGHT_STEP_S;
        rc = off > LIGHT_SKEW || off < -LIGHT_SKEW;
    }
    light_wipe(c2s, sizeof c2s); light_wipe(s2c, sizeof s2c); light_wipe(c, sizeof *c);
    return rc;
}

/* the key id of a hello, or -1 if it is not one */
static inline int light_hello_id(const uint8_t hello[LIGHT_HELLO], uint8_t id[LIGHT_ID])
{
    if (memcmp(hello, "CNDL", 4) != 0 || hello[4] != LIGHT_VERSION) return -1;
    memcpy(id, hello + 5, LIGHT_ID);
    return 0;
}

/* The server's side.  seed is that of the hello's key id (for an id that is not known, give random bytes: the reply then looks like any other).
 * 0: send the reply; the session is ready, and the client is not proven until its first record opens.  1: send the reply and close, the client's
 * clock is off.  -1: close without a reply. */
static inline int light_server(const uint8_t hello[LIGHT_HELLO], const uint8_t seed[32], uint64_t unix_s, const uint8_t random[32],
                               uint8_t reply[LIGHT_REPLY], LightSession *s)
{
    uint8_t id[LIGHT_ID], c2s[32], s2c[32], nonce[12];
    uint64_t theirs, ours = light_step(unix_s);
    if (light_hello_id(hello, id) != 0) return -1;
    theirs = light_be64(hello + 5 + LIGHT_ID);
    light_put_be64(reply, ours);
    light_x25519_base(reply + 8, random);
    if (light_keys(seed, theirs, random, hello + 5 + LIGHT_ID + 8, hello, reply, c2s, s2c) != 0) return -1;
    light_nonce(0, nonce);
    light_aead_seal(s2c, nonce, NULL, 0, NULL, 0, reply + 8 + 32);
    memcpy(s->send.key, s2c, 32); s->send.n = 1;
    memcpy(s->recv.key, c2s, 32); s->recv.n = 0;
    light_wipe(c2s, sizeof c2s); light_wipe(s2c, sizeof s2c);
    return (theirs > ours ? theirs - ours : ours - theirs) > LIGHT_SKEW;
}

/* ------------------------------------------------------------------ the records */

/* rec is LIGHT_LEN bytes of room, the n bytes of plaintext, LIGHT_TAG bytes of room; it becomes the record to send.  n at most LIGHT_MAX_RECORD */
static inline void light_seal(LightDir *d, uint8_t *rec, size_t n)
{
    uint8_t nonce[12];
    light_put_be32(rec, (uint32_t)n);
    light_nonce(d->n++, nonce);
    light_aead_seal(d->key, nonce, rec, LIGHT_LEN, rec + LIGHT_LEN, n, rec + LIGHT_LEN + n);
}

/* the length of the plaintext of the record that starts with these bytes, or -1 if it is too long to be one */
static inline long light_record_len(const uint8_t len[LIGHT_LEN])
{
    uint32_t n = light_be32(len);
    return n > (uint32_t)LIGHT_MAX_RECORD ? -1L : (long)n;
}

/* open a whole record in place: the plaintext is at rec + LIGHT_LEN.  0, or -1 (changed, out of order, repeated, another session): close */
static inline int light_open(LightDir *d, uint8_t *rec, size_t n)
{
    uint8_t nonce[12];
    light_nonce(d->n, nonce);
    if (light_aead_open(d->key, nonce, rec, LIGHT_LEN, rec + LIGHT_LEN, n, rec + LIGHT_LEN + n) != 0) return -1;
    d->n++;
    return 0;
}

#endif /* LIGHT_H */
