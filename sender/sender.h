/* BAE's ETA sender, for baed. SPDX-License-Identifier: MPL-2.0 */
#ifndef BAE_SENDER_H
#define BAE_SENDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Start sending on network interface `ifname` (e.g. "en3"), keeping this sender's DEVICE_ID in
 * `device_id_file` (made on first use). Runs until bae_sender_stop. 0, or -1. */
int bae_sender_start(const char *ifname, const char *device_id_file);
void bae_sender_stop(void);
/* The sender's latest status as JSON (ETA's status-socket sender fields); "" before the first. */
size_t bae_sender_status(char *out, size_t cap);
/* Its `peers` JSON: the paired receiver(s) and receivers heard ("seen"), to pick a group from. */
size_t bae_sender_peers(char *out, size_t cap);
void bae_sender_unpair(void);
void bae_sender_mode(int m);   /* 0 normal (idles when silent), 1 priority (always ready), 2 standby (no stream) */
/* ETA status-socket commands, checked by the caller: `rx pair <32 hex>` (revision 1.8), `rx output <id> ...`
 * (1 to 4 ids from rx_outputs, space-separated; revision 1.10), `group <a,b,...>` (up to 8 names or
 * DEVICE_IDs, the first leading; "" plays to one receiver; revision 1.9). The sender takes each once. */
void bae_sender_rx_pair(const char *hex);
void bae_sender_rx_output(const char *ids);
void bae_sender_group(const char *list);
void bae_sender_set_rx_buffer(uint32_t us);   /* asks the receiver; what it can't do shows as last_error in the status */
void bae_sender_set_rx_block(uint32_t us);    /* the receiver's USB cycle, 0 = automatic; what it can't do shows as last_error */
void bae_sender_set_cycle(uint32_t us);       /* the send cycle (SPEC 1.6), checked by the caller; eta_send.c saves it */
void bae_sender_autoswitch(bool on);          /* play to another receiver when ours is gone (SPEC 11.5); eta_send.c saves it */
void bae_sender_set_dsd(int how);             /* how DSD goes out: 0 auto, 1 native, 2 DoP, 3 PCM; eta_send.c saves it */

/* The BAE device, as the sender's source (source_bae.c): the driver's memory and the effects. */
#include "bae_shm.h"
#include "io.h"
void bae_src_init(bae_shm *shm, bae_io *io);
/* output: 0 the source's rate, 1 the DAC's highest PCM, 64/128/256 DSD, else PCM at most this many Hz */
void bae_src_set_target(uint32_t hz);
void bae_src_set_filter(int kind);      /* upsampling filter: 0 linear phase, 1 long linear phase, 2 minimum phase */
void bae_src_set_modulator(int kind);   /* DSD: 0 standard (5th order), 1 precision (7th order) */
uint32_t bae_src_out_rate(void);        /* the rate the effects run at (the processing rate); 0 before sound */
uint32_t bae_src_stage_rate(void);      /* what their output is filtered down to: the wire's, or DSD's 8x stage */
void bae_src_set_processing(uint32_t factor);   /* the whole Tone chain at 1 (off), 2, 4, 8 or 16 times the source */
void bae_src_out(uint32_t *kind, uint32_t *dsd);   /* kind 0 PCM, 1 native DSD, 2 DoP; dsd 64/128/256 or 0 */
uint32_t bae_src_overloads(void);
/* the DAC's PCM rates, and how it takes DSD64 to DSD1024 (0 not, 1 native, 2 DoP), from the receiver */
uint32_t bae_src_dac_rates(uint32_t *out, uint32_t max, uint32_t how[5]);

#endif
