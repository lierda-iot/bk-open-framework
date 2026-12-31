/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Self-contained RFC 7748 X25519 (Curve25519 Montgomery ladder) for targets
 * where mbedTLS disables MBEDTLS_ECP_DP_CURVE25519_ENABLED (e.g. BK7259).
 * Algorithm follows TweetNaCl's public-domain crypto_scalarmult.
 */
#ifndef AIRPLAY_X25519_H
#define AIRPLAY_X25519_H

#include <stdint.h>
#include <string.h>

typedef int64_t airplay_x25519_gf[16];

static void airplay_x25519_car25519(airplay_x25519_gf o)
{
    int64_t c;
    for (int i = 0; i < 16; ++i) {
        o[i] += (1LL << 16);
        c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c << 16;
    }
}

static void airplay_x25519_sel25519(airplay_x25519_gf p, airplay_x25519_gf q, int b)
{
    int64_t t;
    int64_t c = ~(b - 1);
    for (int i = 0; i < 16; ++i) {
        t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void airplay_x25519_pack25519(uint8_t o[32], const airplay_x25519_gf n)
{
    airplay_x25519_gf m, t;
    for (int i = 0; i < 16; ++i) t[i] = n[i];
    airplay_x25519_car25519(t);
    airplay_x25519_car25519(t);
    airplay_x25519_car25519(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        airplay_x25519_sel25519(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i) {
        o[2 * i] = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

static void airplay_x25519_unpack25519(airplay_x25519_gf o, const uint8_t n[32])
{
    for (int i = 0; i < 16; ++i) {
        o[i] = (int64_t)n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    }
    o[15] &= 0x7fff;
}

static void airplay_x25519_A(airplay_x25519_gf o, const airplay_x25519_gf a, const airplay_x25519_gf b)
{
    for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i];
}

static void airplay_x25519_Z(airplay_x25519_gf o, const airplay_x25519_gf a, const airplay_x25519_gf b)
{
    for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i];
}

static void airplay_x25519_M(airplay_x25519_gf o, const airplay_x25519_gf a, const airplay_x25519_gf b)
{
    int64_t t[31];
    for (int i = 0; i < 31; ++i) t[i] = 0;
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; ++i) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; ++i) o[i] = t[i];
    airplay_x25519_car25519(o);
    airplay_x25519_car25519(o);
}

static void airplay_x25519_S(airplay_x25519_gf o, const airplay_x25519_gf a)
{
    airplay_x25519_M(o, a, a);
}

static void airplay_x25519_inv25519(airplay_x25519_gf o, const airplay_x25519_gf i)
{
    airplay_x25519_gf c;
    for (int a = 0; a < 16; ++a) c[a] = i[a];
    for (int a = 253; a >= 0; --a) {
        airplay_x25519_S(c, c);
        if (a != 2 && a != 4) airplay_x25519_M(c, c, i);
    }
    for (int a = 0; a < 16; ++a) o[a] = c[a];
}

static void airplay_x25519(uint8_t q[32], const uint8_t n[32], const uint8_t p[32])
{
    static const airplay_x25519_gf k_121665 = { 0xdb41, 1 };
    uint8_t z[32];
    int64_t x[80];
    airplay_x25519_gf a, b, c, d, e, f;

    memcpy(z, n, 32U);
    z[31] = (uint8_t)((z[31] & 127U) | 64U);
    z[0] &= 248U;

    airplay_x25519_unpack25519(x, p);
    for (int i = 0; i < 16; ++i) {
        b[i] = x[i];
        d[i] = a[i] = c[i] = 0;
    }
    a[0] = d[0] = 1;

    for (int i = 254; i >= 0; --i) {
        int r = (z[i >> 3] >> (i & 7)) & 1;
        airplay_x25519_sel25519(a, b, r);
        airplay_x25519_sel25519(c, d, r);
        airplay_x25519_A(e, a, c);
        airplay_x25519_Z(a, a, c);
        airplay_x25519_A(c, b, d);
        airplay_x25519_Z(b, b, d);
        airplay_x25519_S(d, e);
        airplay_x25519_S(f, a);
        airplay_x25519_M(a, c, a);
        airplay_x25519_M(c, b, e);
        airplay_x25519_A(e, a, c);
        airplay_x25519_Z(a, a, c);
        airplay_x25519_S(b, a);
        airplay_x25519_Z(c, d, f);
        airplay_x25519_M(a, c, k_121665);
        airplay_x25519_A(a, a, d);
        airplay_x25519_M(c, c, a);
        airplay_x25519_M(a, d, f);
        airplay_x25519_M(d, b, x);
        airplay_x25519_S(b, e);
        airplay_x25519_sel25519(a, b, r);
        airplay_x25519_sel25519(c, d, r);
    }
    for (int i = 0; i < 16; ++i) {
        x[i + 16] = a[i];
        x[i + 32] = c[i];
        x[i + 48] = b[i];
        x[i + 64] = d[i];
    }
    airplay_x25519_inv25519(x + 32, x + 32);
    airplay_x25519_M(x + 16, x + 16, x + 32);
    airplay_x25519_pack25519(q, x + 16);
}

static void airplay_x25519_base(uint8_t q[32], const uint8_t n[32])
{
    static const uint8_t k_base[32] = { 9 };
    airplay_x25519(q, n, k_base);
}

#endif /* AIRPLAY_X25519_H */
