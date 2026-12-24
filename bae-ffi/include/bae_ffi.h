// SPDX-License-Identifier: MPL-2.0
// eta-bae: the C interface to bae-ffi (BAE's DSP and preset links).
// Hand-written: keep in step with src/lib.rs. The size check below and the Rust test
// struct_size_matches_header catch a mismatch.
#ifndef BAE_FFI_H
#define BAE_FFI_H

#include <stddef.h>
#include <stdint.h>

#define BAE_NAME_BYTES    161  /* 40 UTF-16 units of UTF-8, plus NUL */
#define BAE_SETTINGS_SIZE 272
#define BAE_OS_AUTO       255  /* oversampling chosen by rate */

enum { BAE_HARM_OFF = 0, BAE_HARM_TUBE = 1, BAE_HARM_CUSTOM = 2, BAE_HARM_SAT = 3 };
enum { BAE_TUBE_300B = 0, BAE_TUBE_845 = 1, BAE_TUBE_6SN7 = 2, BAE_TUBE_12AU7 = 3, BAE_TUBE_TAPE = 4, BAE_TUBE_VINYL = 5 };
enum { BAE_SAT_SOFT = 0, BAE_SAT_HARD = 1, BAE_SAT_ASYM = 2, BAE_SAT_GENTLE = 3 };
enum { BAE_FEED_OFF = 0, BAE_FEED_LIGHT = 1, BAE_FEED_MEDIUM = 2, BAE_FEED_STRONG = 3,
       BAE_FEED_CUSTOM = 4, BAE_FEED_MONO = 5, BAE_FEED_RESISTOR = 6 };

typedef struct {
    float   gain_db;
    uint8_t bmode;              /* 0 off, 1 on */
    float   bmode_hz;
    float   bmode_db;
    uint8_t harm_kind;          /* BAE_HARM_* */
    uint8_t harm_index;         /* BAE_TUBE_* */
    uint8_t sat;                /* BAE_SAT_* */
    float   drive_db;
    float   mix;                /* 0..1 */
    float   hp_hz;
    float   levels[5];
    float   phases[5];          /* each 1 or -1 */
    uint8_t feed;               /* BAE_FEED_* */
    float   feed_db;
    float   feed_hz;
    float   feed_us;
    float   feed_res;
    float   feed_src;
    uint8_t guard;              /* 0 off, 1 limiter */
    uint8_t os;                 /* log2 oversampling 0..4 (1x..16x), or BAE_OS_AUTO; not in preset links */
    char    name[BAE_NAME_BYTES]; /* NUL-terminated UTF-8 */
    uint8_t bell;               /* B-Mode's mode: 0 the shelf, 1 the notch (added in 0.2, after name) */
    float   bell_hz;            /* 10..40000 */
    float   bell_db;            /* -10..10 */
    float   bell_q;             /* 0.1..20 */
} bae_settings;

_Static_assert(sizeof(bae_settings) == BAE_SETTINGS_SIZE, "bae_settings out of step with src/lib.rs");

typedef struct Dsp Dsp; /* opaque */

/* A Dsp for fs with settings s, or NULL if s is invalid. Allocates: not on the real-time thread. */
Dsp  *bae_dsp_new(float fs, const bae_settings *s);
/* Applies new settings to a running Dsp without allocating (changes glide over 30 ms). 0, or -1 if s
   is invalid. fs must be the rate d was built for. Real-time safe. */
int32_t bae_dsp_set(Dsp *d, float fs, const bae_settings *s);
/* Processes frames samples of left and right in place. Real-time safe. */
void  bae_dsp_process(Dsp *d, float *left, float *right, uint32_t frames);
/* The peak guard's current gain reduction in dB. */
float bae_dsp_guard_db(const Dsp *d);
/* Frees a Dsp. Not on the real-time thread. */
void  bae_dsp_free(Dsp *d);

/* log2 of the oversampling factor used at fs: 3 below 88.2 kHz, 2 below 176.4 kHz, 1 below 352.8 kHz, else 0. */
uint32_t bae_os_for_rate(uint32_t fs);
uint32_t bae_dsp_os(const Dsp *d);   /* log2 of the oversampling d was built with */
uint32_t bae_os_used(uint32_t fs, uint8_t os);   /* log2 of what runs: os (or Auto) at fs, capped to what a Mac can do */
/* A tube table's (BAE_TUBE_*) 2nd-6th harmonics at full swing: levels (dB below the tone) and phases
   (+1/-1 against harmonics.js's signs). Custom starts from these. 0, or -1 for a bad index. */
int32_t bae_tube_model(uint8_t tube, float levels[5], float phases[5]);
/* The link defaults (bae/preset.js). */
void  bae_settings_default(bae_settings *out);

/* 0 ok; 1 ok with warnings ("; "-separated in msg); -1 rejected (the reason in msg). */
int32_t bae_preset_parse(const char *text, bae_settings *out, char *msg, size_t msg_len);
/* Bytes written without the NUL, or -1 if s is invalid or out is too small. */
int32_t bae_preset_format(const bae_settings *s, char *out, size_t out_len);

#endif
