// SPDX-License-Identifier: MPL-2.0
// eta-bae: the C interface to bae-ffi (BAE's DSP and preset links).
// Hand-written: keep in step with src/lib.rs. The size check below and the Rust test
// struct_size_matches_header catch a mismatch.
#ifndef BAE_FFI_H
#define BAE_FFI_H

#include <stddef.h>
#include <stdint.h>

#define BAE_NAME_BYTES    161  /* 40 UTF-16 units of UTF-8, plus NUL */
#define BAE_SETTINGS_SIZE 336
#define BAE_OS_AUTO       255  /* oversampling chosen by rate */

enum { BAE_HARM_OFF = 0, BAE_HARM_TUBE = 1 };
enum { BAE_TUBE_300B = 0, BAE_TUBE_845 = 1, BAE_TUBE_6SN7 = 2, BAE_TUBE_12AU7 = 3, BAE_TUBE_TAPE = 4, BAE_TUBE_VINYL = 5 };
/* A Saturator band's shape; from BAE_SHAPE_TUBE on, the tubes in the order above. */
enum { BAE_SHAPE_OFF = 0, BAE_SHAPE_SOFT = 1, BAE_SHAPE_HARD = 2, BAE_SHAPE_ASYM = 3, BAE_SHAPE_GENTLE = 4, BAE_SHAPE_TUBE = 5 };
enum { BAE_STAGE_BMODE = 0, BAE_STAGE_HARMONICS = 1, BAE_STAGE_SATURATOR = 2, BAE_STAGE_CROSSFEED = 3, BAE_STAGE_CONVOLUTION = 4,
       BAE_STAGE_GAIN = 5, BAE_STAGE_GUARD = 6 };
enum { BAE_FEED_OFF = 0, BAE_FEED_LIGHT = 1, BAE_FEED_MEDIUM = 2, BAE_FEED_STRONG = 3,
       BAE_FEED_CUSTOM = 4, BAE_FEED_MONO = 5, BAE_FEED_RESISTOR = 6 };

typedef struct {
    float   gain_db;
    uint8_t bmode;              /* 0 off, 1 on */
    float   bmode_hz;
    float   bmode_db;
    uint8_t harm_kind;          /* BAE_HARM_* */
    uint8_t harm_index;         /* BAE_TUBE_* */
    uint8_t old_sat;            /* up to 0.3.5: bae_settings_upgrade reads it */
    float   drive_db;           /* 0..12 */
    float   mix;                /* 0..1 */
    float   old_hp_hz;          /* up to 0.3.5: bae_settings_upgrade reads it */
    float   gap[10];            /* custom harmonics up to 0.3.5 */
    uint8_t feed;               /* BAE_FEED_* */
    float   feed_db;
    float   feed_hz;
    float   feed_us;
    float   feed_res;
    float   feed_src;
    uint8_t guard;              /* 0 off, 1 limiter, 2 gain limit */
    uint8_t os;                 /* log2 oversampling 0..4 (1x..16x), or BAE_OS_AUTO, which baed always uses: the others are for tests */
    char    name[BAE_NAME_BYTES]; /* NUL-terminated UTF-8 */
    uint8_t bell;               /* B-Mode's mode: 0 the shelf, 1 the notch (added in 0.2, after name) */
    float   bell_hz;            /* 10..40000 */
    float   bell_db;            /* -10..10 */
    float   bell_q;             /* 0.1..20 */
    uint8_t sat_on;             /* the Saturator (from here on added in 0.4); bands: bass, mid, treble */
    uint8_t sat_through;        /* 0 stereo, 1 mid only, 2 side only */
    uint8_t band_shape[3];      /* BAE_SHAPE_* */
    uint8_t order[7];           /* BAE_STAGE_*, each once, as they run */
    float   band_drive[3];      /* 0..12 dB */
    float   band_mix[3];        /* 0..1 */
    float   xo[2];              /* 60..1000 and 1000..10000 Hz, the second at least twice the first */
    uint8_t conv_on;            /* Convolution (from here on added in 0.5), with the response given to bae_dsp_new_ir; not in preset links */
    uint8_t conv_channels;      /* 0 as in the file, 1 left to both, 2 right to both, 3 swapped */
    uint8_t conv_norm;          /* 0 as loud as in the file (12 dB louder than the sound at most), 1 normalized as in Chrome */
    float   conv_mix;           /* 0..1 */
    float   conv_trim;          /* -24..12 dB, on the wet sound */
    float   conv_delay;         /* 0..50 ms, of the wet sound */
    float   conv_length;        /* 0.1..1 of the response */
} bae_settings;

_Static_assert(sizeof(bae_settings) == BAE_SETTINGS_SIZE, "bae_settings out of step with src/lib.rs");

typedef struct Dsp Dsp; /* opaque */

/* A Dsp for fs with settings s, or NULL if s is invalid. Allocates: not on the real-time thread. */
Dsp  *bae_dsp_new(float fs, const bae_settings *s);
/* An impulse response from the bytes of a WAV file (mono or stereo, up to 10 s and 16 MB), or NULL and why in err. Any bytes are
   safe. Allocates, as the next two and bae_dsp_new_ir. */
#define BAE_IR_MAX_BYTES 16777216   /* 16 MB */
typedef struct Ir bae_ir; /* opaque */
bae_ir *bae_ir_parse(const uint8_t *wav, size_t len, char *err, size_t err_len);
void  bae_ir_info(const bae_ir *ir, char *out, size_t out_len);   /* "stereo · 48 kHz · 4096 samples (0.09 s)" */
void  bae_ir_free(bae_ir *ir);
/* bae_dsp_new with a response for Convolution (NULL: none), which it copies. With one the sound comes out up to 16 ms later. */
Dsp  *bae_dsp_new_ir(float fs, const bae_settings *s, const bae_ir *ir);
uint32_t bae_dsp_tail(const Dsp *d);   /* after this many samples of silence Convolution is silent too */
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
/* 1 if going from was to now takes a new Dsp (bae_dsp_set would leave that part as it was), else 0. */
int32_t bae_needs_build(const bae_settings *was, const bae_settings *now);
/* What band 0..2 of s adds to a full-scale tone: 2nd to 6th harmonic, in %. 0, or -1 if s is invalid. */
int32_t bae_band_percent(const bae_settings *s, uint32_t band, float out[5]);
/* Settings of 0.3.5 or before, their 272 bytes at the start of s and the rest at its defaults, made this version's as BAE for
   Chrome 5.3 does it. What changed for the ear: 1 a saturator moved to the Saturator, 2 custom harmonics went off,
   4 drive came down to +12 dB; 0 nothing. */
uint32_t bae_settings_upgrade(bae_settings *s);
/* The link defaults (bae/preset.js). */
void  bae_settings_default(bae_settings *out);

/* 0 ok; 1 ok with warnings ("; "-separated in msg); -1 rejected (the reason in msg). */
int32_t bae_preset_parse(const char *text, bae_settings *out, char *msg, size_t msg_len);
/* The app's own sound as it kept it, maybe with 0.3.5 or before: as bae_preset_parse, then bae_settings_upgrade (its answer in did). */
int32_t bae_saved_parse(const char *text, bae_settings *out, uint32_t *did);
/* Bytes written without the NUL, or -1 if s is invalid or out is too small. */
int32_t bae_preset_format(const bae_settings *s, char *out, size_t out_len);

#endif
