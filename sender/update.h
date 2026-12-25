/* An update file from BAE to the paired receiver (SPEC 7.5). ETA's mac/Daemon/update.c, unchanged, does the steps;
 * update.c here keeps the run apart from the sender, which may start again meanwhile (the receiver restarts, and a
 * direct cable goes with it). SPDX-License-Identifier: MPL-2.0 */
#ifndef BAE_UPDATE_H
#define BAE_UPDATE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "eta_proto.h"
#include "eta_update.h"

/* The receiver as the sender's thread sees it now. */
typedef struct {
    bool ready, group, dac;            /* it answers; several play together; it has a DAC */
    uint8_t id[ETA_DEVID_LEN];
    char system[ETA_UPD_NAME], version[ETA_UPD_VER];   /* from its CAPS; empty: it can't be updated over the network */
    uint16_t epoch;
    uint32_t room, buffer_us;          /* bytes one message may have; what its buffer still plays */
} bae_rx;

/* The sender's thread. None of these waits: while bae_update_start has the run, they do nothing. */
void bae_update_seen(const bae_rx *rx);
size_t bae_update_next(uint64_t now, uint16_t epoch, const uint8_t id[ETA_DEVID_LEN], uint8_t *b, size_t cap);
void bae_update_answer(const uint8_t id[ETA_DEVID_LEN], const eta_tlv_index *t, uint64_t now);
bool bae_update_caps(const bae_rx *rx);   /* false: not now, call again */
bool bae_update_fading(uint64_t now);  /* the music's fade and the receiver's buffer still play out */

/* Any thread */
void bae_update_tick(void);            /* now and then: its time runs on while no sender runs */
bool bae_updating(void);
/* Takes file (malloc'd) in every case. With `what` it only says what the file is. NULL, or why not. */
const char *bae_update_start(uint8_t *file, size_t size, eta_update *what);
/* `"rx_system":...,"rx_version":...,"update":...`, as etad's status has them */
void bae_update_json(char *out, size_t cap);
#endif
