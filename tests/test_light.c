/*
 * test_light.c -- src/light.h against OpenSSL and the examples of the RFCs, then the handshake and the records, good and spoiled.
 */
#include "light.h"
#include <stdio.h>
#include <stdlib.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

static int fails, checks;
static void check(int ok, const char *what) { checks++; if (!ok) { fails++; printf("FAIL: %s\n", what); } }

static void unhex(const char *h, uint8_t *out, size_t n) { for (size_t i = 0; i < n; i++) { unsigned v = 0; sscanf(h + 2 * i, "%2x", &v); out[i] = (uint8_t)v; } }
static int is_hex(const uint8_t *p, const char *h, size_t n) { uint8_t w[128]; unhex(h, w, n); return memcmp(p, w, n) == 0; }
static void rnd(void *p, size_t n) { if (n && RAND_bytes(p, (int)n) != 1) exit(99); }

static void ossl_aead(const uint8_t *key, const uint8_t *nonce, const uint8_t *aad, size_t an, const uint8_t *pt, size_t n, uint8_t *ct, uint8_t *tag)
{
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new(); int l = 0;
    EVP_EncryptInit_ex(c, EVP_chacha20_poly1305(), NULL, key, nonce);
    if (an) EVP_EncryptUpdate(c, NULL, &l, aad, (int)an);
    if (n) EVP_EncryptUpdate(c, ct, &l, pt, (int)n);
    EVP_EncryptFinal_ex(c, ct + n, &l);
    EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_GET_TAG, 16, tag);
    EVP_CIPHER_CTX_free(c);
}

static void ossl_x25519(const uint8_t *scalar, const uint8_t *point, uint8_t *out)
{
    EVP_PKEY *k = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, scalar, 32), *p = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, NULL, point, 32);
    EVP_PKEY_CTX *c = EVP_PKEY_CTX_new(k, NULL); size_t n = 32;
    EVP_PKEY_derive_init(c); EVP_PKEY_derive_set_peer(c, p);
    if (EVP_PKEY_derive(c, out, &n) != 1) memset(out, 0, 32);
    EVP_PKEY_CTX_free(c); EVP_PKEY_free(k); EVP_PKEY_free(p);
}

static void primitives(void)
{
    static uint8_t a[5000], b[5000], c[5000];
    uint8_t h1[32], h2[64], key[200], nonce[12], aad[64], t1[16], t2[16];

    for (size_t n = 0; n <= 300; n++) {
        rnd(a, n); rnd(key, sizeof key);
        light_sha256(a, n, h1); SHA256(a, n, h2); check(!memcmp(h1, h2, 32), "sha256 as OpenSSL");
        { LightSha s; size_t cut = n / 3; light_sha_init(&s); light_sha_update(&s, a, cut); light_sha_update(&s, a + cut, n - cut); light_sha_final(&s, h1); check(!memcmp(h1, h2, 32), "sha256 in two pieces"); }
        size_t kl = n % sizeof key + 1; unsigned int hl = 0;
        light_hmac(key, kl, a, n / 2, a + n / 2, n - n / 2, h1);
        HMAC(EVP_sha256(), key, (int)kl, a, n, h2, &hl); check(!memcmp(h1, h2, 32), "hmac as OpenSSL");

        size_t an = n % sizeof aad;
        rnd(nonce, sizeof nonce); rnd(aad, sizeof aad);
        memcpy(b, a, n);
        light_aead_seal(key, nonce, aad, an, b, n, t1);
        ossl_aead(key, nonce, aad, an, a, n, c, t2);
        check(!memcmp(b, c, n) && !memcmp(t1, t2, 16), "chacha20-poly1305 as OpenSSL");
        check(light_aead_open(key, nonce, aad, an, b, n, t1) == 0 && !memcmp(a, b, n), "chacha20-poly1305 opens");
    }
    /* carries in Poly1305 are rare with random data: long records of 0xff */
    memset(a, 0xff, sizeof a); memset(key, 0xff, 32); memset(nonce, 0xff, 12);
    memcpy(b, a, sizeof a); light_aead_seal(key, nonce, NULL, 0, b, sizeof b, t1); ossl_aead(key, nonce, NULL, 0, a, sizeof a, c, t2);
    check(!memcmp(b, c, sizeof b) && !memcmp(t1, t2, 16), "chacha20-poly1305 of 0xff as OpenSSL");

    for (int i = 0; i < 200; i++) {
        uint8_t sc[32], pt[32];
        rnd(sc, 32); rnd(pt, 32);
        if (i == 0) memset(pt, 0xff, 32);
        light_x25519(h1, sc, pt); ossl_x25519(sc, pt, h2); check(!memcmp(h1, h2, 32), "x25519 as OpenSSL");
    }
    {   /* RFC 7748, 5.2: the iterated test, 1000 times; 6.1: a key pair */
        uint8_t k[32] = { 9 }, u[32] = { 9 }, r[32];
        for (int i = 1; i <= 1000; i++) {
            light_x25519(r, k, u); memcpy(u, k, 32); memcpy(k, r, 32);
            if (i == 1) check(is_hex(k, "422c8e7a6227d7bca1350b3e2bb7279f7897b87bb6854b783c60e80311ae3079", 32), "RFC 7748 once");
        }
        check(is_hex(k, "684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51", 32), "RFC 7748 a thousand times");
        unhex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", k, 32); light_x25519_base(r, k);
        check(is_hex(r, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", 32), "RFC 7748 public key");
    }
    {   /* RFC 5869, test case 1 */
        uint8_t ikm[22], salt[13], info[10], prk[32], okm[42];
        memset(ikm, 0x0b, sizeof ikm); unhex("000102030405060708090a0b0c", salt, 13); unhex("f0f1f2f3f4f5f6f7f8f9", info, 10);
        light_hkdf_extract(salt, 13, ikm, 22, prk); light_hkdf_expand(prk, info, 10, okm, 42);
        check(is_hex(prk, "077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5", 32), "RFC 5869 prk");
        check(is_hex(okm, "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865", 42), "RFC 5869 okm");
    }
}

/* one handshake with the client's clock at tc and the server's at ts; 0 or what failed */
static int shake(const uint8_t *cseed, const uint8_t *sseed, uint64_t tc, uint64_t ts, LightSession *c, LightSession *s, long long *off, int *src)
{
    LightClient lc; uint8_t id[LIGHT_ID] = { 1, 2, 3, 4, 5, 6, 7, 8 }, got[LIGHT_ID], hello[LIGHT_HELLO], reply[LIGHT_REPLY], r1[32], r2[32];
    rnd(r1, 32); rnd(r2, 32);
    light_client_hello(&lc, id, cseed, tc, r1, hello);
    if (light_hello_id(hello, got) != 0 || memcmp(got, id, LIGHT_ID)) return -2;
    *src = light_server(hello, sseed, ts, r2, reply, s);
    if (*src < 0) return -3;
    return light_client_finish(&lc, reply, c, off);
}

/* seal msg from one end and open it at the other */
static int pass(LightSession *from, LightSession *to, const char *msg)
{
    uint8_t rec[LIGHT_LEN + 256 + LIGHT_TAG]; size_t n = strlen(msg);
    memcpy(rec + LIGHT_LEN, msg, n); light_seal(&from->send, rec, n);
    if (light_record_len(rec) != (long)n) return -1;
    if (light_open(&to->recv, rec, n) != 0) return -1;
    return memcmp(rec + LIGHT_LEN, msg, n) != 0;
}

static void handshake(void)
{
    uint8_t seed[32], other[32], rec[2][LIGHT_LEN + 3 + LIGHT_TAG], copy[sizeof rec[0]];
    LightSession c, s; long long off = 0; int src = 0; uint64_t now = 1800000000;
    rnd(seed, 32); rnd(other, 32);

    check(shake(seed, seed, now, now, &c, &s, &off, &src) == 0 && src == 0 && off == 0, "a good handshake");
    check(pass(&c, &s, "up") == 0 && pass(&s, &c, "down") == 0 && pass(&c, &s, "") == 0 && pass(&s, &c, "again") == 0, "records both ways");
    check(shake(seed, other, now, now, &c, &s, &off, &src) == -1, "a server with another seed is refused by the client");
    {   /* and the client with another seed cannot make a record the server opens */
        LightSession c2, s2; shake(seed, seed, now, now, &c2, &s2, &off, &src);
        shake(seed, other, now, now, &c, &s, &off, &src);
        check(pass(&c2, &s, "forged") != 0, "a record from another session is refused");
    }
    check(shake(seed, seed, now, now + LIGHT_STEP_S, &c, &s, &off, &src) == 0 && src == 0, "a clock one step off is accepted");
    check(shake(seed, seed, now + LIGHT_STEP_S, now, &c, &s, &off, &src) == 0 && src == 0, "and one step the other way");
    check(shake(seed, seed, now, now + 5 * LIGHT_STEP_S, &c, &s, &off, &src) == 1 && src == 1 && off == 5 * LIGHT_STEP_S, "a slow clock is refused and the difference told");
    check(shake(seed, seed, now + 600, now, &c, &s, &off, &src) == 1 && src == 1 && off == -600, "a fast clock likewise");

    shake(seed, seed, now, now, &c, &s, &off, &src);
    for (int i = 0; i < 2; i++) { memcpy(rec[i] + LIGHT_LEN, "buy", 3); light_seal(&c.send, rec[i], 3); }
    memcpy(copy, rec[1], sizeof copy);
    check(light_open(&s.recv, copy, 3) != 0, "a record out of order is refused");
    memcpy(copy, rec[0], sizeof copy);
    check(light_open(&s.recv, copy, 3) == 0, "the first record opens");
    memcpy(copy, rec[0], sizeof copy);
    check(light_open(&s.recv, copy, 3) != 0, "a repeated record is refused");
    for (size_t bit = 0; bit < sizeof copy * 8; bit++) {
        memcpy(copy, rec[1], sizeof copy); copy[bit / 8] ^= (uint8_t)(1 << bit % 8);
        if (light_record_len(copy) != 3) continue;                     /* a changed length: the reader waits for a record that does not come */
        if (light_open(&s.recv, copy, 3) == 0) { check(0, "a flipped bit is refused"); break; }
    }
    memcpy(copy, rec[1], sizeof copy);
    check(light_open(&s.recv, copy, 3) == 0 && !memcmp(copy + LIGHT_LEN, "buy", 3), "the second record still opens unchanged");
    { uint8_t big[4] = { 0xff, 0xff, 0xff, 0xff }; check(light_record_len(big) == -1, "an absurd length is refused"); }
    {   /* a public key of small order gives an all-zero secret */
        uint8_t hello[LIGHT_HELLO] = "CNDL", reply[LIGHT_REPLY], r[32];
        rnd(r, 32); hello[4] = LIGHT_VERSION;
        check(light_server(hello, seed, now, r, reply, &s) == -1, "an all-zero public key is refused");
        hello[4] = 2; check(light_server(hello, seed, now, r, reply, &s) == -1, "another version is refused");
    }
}

int main(void)
{
    primitives();
    handshake();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
