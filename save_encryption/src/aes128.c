/* aes128.c -- AES-128 single blocks (FIPS-197), portable C.
 * MIT License, Copyright (c) 2026 zmbkilla. */
#include "aes128.h"

static uint8_t S[256], SI[256];
static uint32_t TE[4][256], TD[4][256];
static int g_ready;

static uint8_t xt(uint8_t a) { return (uint8_t)((a << 1) ^ (a & 0x80 ? 0x1B : 0)); }

/* Multiplies two bytes in GF(2^8). */
static uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        a = xt(a);
        b >>= 1;
    }
    return r;
}

static uint8_t rotl8(uint8_t v, int n) { return (uint8_t)((v << n) | (v >> (8 - n))); }

/* Packs four bytes into a word. */
static uint32_t col(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    return (uint32_t)a | (uint32_t)b << 8 | (uint32_t)c << 16 | (uint32_t)d << 24;
}

/* Builds the AES tables. */
static void make_tables(void) {
    uint8_t ex[256], lg[256];
    uint8_t p = 1;
    for (int i = 0; i < 255; i++) {
        ex[i] = p;
        lg[p] = (uint8_t)i;
        p = (uint8_t)(p ^ xt(p));
    }
    for (int x = 0; x < 256; x++) {
        const uint8_t inv = x ? ex[(255 - lg[x]) % 255] : 0;
        const uint8_t s = (uint8_t)(inv ^ rotl8(inv, 1) ^ rotl8(inv, 2) ^ rotl8(inv, 3) ^ rotl8(inv, 4) ^ 0x63);
        S[x] = s;
        SI[s] = (uint8_t)x;
    }
    for (int x = 0; x < 256; x++) {
        const uint8_t s = S[x], s2 = gmul(s, 2), s3 = gmul(s, 3);
        TE[0][x] = col(s2, s, s, s3);
        TE[1][x] = col(s3, s2, s, s);
        TE[2][x] = col(s, s3, s2, s);
        TE[3][x] = col(s, s, s3, s2);
        const uint8_t i = SI[x], i9 = gmul(i, 9), ib = gmul(i, 11), id = gmul(i, 13), ie = gmul(i, 14);
        TD[0][x] = col(ie, i9, id, ib);
        TD[1][x] = col(ib, ie, i9, id);
        TD[2][x] = col(id, ib, ie, i9);
        TD[3][x] = col(i9, id, ib, ie);
    }
    g_ready = 1;
}

static uint32_t load32(const uint8_t *b) { return col(b[0], b[1], b[2], b[3]); }

/* Stores a word as four bytes. */
static void store32(uint8_t *b, uint32_t w) {
    b[0] = (uint8_t)w; b[1] = (uint8_t)(w >> 8); b[2] = (uint8_t)(w >> 16); b[3] = (uint8_t)(w >> 24);
}

/* Runs the S-box on each byte of a word. */
static uint32_t sub_word(uint32_t w) {
    return col(S[w & 0xFF], S[(w >> 8) & 0xFF], S[(w >> 16) & 0xFF], S[w >> 24]);
}

/* Inverse MixColumns on one word. */
static uint32_t inv_mix(uint32_t w) {
    return TD[0][S[w & 0xFF]] ^ TD[1][S[(w >> 8) & 0xFF]] ^ TD[2][S[(w >> 16) & 0xFF]] ^ TD[3][S[w >> 24]];
}

/* Expands a key for encryption and decryption. */
void aes128_init(aes128_ctx *c, const uint8_t key[16]) {
    if (!g_ready) make_tables();
    for (int i = 0; i < 4; i++) c->ek[i] = load32(key + 4 * i);
    uint8_t rcon = 1;
    for (int i = 4; i < 44; i++) {
        uint32_t t = c->ek[i - 1];
        if (i % 4 == 0) {
            t = sub_word(t >> 8 | t << 24) ^ rcon;
            rcon = xt(rcon);
        }
        c->ek[i] = c->ek[i - 4] ^ t;
    }
    for (int r = 0; r <= 10; r++)
        for (int j = 0; j < 4; j++) {
            const uint32_t w = c->ek[4 * (10 - r) + j];
            c->dk[4 * r + j] = (r == 0 || r == 10) ? w : inv_mix(w);
        }
}

#define B0(w) ((w) & 0xFF)
#define B1(w) (((w) >> 8) & 0xFF)
#define B2(w) (((w) >> 16) & 0xFF)
#define B3(w) ((w) >> 24)

/* Encrypts one block. */
void aes128_encrypt(const aes128_ctx *c, const uint8_t in[16], uint8_t out[16]) {
    const uint32_t *k = c->ek;
    uint32_t s0 = load32(in) ^ k[0], s1 = load32(in + 4) ^ k[1], s2 = load32(in + 8) ^ k[2], s3 = load32(in + 12) ^ k[3];
    for (int r = 1; r < 10; r++) {
        k += 4;
        const uint32_t t0 = TE[0][B0(s0)] ^ TE[1][B1(s1)] ^ TE[2][B2(s2)] ^ TE[3][B3(s3)] ^ k[0];
        const uint32_t t1 = TE[0][B0(s1)] ^ TE[1][B1(s2)] ^ TE[2][B2(s3)] ^ TE[3][B3(s0)] ^ k[1];
        const uint32_t t2 = TE[0][B0(s2)] ^ TE[1][B1(s3)] ^ TE[2][B2(s0)] ^ TE[3][B3(s1)] ^ k[2];
        const uint32_t t3 = TE[0][B0(s3)] ^ TE[1][B1(s0)] ^ TE[2][B2(s1)] ^ TE[3][B3(s2)] ^ k[3];
        s0 = t0; s1 = t1; s2 = t2; s3 = t3;
    }
    k += 4;
    store32(out, col(S[B0(s0)], S[B1(s1)], S[B2(s2)], S[B3(s3)]) ^ k[0]);
    store32(out + 4, col(S[B0(s1)], S[B1(s2)], S[B2(s3)], S[B3(s0)]) ^ k[1]);
    store32(out + 8, col(S[B0(s2)], S[B1(s3)], S[B2(s0)], S[B3(s1)]) ^ k[2]);
    store32(out + 12, col(S[B0(s3)], S[B1(s0)], S[B2(s1)], S[B3(s2)]) ^ k[3]);
}

/* Decrypts one block. */
void aes128_decrypt(const aes128_ctx *c, const uint8_t in[16], uint8_t out[16]) {
    const uint32_t *k = c->dk;
    uint32_t s0 = load32(in) ^ k[0], s1 = load32(in + 4) ^ k[1], s2 = load32(in + 8) ^ k[2], s3 = load32(in + 12) ^ k[3];
    for (int r = 1; r < 10; r++) {
        k += 4;
        const uint32_t t0 = TD[0][B0(s0)] ^ TD[1][B1(s3)] ^ TD[2][B2(s2)] ^ TD[3][B3(s1)] ^ k[0];
        const uint32_t t1 = TD[0][B0(s1)] ^ TD[1][B1(s0)] ^ TD[2][B2(s3)] ^ TD[3][B3(s2)] ^ k[1];
        const uint32_t t2 = TD[0][B0(s2)] ^ TD[1][B1(s1)] ^ TD[2][B2(s0)] ^ TD[3][B3(s3)] ^ k[2];
        const uint32_t t3 = TD[0][B0(s3)] ^ TD[1][B1(s2)] ^ TD[2][B2(s1)] ^ TD[3][B3(s0)] ^ k[3];
        s0 = t0; s1 = t1; s2 = t2; s3 = t3;
    }
    k += 4;
    store32(out, col(SI[B0(s0)], SI[B1(s3)], SI[B2(s2)], SI[B3(s1)]) ^ k[0]);
    store32(out + 4, col(SI[B0(s1)], SI[B1(s0)], SI[B2(s3)], SI[B3(s2)]) ^ k[1]);
    store32(out + 8, col(SI[B0(s2)], SI[B1(s1)], SI[B2(s0)], SI[B3(s3)]) ^ k[2]);
    store32(out + 12, col(SI[B0(s3)], SI[B1(s2)], SI[B2(s1)], SI[B3(s0)]) ^ k[3]);
}
