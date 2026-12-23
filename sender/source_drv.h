/* The ETA speaker driver as eta-send's source. SPDX-License-Identifier: MIT
 *
 * Windows plays into the driver's "Speakers (ETA)" device; eta-send
 * reads exactly what it played (windows/driver/Source/Inc/eta_drv.h) and sets
 * the device's clock offset to the DAC's, so nothing is dropped, repeated or
 * resampled. Exclusive-mode players get bit-perfect output; shared mode is
 * Windows' mix at the format chosen in Sound settings (bit-exact at 100%
 * volume when the source matches it). */
#ifndef SOURCE_DRV_H
#define SOURCE_DRV_H

#include <stdbool.h>
#include <stdint.h>
#include "eta_format.h"

typedef struct {
    uint32_t rate;
    eta_phys phys;
    bool known;        /* false until Windows has played to the device once */
    bool running;
} drv_format;

typedef struct {
    uint64_t silent, resyncs;   /* frames padded with silence; times the read point jumped */
    double level_ms;            /* audio the driver holds ahead of us */
} drv_stats;

/* Open the ETA speaker. Returns 0, or -1 with a message printed. */
int drv_open(void);

/* The device's current format. A change (another rate or format chosen in
 * Windows) means the stream has to be re-opened with the receiver. */
drv_format drv_get_format(void);

/* `frames` stereo frames in wire format `w`; missing audio becomes silence. `owed`: frames due
 * after these that the next calls will ask for (a late sender's backlog), so they are kept. */
void drv_read(eta_format w, uint8_t *out, uint32_t frames, uint32_t owed);

/* Make the device play at nominal * (1 + ppb / 1e9): the sender's DAC offset. */
void drv_set_ppb(int64_t ppb);

drv_stats drv_get_stats(void);

#endif
