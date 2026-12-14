/* Wire format choice and sample conversion (design: Sample formats and bit-perfect).
 * SPDX-License-Identifier: MIT
 *
 * The receiver never converts; etad turns the plug-in's physical format into
 * a format the DAC listed in CAPS. Integer paths preserve values exactly,
 * padding with zero bits when the DAC's container is wider. */
#ifndef ETA_FORMAT_H
#define ETA_FORMAT_H

#include <stdint.h>
#include "eta_proto.h"

/* Plug-in physical formats, stereo interleaved, little-endian (Apple Silicon). */
typedef enum {
    ETA_PHYS_S16,      /* 16-bit */
    ETA_PHYS_S24_3,    /* 24-bit packed in 3 bytes */
    ETA_PHYS_S24_4,    /* 24-bit low-aligned in 4 bytes */
    ETA_PHYS_S32,      /* 32-bit */
    ETA_PHYS_F32,      /* float, mixable: not bit-perfect */
    ETA_PHYS_DSD32,    /* native DSD: per channel a 32-bit word, oldest bit in the MSB, stored big-endian (= DSD_U32_BE) */
} eta_phys;

#define ETA_CAPS_MAX 64
typedef struct { uint8_t format; uint32_t rate; } eta_cap_entry;
typedef struct { uint32_t n; eta_cap_entry e[ETA_CAPS_MAX]; } eta_caps;

/* First format in the preference table that the DAC lists at `rate`, or 0 if none. */
eta_format eta_choose_wire(eta_phys p, uint32_t rate, const eta_caps *caps);

/* Convert `frames` stereo frames. Returns 0, or -ETA_EFORMAT for a pair the
 * preference table never chooses (which would lose bits). */
int eta_convert(eta_phys p, eta_format w, const uint8_t *in, uint8_t *out, uint32_t frames);

#endif
