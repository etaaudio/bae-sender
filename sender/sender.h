/* BAE's ETA sender, for BAE Player (Swift). SPDX-License-Identifier: MPL-2.0 */
#ifndef BAE_SENDER_H
#define BAE_SENDER_H

#include <stddef.h>
#include <stdint.h>

/* Start sending on network interface `ifname` (e.g. "en3"), keeping this sender's DEVICE_ID in
 * `device_id_file` (made on first use). Runs until bae_sender_stop. 0, or -1. */
int bae_sender_start(const char *ifname, const char *device_id_file);
void bae_sender_stop(void);
/* The sender's latest status as JSON (ETA's status-socket sender fields); "" before the first. */
size_t bae_sender_status(char *out, size_t cap);
void bae_sender_unpair(void);
void bae_sender_set_rx_buffer(uint32_t ms);

/* The BAE device, as the sender's source (source_bae.c). */
void bae_src_set_device(uint32_t rate, int playing);
int bae_src_take_ppb(int64_t *ppb);

#endif
