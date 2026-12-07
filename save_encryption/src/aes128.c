/* aes128.c -- AES-128 single blocks, written from the standard (FIPS-197,
 * "Advanced Encryption Standard", NIST 2001): the S-box is computed from its
 * definition (multiplicative inverse in GF(2^8), then the affine transform),
 * not taken from a table. Byte-oriented and plain; speed is not a concern
 * for save files.
 * MIT License, Copyright (c) 2026 zmbkilla. */
#include "aes128.h"

#include <string.h>

static uint8_t SBOX[256], INV[256];
static int g_ready;

/* Multiplication by x (i.e. {02}) in GF(2^8) modulo x^8 + x^4 + x^3 + x + 1. */
static uint8_t xt(uint8_t a) { return (uint8_t)((a << 1) ^ (a & 0x80 ? 0x1B : 0)); }

static uint8_t mul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        a = xt(a);
        b >>= 1;
    }
    return r;
}

static uint8_t rotl8(uint8_t v, int n) { return (uint8_t)((v << n) | (v >> (8 - n))); }

static void make_tables(void) {
    for (int x = 0; x < 256; x++) {
        uint8_t inv = 0;                        /* {00} maps to {00} */
        if (x) for (int y = 1; y < 256; y++) if (mul((uint8_t)x, (uint8_t)y) == 1) { inv = (uint8_t)y; break; }
        /* the affine transform (FIPS-197 5.1.1): b ^ b<<<1 ^ b<<<2 ^ b<<<3 ^ b<<<4 ^ 0x63 */
        const uint8_t s = (uint8_t)(inv ^ rotl8(inv, 1) ^ rotl8(inv, 2) ^ rotl8(inv, 3) ^ rotl8(inv, 4) ^ 0x63);
        SBOX[x] = s;
        INV[s] = (uint8_t)x;
    }
    g_ready = 1;
}

void aes128_init(aes128_ctx *c, const uint8_t key[16]) {
    if (!g_ready) make_tables();
    memcpy(c->rk, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {         /* KeyExpansion (5.2), Nk = 4 */
        uint8_t t[4] = { c->rk[i - 4], c->rk[i - 3], c->rk[i - 2], c->rk[i - 1] };
        if (i % 16 == 0) {
            const uint8_t f = t[0];
            t[0] = (uint8_t)(SBOX[t[1]] ^ rcon);
            t[1] = SBOX[t[2]];
            t[2] = SBOX[t[3]];
            t[3] = SBOX[f];
            rcon = xt(rcon);
        }
        for (int j = 0; j < 4; j++) c->rk[i + j] = (uint8_t)(c->rk[i - 16 + j] ^ t[j]);
    }
}

/* The state is the 16 bytes in input order: column c is s[4c .. 4c+3]. */
static void add_key(uint8_t s[16], const uint8_t *k) { for (int i = 0; i < 16; i++) s[i] ^= k[i]; }

static void shift_rows(uint8_t s[16], int inverse) {
    uint8_t t[16];
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++) {
            const int from = inverse ? (c - r + 4) % 4 : (c + r) % 4;
            t[4 * c + r] = s[4 * from + r];
        }
    memcpy(s, t, 16);
}

static void mix_columns(uint8_t s[16], int inverse) {
    static const uint8_t F[4] = { 2, 3, 1, 1 }, I[4] = { 14, 11, 13, 9 };
    const uint8_t *m = inverse ? I : F;
    for (int c = 0; c < 4; c++) {
        uint8_t a[4], *col = s + 4 * c;
        memcpy(a, col, 4);
        for (int r = 0; r < 4; r++)
            col[r] = (uint8_t)(mul(a[0], m[(4 - r) % 4]) ^ mul(a[1], m[(5 - r) % 4]) ^
                               mul(a[2], m[(6 - r) % 4]) ^ mul(a[3], m[(7 - r) % 4]));
    }
}

void aes128_encrypt(const aes128_ctx *c, const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    memcpy(s, in, 16);
    add_key(s, c->rk);
    for (int round = 1; round <= 10; round++) {
        for (int i = 0; i < 16; i++) s[i] = SBOX[s[i]];
        shift_rows(s, 0);
        if (round < 10) mix_columns(s, 0);
        add_key(s, c->rk + 16 * round);
    }
    memcpy(out, s, 16);
}

void aes128_decrypt(const aes128_ctx *c, const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    memcpy(s, in, 16);
    add_key(s, c->rk + 160);
    for (int round = 9; round >= 0; round--) {
        shift_rows(s, 1);
        for (int i = 0; i < 16; i++) s[i] = INV[s[i]];
        add_key(s, c->rk + 16 * round);
        if (round > 0) mix_columns(s, 1);
    }
    memcpy(out, s, 16);
}
