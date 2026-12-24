/* BAE Player's real-time audio callback and its C interface for Swift. SPDX-License-Identifier: MPL-2.0
 * Design: docs/designs/eta-bae.md, "Audio callback" and "Who frees a build".
 * No _Atomic in this header: Swift can't import it. */
#ifndef BAE_IO_H
#define BAE_IO_H

#include <CoreAudio/CoreAudio.h>
#include <stdint.h>
#include "bae_ffi.h"

typedef struct bae_io bae_io;         /* opaque */
typedef struct bae_build bae_build;   /* opaque: a Dsp and the rate it was built for */
typedef struct { uint64_t buffers; double avg_ns, max_ns, period_ns; float guard_db_max, in_peak; } bae_io_stats;

bae_io    *bae_io_create(uint32_t max_frames);
void       bae_io_destroy(bae_io *io);                     /* only after AudioDeviceStop: frees every build */
bae_build *bae_build_new(float fs, const bae_settings *s, const bae_ir *ir);  /* ir: for Convolution, or NULL. NULL if s is invalid; allocates (main thread) */
void       bae_build_free(bae_build *b);
bae_build *bae_io_publish(bae_io *io, bae_build *b);        /* returns a build the callback hadn't taken; caller frees */
bae_build *bae_io_take_retired(bae_io *io);                 /* caller frees; NULL if none */
void       bae_io_set_rate(bae_io *io, uint32_t fs);
void       bae_io_set_on(bae_io *io, int on);               /* the Tone switch: fades wet in or out over 20 ms */
/* New settings for the running builds, picked up at the next callback (bae_dsp_set: no rebuild, 30 ms glides). */
void       bae_io_set_settings(bae_io *io, const bae_settings *s);
/* For baed's status: settings the callback took, the DSP refused, and that arrived with no build to apply to. */
void       bae_io_settings_counts(const bae_io *io, uint32_t out[3]);
uint32_t   bae_io_active_os(const bae_io *io);   /* tests: log2 of the oversampling the running build was made with; 99 without one */
int        bae_io_faded_out(const bae_io *io);
void       bae_io_read_stats(bae_io *io, bae_io_stats *out, int reset_max);
OSStatus   bae_io_proc(AudioObjectID dev, const AudioTimeStamp *now, const AudioBufferList *in, const AudioTimeStamp *in_time,
                       AudioBufferList *out, const AudioTimeStamp *out_time, void *io);
/* bae_io_proc as Core Audio's AudioDeviceIOProc type, for Swift (whose nullability rules differ from C's). */
AudioDeviceIOProc bae_io_proc_ptr(void);

/* Helpers for the main thread (not real-time). */
void bae_settings_set_name(bae_settings *s, const char *utf8);
void bae_settings_get_name(const bae_settings *s, char *out, size_t len);
/* Harmonic levels (2nd to 6th, % of the tone) that s's Harmonics stage adds to a full-scale 1 kHz tone. */
void bae_harmonics_percent(const bae_settings *s, float out[5]);

#endif
