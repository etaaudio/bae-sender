/* Every tuning constant in one place (design item 16).
 * SPDX-License-Identifier: MIT
 * ponytail: sender-thread timing constants (early-wake margin, time-constraint
 * period/computation/constraint, compute budget) get added with the sender
 * thread, once Milestone 0 has measured them. */
#ifndef ETA_TUNING_H
#define ETA_TUNING_H

/* Clock loop (design: Clock following). */
#define ETA_KP_PPM_PER_MS        28.0
#define ETA_KI_PPM_PER_MS_S      0.4
#define ETA_PPB_CAP              500000      /* ±500 ppm */
#define ETA_SLEW_PPB_PER_S       20000       /* 20 ppm/s */
#define ETA_LEVEL_AVG_N          10          /* STATUS reports averaged (1 s) */
#define ETA_RESUME_BAND_MS       20.0        /* integration resumes inside ±20 ms after an underrun */

/* Buffer levels. */
#define ETA_TARGET_MS            50          /* default buffer level; the receiver's buffer_ms overrides it (SPEC 1.4) */
#define ETA_BUFFER_MIN_MS        10          /* below ~30 needs a real-time receiver (busy mode, PREEMPT_RT) */
#define ETA_BUFFER_MAX_MS        500
#define ETA_ALSA_FILL_MS         20          /* queued to the DAC driver; less for small buffers: eta_alsa_fill_ms() */
#define ETA_LOW_LATENCY_MS       40          /* buffers below this use 1 ms ALSA periods */
#define ETA_START_MIN_MS         10          /* SPEC 8.1: never start below this */
#define ETA_RX_RING_MS           600         /* holds ETA_BUFFER_MAX_MS plus jitter */
#define ETA_MAC_RING_MS          250

/* Cycle. */
#define ETA_CYCLE_NS             500000
#define ETA_SEND_EARLY_WAKE_NS   50000       /* sleep to deadline - this, then spin. Provisional until M0(c) */

/* Timeouts. */
#define ETA_STATUS_TIMEOUT_NS    500000000ull   /* clock freezes */
#define ETA_RX_IDLE_TIMEOUT_NS   2000000000ull  /* SPEC 12.3 T_IDLE */
#define ETA_LIVENESS_GRACE_S     60

/* How much of a buffer level sits in the DAC driver's queue: 20 ms normally; for small
 * buffers half the level (at least 3 ms), so the rest still covers network jitter. */
static inline unsigned eta_alsa_fill_ms(unsigned buffer_ms)
{
    unsigned f = buffer_ms / 2;
    return f > ETA_ALSA_FILL_MS ? ETA_ALSA_FILL_MS : f < 3 ? 3 : f;
}

#endif
