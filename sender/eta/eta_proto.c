/* SPDX-License-Identifier: MIT */
#include "eta_proto.h"
#include <stdlib.h>
#include <string.h>

static int check_common(const uint8_t *buf, size_t len)
{
    if (len < 4 || buf[0] != ETA_MAGIC0 || buf[1] != ETA_MAGIC1) return -ETA_EMAGIC;
    if (buf[2] != ETA_VERSION) return -ETA_EVERSION;
    switch (buf[3]) {
    case ETA_T_AUDIO: case ETA_T_HELLO: case ETA_T_CAPS: case ETA_T_OPEN:
    case ETA_T_OPEN_OK: case ETA_T_CLOSE: case ETA_T_PROBE: case ETA_T_PROBE_OK: case ETA_T_SET: case ETA_T_SYNC:
    case ETA_T_STATUS: case ETA_T_ERROR:
        return 0;
    default:                       /* 0x00 reserved, NACK not used in v1 */
        return -ETA_ETYPE;
    }
}

int eta_audio_hdr_write(uint8_t *buf, const eta_audio_hdr *h)
{
    buf[0] = ETA_MAGIC0; buf[1] = ETA_MAGIC1; buf[2] = ETA_VERSION; buf[3] = ETA_T_AUDIO;
    eta_put16(buf + 4, h->generation);
    eta_put16(buf + 6, h->frames);
    eta_put32(buf + 8, h->seq);
    eta_put32(buf + 12, h->flags);
    eta_put64(buf + 16, h->pos);
    return ETA_AUDIO_HDR;
}

int eta_audio_hdr_read(const uint8_t *buf, size_t len, eta_audio_hdr *h)
{
    int r = check_common(buf, len);
    if (r) return r;
    if (buf[3] != ETA_T_AUDIO) return -ETA_ETYPE;
    if (len < ETA_AUDIO_HDR) return -ETA_ESHORT;
    h->generation = eta_get16(buf + 4);
    h->frames     = eta_get16(buf + 6);
    h->seq        = eta_get32(buf + 8);
    h->flags      = eta_get32(buf + 12);
    h->pos        = eta_get64(buf + 16);
    return 0;
}

int eta_ctrl_begin(uint8_t *buf, size_t cap, uint8_t type, uint16_t epoch)
{
    if (cap < ETA_CTRL_HDR) return -ETA_ESPACE;
    buf[0] = ETA_MAGIC0; buf[1] = ETA_MAGIC1; buf[2] = ETA_VERSION; buf[3] = type;
    eta_put16(buf + 4, epoch);
    eta_put16(buf + 6, 0);
    return 0;
}

int eta_ctrl_add_tlv(uint8_t *buf, size_t cap, uint8_t tag, const void *val, uint8_t len)
{
    size_t end = ETA_CTRL_HDR + eta_get16(buf + 6);
    if (end + 2 + len > cap || end + 2 + len - ETA_CTRL_HDR > 0xFFFF) return -ETA_ESPACE;
    buf[end] = tag;
    buf[end + 1] = len;
    if (len) {
        if (val) memcpy(buf + end + 2, val, len);
        else memset(buf + end + 2, 0, len);   /* PAD and COUNTERS-at-zero */
    }
    eta_put16(buf + 6, (uint16_t)(end + 2 + len - ETA_CTRL_HDR));
    return 0;
}

int eta_ctrl_finish(uint8_t *buf)
{
    return ETA_CTRL_HDR + eta_get16(buf + 6);
}

int eta_ctrl_hdr_read(const uint8_t *buf, size_t len, eta_ctrl_hdr *h)
{
    int r = check_common(buf, len);
    if (r) return r;
    if (buf[3] == ETA_T_AUDIO) return -ETA_ETYPE;
    if (len < ETA_CTRL_HDR) return -ETA_ESHORT;
    h->version = buf[2];
    h->type    = buf[3];
    h->epoch   = eta_get16(buf + 4);
    h->length  = eta_get16(buf + 6);
    if ((size_t)ETA_CTRL_HDR + h->length > len) return -ETA_ESHORT;
    return 0;
}

int eta_ctrl_next_tlv(const uint8_t *buf, size_t len, size_t *off,
                      uint8_t *tag, const uint8_t **val, uint8_t *vlen)
{
    size_t end = ETA_CTRL_HDR + eta_get16(buf + 6);
    if (end > len) return -ETA_ESHORT;
    if (*off >= end) return 0;
    if (*off + 2 > end || *off + 2 + buf[*off + 1] > end) return -ETA_ETLV;
    *tag  = buf[*off];
    *vlen = buf[*off + 1];
    *val  = buf + *off + 2;
    *off += 2 + (size_t)*vlen;
    return 1;
}

int eta_validate(const uint8_t *buf, size_t len, uint16_t bytes_per_frame)
{
    int r = check_common(buf, len);
    if (r) return r;
    if (buf[3] == ETA_T_AUDIO) {
        if (len < ETA_AUDIO_HDR) return -ETA_ESHORT;
        size_t real = ETA_AUDIO_HDR + (size_t)eta_get16(buf + 6) * bytes_per_frame;
        if (real > len) return -ETA_ESHORT;
        return (int)(bytes_per_frame ? real : ETA_AUDIO_HDR);
    }
    eta_ctrl_hdr h;
    if ((r = eta_ctrl_hdr_read(buf, len, &h))) return r;
    size_t off = ETA_CTRL_HDR;
    uint8_t tag, vlen;
    const uint8_t *val;
    while ((r = eta_ctrl_next_tlv(buf, len, &off, &tag, &val, &vlen)) > 0) {}
    if (r < 0) return r;
    return ETA_CTRL_HDR + h.length;
}

uint16_t eta_bytes_per_frame(eta_format f)
{
    switch (f) {
    case ETA_FMT_S16_LE:     return 4;
    case ETA_FMT_S24_3LE:    return 6;
    case ETA_FMT_S24_LE:
    case ETA_FMT_S32_LE:
    case ETA_FMT_DSD_U32_BE:
    case ETA_FMT_DSD_U32_LE: return 8;
    }
    return 0;
}

void eta_silence(eta_format f, uint8_t *buf, uint32_t frames)
{
    int dsd = (f == ETA_FMT_DSD_U32_BE || f == ETA_FMT_DSD_U32_LE);
    memset(buf, dsd ? 0x69 : 0x00, (size_t)frames * eta_bytes_per_frame(f));
}

int eta_tlv_index_build(const uint8_t *buf, size_t len, eta_tlv_index *t)
{
    memset(t->v, 0, sizeof t->v);
    size_t off = ETA_CTRL_HDR;
    uint8_t tag, vlen;
    const uint8_t *val;
    int r;
    while ((r = eta_ctrl_next_tlv(buf, len, &off, &tag, &val, &vlen)) > 0) {
        t->v[tag] = val;
        t->n[tag] = vlen;
    }
    return r;
}

int eta_tlv_join(const uint8_t *buf, size_t len, uint8_t tag, uint8_t *out, size_t cap)
{
    size_t off = ETA_CTRL_HDR, n = 0;
    uint8_t t, vlen;
    const uint8_t *val;
    int r;
    while ((r = eta_ctrl_next_tlv(buf, len, &off, &t, &val, &vlen)) > 0) {
        if (t != tag) continue;
        if (n + vlen > cap) return -ETA_ESPACE;
        memcpy(out + n, val, vlen);
        n += vlen;
    }
    return r < 0 ? r : (int)n;
}

void eta_devid_hex(const uint8_t id[ETA_DEVID_LEN], char out[2 * ETA_DEVID_LEN + 1])
{
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < ETA_DEVID_LEN; i++) { out[2 * i] = hx[id[i] >> 4]; out[2 * i + 1] = hx[id[i] & 15]; }
    out[2 * ETA_DEVID_LEN] = 0;
}

#if defined(__APPLE__)
#include <unistd.h>   /* gethostuuid */
#elif defined(__linux__)
#include <stdio.h>
#elif defined(_WIN32)
#include <windows.h>   /* RegGetValueA: the MachineGuid Windows sets at install */
#endif

/* ponytail: FNV-1a, not a cryptographic hash. The id only has to be the same for every sender on one
 * computer and not show the raw machine id on the wire; like DEVICE_ID it is not authentication (SPEC 14). */
int eta_host_id(uint8_t out[ETA_DEVID_LEN])
{
    char src[64] = "eta-host:";
    size_t n = strlen(src);
#if defined(__APPLE__)
    uint8_t u[16];
    struct timespec w = { 1, 0 };
    if (gethostuuid(u, &w)) return -1;
    memcpy(src + n, u, 16);
    n += 16;
#elif defined(__linux__)
    FILE *f = fopen("/etc/machine-id", "r");
    if (!f) return -1;
    size_t k = fread(src + n, 1, 32, f);
    fclose(f);
    if (k < 32) return -1;
    n += k;
#elif defined(_WIN32)
    char g[40];
    DWORD sz = sizeof g;   /* 36 characters and the NUL; the 64-bit view, also from a 32-bit build */
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Cryptography", "MachineGuid",
                     RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, NULL, g, &sz) != ERROR_SUCCESS || sz < 2) return -1;
    memcpy(src + n, g, sz - 1);
    n += sz - 1;
#else
    (void)n;
    return -1;
#endif
    for (int half = 0; half < 2; half++) {
        uint64_t x = half ? 0x84222325cbf29ce4ull : 0xcbf29ce484222325ull;
        for (size_t i = 0; i < n; i++) x = (x ^ (uint8_t)src[i]) * 0x100000001b3ull;
        for (int i = 0; i < 8; i++) out[half * 8 + i] = (uint8_t)(x >> (8 * i));
    }
    return 0;
}

uint32_t eta_buffer_parse(const char *ms)
{
    char *e;
    double v = strtod(ms, &e);
    if (e == ms || *e || !(v >= 0.25 && v <= 500)) return 0;
    uint32_t us = (uint32_t)(v * 1000 + 0.5);
    return us >= 10000 && us % 1000 ? 0 : us;
}

uint32_t eta_buffer_caps(const uint8_t *ms, uint8_t ms_len, const uint8_t *us, uint8_t us_len, uint32_t *smallest)
{
    *smallest = 10000;
    if (us && us_len == 8 && eta_get32(us) >= 250 && eta_get32(us) <= 500000 && eta_get32(us + 4) >= 250) {
        if (eta_get32(us + 4) < 10000) *smallest = eta_get32(us + 4);
        return eta_get32(us);
    }
    uint32_t v = ms && ms_len == 2 ? eta_get16(ms) : 0;
    return (v ? v : 50) * 1000;   /* the default without BUFFER_MS */
}

size_t eta_buffer_set(uint32_t us, uint8_t val[4], uint8_t *tag)
{
    *tag = us < 10000 ? ETA_TAG_BUFFER_US : ETA_TAG_BUFFER_MS;
    if (us < 10000) { eta_put32(val, us); return 4; }
    eta_put16(val, (uint16_t)(us / 1000));
    return 2;
}
