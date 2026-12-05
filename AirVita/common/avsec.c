/*
 * AirVita - pairing and controller-packet security (see avsec.h)
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include "avsec.h"

static void mem_copy(uint8_t *d, const uint8_t *s, size_t n) { while (n--) *d++ = *s++; }
static void mem_zero(void *p, size_t n) { volatile uint8_t *d = p; while (n--) *d++ = 0; }

/* ------------------------------------------------------------------ */
/* SHA-256 (FIPS 180-4)                                                */
/* ------------------------------------------------------------------ */

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(uint32_t h[8], const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t) p[i * 4] << 24 | (uint32_t) p[i * 4 + 1] << 16 | (uint32_t) p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + S1 + ch + K256[i] + w[i];
        uint32_t S0 = ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + mj;
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

void avsec_sha256_init(avsec_sha256_t *c)
{
    static const uint32_t iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    for (int i = 0; i < 8; i++) c->h[i] = iv[i];
    c->len = 0;
    c->used = 0;
}

void avsec_sha256_update(avsec_sha256_t *c, const void *data, size_t n)
{
    const uint8_t *p = data;
    c->len += n;
    while (n) {
        size_t take = 64 - c->used;
        if (take > n) take = n;
        mem_copy(c->buf + c->used, p, take);
        c->used += (uint32_t) take;
        p += take;
        n -= take;
        if (c->used == 64) {
            sha256_block(c->h, c->buf);
            c->used = 0;
        }
    }
}

void avsec_sha256_final(avsec_sha256_t *c, uint8_t out[32])
{
    uint64_t bits = c->len * 8;
    uint8_t pad = 0x80;
    avsec_sha256_update(c, &pad, 1);
    pad = 0;
    while (c->used != 56) avsec_sha256_update(c, &pad, 1);
    uint8_t lenb[8];
    for (int i = 0; i < 8; i++) lenb[i] = (uint8_t) (bits >> (56 - 8 * i));
    avsec_sha256_update(c, lenb, 8);
    for (int i = 0; i < 8; i++) {
        out[i * 4] = (uint8_t) (c->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t) (c->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t) (c->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t) c->h[i];
    }
    mem_zero(c, sizeof(*c));
}

/* ------------------------------------------------------------------ */
/* HMAC-SHA256 (RFC 2104)                                              */
/* ------------------------------------------------------------------ */

void avsec_hmac2(const uint8_t *key, size_t key_len, const void *a, size_t an, const void *b, size_t bn,
                 uint8_t out[32])
{
    uint8_t k[64], pad[64], inner[32];
    avsec_sha256_t c;
    mem_zero(k, sizeof(k));
    if (key_len > 64) {
        avsec_sha256_init(&c);
        avsec_sha256_update(&c, key, key_len);
        avsec_sha256_final(&c, k);
    } else {
        mem_copy(k, key, key_len);
    }
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    avsec_sha256_init(&c);
    avsec_sha256_update(&c, pad, 64);
    if (a && an) avsec_sha256_update(&c, a, an);
    if (b && bn) avsec_sha256_update(&c, b, bn);
    avsec_sha256_final(&c, inner);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    avsec_sha256_init(&c);
    avsec_sha256_update(&c, pad, 64);
    avsec_sha256_update(&c, inner, 32);
    avsec_sha256_final(&c, out);
    mem_zero(k, sizeof(k));
    mem_zero(pad, sizeof(pad));
}

/* ------------------------------------------------------------------ */

static void labelled_hash(const char *label, size_t label_len, const uint8_t key[AVSEC_KEY_LEN], uint8_t out[32])
{
    avsec_sha256_t c;
    avsec_sha256_init(&c);
    avsec_sha256_update(&c, label, label_len);
    avsec_sha256_update(&c, key, AVSEC_KEY_LEN);
    avsec_sha256_final(&c, out);
}

void avsec_id(const uint8_t key[AVSEC_KEY_LEN], uint8_t id[AVSEC_ID_LEN])
{
    uint8_t h[32];
    labelled_hash("AirVita-id", 10, key, h);
    mem_copy(id, h, AVSEC_ID_LEN);
}

uint32_t avsec_code(const uint8_t key[AVSEC_KEY_LEN])
{
    uint8_t h[32];
    labelled_hash("AirVita-code", 12, key, h);
    uint32_t v = (uint32_t) h[0] << 24 | (uint32_t) h[1] << 16 | (uint32_t) h[2] << 8 | h[3];
    return v % 1000000u;
}

void avsec_auth(const uint8_t key[AVSEC_KEY_LEN], const uint8_t nonce[AVSEC_NONCE_LEN], uint8_t out[AVSEC_AUTH_LEN])
{
    uint8_t h[32];
    avsec_hmac2(key, AVSEC_KEY_LEN, "AirVita-auth", 12, nonce, AVSEC_NONCE_LEN, h);
    mem_copy(out, h, AVSEC_AUTH_LEN);
}

void avsec_packet_sign(const uint8_t key[AVSEC_KEY_LEN], uint8_t packet[AVSEC_PACKET_LEN])
{
    uint8_t h[32];
    avsec_hmac2(key, AVSEC_KEY_LEN, packet, 32, 0, 0, h);
    mem_copy(packet + 32, h, AVSEC_MAC_LEN);
}

int avsec_packet_check(const uint8_t key[AVSEC_KEY_LEN], const uint8_t packet[AVSEC_PACKET_LEN])
{
    uint8_t h[32];
    avsec_hmac2(key, AVSEC_KEY_LEN, packet, 32, 0, 0, h);
    return avsec_equal(h, packet + 32, AVSEC_MAC_LEN);
}

int avsec_replay_accept(avsec_replay_t *r, uint32_t session, uint32_t seq)
{
    if (r->have && session == r->session) {
        if ((int32_t) (seq - r->seq) <= 0) return 0;
        r->seq = seq;
        return 1;
    }
    for (int i = 0; i < 8; i++)
        if (r->recent[i] == session && session) return 0;   /* an older session: replay */
    if (r->have) {
        r->recent[r->recent_next] = r->session;
        r->recent_next = (r->recent_next + 1) & 7;
    }
    r->have = 1;
    r->session = session;
    r->seq = seq;
    return 1;
}

int avsec_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= (uint8_t) (a[i] ^ b[i]);
    return d == 0;
}

void avsec_hex(const uint8_t *in, size_t n, char *out)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2] = digits[in[i] >> 4];
        out[i * 2 + 1] = digits[in[i] & 15];
    }
    out[n * 2] = 0;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int avsec_unhex(const char *in, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        int hi = hexval(in[i * 2]);
        int lo = hi < 0 ? -1 : hexval(in[i * 2 + 1]);
        if (hi < 0 || lo < 0) return -1;
        out[i] = (uint8_t) (hi << 4 | lo);
    }
    return 0;
}
