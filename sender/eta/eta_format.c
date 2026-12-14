/* SPDX-License-Identifier: MIT */
#include "eta_format.h"
#include <string.h>

/* Preference table, design "Choosing the wire format". 0-terminated. */
static const uint8_t pref[][5] = {
    [ETA_PHYS_S16]   = { ETA_FMT_S16_LE, ETA_FMT_S32_LE, ETA_FMT_S24_3LE, 0 },
    [ETA_PHYS_S24_3] = { ETA_FMT_S32_LE, ETA_FMT_S24_3LE, ETA_FMT_S24_LE, 0 },
    [ETA_PHYS_S24_4] = { ETA_FMT_S32_LE, ETA_FMT_S24_3LE, ETA_FMT_S24_LE, 0 },
    [ETA_PHYS_S32]   = { ETA_FMT_S32_LE, 0 },
    /* float: the DAC's widest integer format */
    [ETA_PHYS_F32]   = { ETA_FMT_S32_LE, ETA_FMT_S24_3LE, ETA_FMT_S24_LE, ETA_FMT_S16_LE, 0 },
    /* DSD only ever goes out as native DSD (DoP comes later): either byte order is the same bits */
    [ETA_PHYS_DSD32] = { ETA_FMT_DSD_U32_BE, ETA_FMT_DSD_U32_LE, 0 },
};

eta_format eta_choose_wire(eta_phys p, uint32_t rate, const eta_caps *caps)
{
    for (const uint8_t *f = pref[p]; *f; f++)
        for (uint32_t i = 0; i < caps->n; i++)
            if (caps->e[i].format == *f && caps->e[i].rate == rate) return (eta_format)*f;
    return (eta_format)0;
}

static int allowed(eta_phys p, eta_format w)
{
    for (const uint8_t *f = pref[p]; *f; f++) if (*f == w) return 1;
    return 0;
}

/* Float to 24-bit: scale, round to nearest, clip at full scale, NaN -> 0. No dither. */
static int32_t f32_to_s24(float x)
{
    float v = x * 8388608.0f;
    if (!(v == v)) return 0;
    if (v >= 8388607.0f) return 8388607;
    if (v <= -8388608.0f) return -8388608;
    return (int32_t)(v + (v >= 0 ? 0.5f : -0.5f));
}

/* Every sample goes through a left-justified 32-bit value: source bits at the
 * top, zeros below. Encoding then takes the top bits the wire format holds.
 * Shifts are on uint32_t so negative values are never shifted (UB). */
int eta_convert(eta_phys p, eta_format w, const uint8_t *in, uint8_t *out, uint32_t frames)
{
    if (!allowed(p, w)) return -ETA_EFORMAT;
    if (p == ETA_PHYS_DSD32) {   /* the same words; DSD_U32_LE has each word's bytes reversed */
        if (w == ETA_FMT_DSD_U32_BE) { memcpy(out, in, (size_t)frames * 8); return 0; }
        for (uint32_t i = 0; i < frames * 2; i++) eta_put32(out + 4 * i, (uint32_t)in[4 * i] << 24 | (uint32_t)in[4 * i + 1] << 16 | (uint32_t)in[4 * i + 2] << 8 | in[4 * i + 3]);
        return 0;
    }
    if ((p == ETA_PHYS_S16 && w == ETA_FMT_S16_LE) || (p == ETA_PHYS_S32 && w == ETA_FMT_S32_LE) ||
        (p == ETA_PHYS_S24_3 && w == ETA_FMT_S24_3LE)) {
        memcpy(out, in, (size_t)frames * eta_bytes_per_frame(w));
        return 0;
    }
    for (uint32_t i = 0; i < frames * 2; i++) {
        uint32_t l;   /* left-justified */
        switch (p) {
        case ETA_PHYS_S16:   l = (uint32_t)eta_get16(in + 2 * i) << 16; break;
        case ETA_PHYS_S24_3: l = ((uint32_t)in[3 * i] << 8) | ((uint32_t)in[3 * i + 1] << 16) | ((uint32_t)in[3 * i + 2] << 24); break;
        case ETA_PHYS_S24_4: l = eta_get32(in + 4 * i) << 8; break;   /* top byte ignored */
        case ETA_PHYS_S32:   l = eta_get32(in + 4 * i); break;
        case ETA_PHYS_F32: {
            float f;
            memcpy(&f, in + 4 * i, 4);
            l = (uint32_t)f32_to_s24(f) << 8;
            break;
        }
        default: return -ETA_EFORMAT;
        }
        switch (w) {
        case ETA_FMT_S16_LE:  eta_put16(out + 2 * i, (uint16_t)(l >> 16)); break;
        case ETA_FMT_S24_3LE: out[3 * i] = (uint8_t)(l >> 8); out[3 * i + 1] = (uint8_t)(l >> 16); out[3 * i + 2] = (uint8_t)(l >> 24); break;
        case ETA_FMT_S24_LE:  eta_put32(out + 4 * i, (l >> 8) | ((l & 0x80000000u) ? 0xFF000000u : 0)); break;
        case ETA_FMT_S32_LE:  eta_put32(out + 4 * i, l); break;
        default: return -ETA_EFORMAT;
        }
    }
    return 0;
}
