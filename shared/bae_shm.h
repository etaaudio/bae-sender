/* The memory the BAE driver and baed share. SPDX-License-Identifier: MPL-2.0
 *
 * baed makes it and hands it to the driver over XPC (com.etaaudio.baed, "attach"), as etad does for
 * ETA's driver (ETA mac/Shared/eta_shm.h). The driver writes what apps play to BAE into the ring and
 * says its rate and whether IO runs; baed says how fast the driver's clock should run. */
#ifndef BAE_SHM_H
#define BAE_SHM_H

#include "ring.h"
#include <stdatomic.h>
#include <stdint.h>

#define BAE_SHM_MAGIC   0x42414531u   /* "BAE1" */
#define BAE_SHM_VERSION 1u
#define BAE_XPC_DRIVER  "com.etaaudio.baed"       /* the driver: "attach" -> "shmem" */
#define BAE_XPC_APP     "com.etaaudio.baed.app"   /* BAE Player: settings, tone, iface, unpair, status */
#define BAE_PPB_CAP     1000000                   /* +/-1000 ppm, far past any real DAC */

typedef struct {
    uint32_t magic, version;
    _Atomic uint32_t rate;      /* driver: the device's rate */
    _Atomic uint32_t running;   /* driver: apps are doing IO on BAE */
    _Atomic int64_t ppb;        /* baed: the clock runs at nominal * (1 + ppb / 1e9) */
    bae_ring ring;              /* driver writes, baed reads */
    _Atomic uint32_t standby;   /* baed: the sender is in standby; the device shows "BAE (standby)" (added last: an older driver ignores it) */
} bae_shm;

#endif
