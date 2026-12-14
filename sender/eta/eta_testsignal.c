/* SPDX-License-Identifier: MIT */
#include "eta_testsignal.h"
#include <string.h>

#define PRE_MAGIC 0x5746u

/* Bytes per sample in container f, or 0 if f is not PCM. */
static unsigned width(eta_format f)
{
    switch (f) {
    case ETA_FMT_S16_LE:  return 2;
    case ETA_FMT_S24_3LE: return 3;
    case ETA_FMT_S24_LE:  return 4;
    case ETA_FMT_S32_LE:  return 4;
    case ETA_FMT_DSD_U32_BE:
    case ETA_FMT_DSD_U32_LE: return 4;   /* the signal's 32 bits as DSD words: not music, only for checking */
    default:              return 0;
    }
}

static unsigned depth(eta_format f) { return f == ETA_FMT_S16_LE ? 16 : f == ETA_FMT_S24_3LE || f == ETA_FMT_S24_LE ? 24 : 32; }

/* Store a left-aligned 32-bit value the way the converter would. */
static void put(eta_format f, uint8_t *p, uint32_t v)
{
    switch (f) {
    case ETA_FMT_S16_LE:  p[0] = v >> 16; p[1] = v >> 24; break;
    case ETA_FMT_S24_3LE: p[0] = v >> 8; p[1] = v >> 16; p[2] = v >> 24; break;
    case ETA_FMT_S24_LE:  p[0] = v >> 8; p[1] = v >> 16; p[2] = v >> 24; p[3] = (v >> 31) ? 0xff : 0; break;
    case ETA_FMT_DSD_U32_BE: p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; break;
    default:              p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; break;
    }
}

static uint32_t get(eta_format f, const uint8_t *p)
{
    switch (f) {
    case ETA_FMT_S16_LE:  return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 24;
    case ETA_FMT_S24_3LE:
    case ETA_FMT_S24_LE:  return (uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24;
    case ETA_FMT_DSD_U32_BE: return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    default:              return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    }
}

/* xorshift-multiply mix (splitmix64 finalizer). */
static uint32_t sample(const eta_ts *t, uint64_t index, uint32_t ch)
{
    uint64_t x = t->seed ^ ((index << 1 | ch) * 0x9E3779B97F4A7C15ull);
    x ^= x >> 30; x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27; x *= 0x94D049BB133111EBull;
    x ^= x >> 31;
    uint32_t mask = t->bits >= 32 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> t->bits);
    return (uint32_t)(x >> 32) & mask;
}

static void payload(const eta_ts *t, uint16_t w[16])
{
    memset(w, 0, 16 * sizeof w[0]);
    for (int i = 0; i < 4; i++) {
        w[i] = (uint16_t)(t->seed >> (16 * i));
        w[4 + i] = (uint16_t)(t->start >> (16 * i));
    }
    w[8] = t->bits;
}

static uint16_t checksum(const uint16_t w[16])
{
    uint16_t c = PRE_MAGIC;
    for (int i = 0; i < 15; i++) c = (uint16_t)((c << 1 | c >> 15) ^ w[i]);
    return c;
}

int eta_ts_fill(const eta_ts *t, eta_format f, uint64_t pos, uint32_t frames, uint8_t *buf)
{
    unsigned n = width(f);
    if (!n || (t->bits != 16 && t->bits != 24 && t->bits != 32) || t->bits > depth(f)) return -ETA_EFORMAT;
    uint16_t w[16];
    payload(t, w);
    w[15] = checksum(w);
    for (uint32_t i = 0; i < frames; i++, pos++, buf += 2 * n) {
        if (pos < ETA_TS_PREAMBLE) {
            put(f, buf, (uint32_t)(PRE_MAGIC ^ pos) << 16);
            put(f, buf + n, (uint32_t)w[pos % 16] << 16);
        } else {
            uint64_t idx = t->start + (pos - ETA_TS_PREAMBLE);
            put(f, buf, sample(t, idx, 0));
            put(f, buf + n, sample(t, idx, 1));
        }
    }
    return 0;
}

int64_t eta_ts_sync(eta_ts_sync_state *s, eta_format f, const uint8_t *buf, uint32_t frames, eta_ts *out)
{
    unsigned n = width(f);
    if (!n) return -1;
    for (uint32_t i = 0; i < frames; i++, buf += 2 * n) {
        uint32_t l = get(f, buf), r = get(f, buf + n);
        uint32_t k = (l >> 16) ^ PRE_MAGIC;
        if ((l | r) & 0xFFFF || k >= ETA_TS_PREAMBLE) { s->have = 0; continue; }
        s->w[k % 16] = (uint16_t)(r >> 16);
        s->have |= (uint16_t)(1u << (k % 16));
        if (s->have != 0xFFFF || checksum(s->w) != s->w[15]) continue;
        eta_ts t = { 0, 0, (uint8_t)s->w[8] };
        for (int j = 0; j < 4; j++) {
            t.seed |= (uint64_t)s->w[j] << (16 * j);
            t.start |= (uint64_t)s->w[4 + j] << (16 * j);
        }
        if (s->w[8] > depth(f) || (t.bits != 16 && t.bits != 24 && t.bits != 32)) continue;
        *out = t;
        return (int64_t)i + (ETA_TS_PREAMBLE - k);
    }
    return -1;
}

uint32_t eta_ts_check(const eta_ts *t, eta_format f, uint64_t index, const uint8_t *buf, uint32_t frames,
                      eta_mismatch *first)
{
    unsigned n = width(f);
    uint32_t bad = 0;
    if (!n) return 2 * frames;   /* non-PCM never checks clean */
    for (uint32_t i = 0; i < frames; i++)
        for (uint32_t ch = 0; ch < 2; ch++) {
            uint8_t e[4];
            const uint8_t *g = buf + (2 * i + ch) * n;
            put(f, e, sample(t, index + i, ch));
            if (!memcmp(e, g, n)) continue;
            if (!bad++ && first) {
                *first = (eta_mismatch){ .index = index + i, .channel = ch };
                memcpy(first->expected, e, n);
                memcpy(first->got, g, n);
            }
        }
    return bad;
}
