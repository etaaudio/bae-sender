/* The sender's status, handed to BAE Player instead of ETA's status socket. SPDX-License-Identifier: MPL-2.0
 * Same calls as ETA's linux/eta-send/status.h; implemented in sender.c. */
#ifndef STATUS_H
#define STATUS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "eta_proto.h"   /* ETA_DEVID_LEN */
const char *status_default_path(void);
int status_start(const char *path);
void status_publish(const char *status, const char *peers, const char *interfaces);
bool status_take_unpair(void);
uint32_t status_take_cycle(void);
uint32_t status_take_rx_buffer(void);
int status_take_rx_block(void);   /* the receiver's USB cycle, us, 0 automatic, -1 not asked */
int status_take_mode(void);   /* 0 normal, 1 priority, 2 standby, -1 not asked: bae_sender_mode() */
int status_take_autoswitch(void);   /* 0 off, 1 on, -1 not asked: bae_sender_autoswitch() */
int status_take_dsd(void);   /* 0 auto, 1 native, 2 DoP, 3 PCM, -1 not asked: bae_sender_set_dsd(); source_bae.c follows it */
bool status_take_rx_pair(char out[2 * ETA_DEVID_LEN + 1]);
bool status_take_rx_output(char *out, size_t cap);
bool status_take_group(char *out, size_t cap);
int status_take_ahead(void);
bool status_take_interface(char *out, size_t cap);
void status_interface(const char *mode, const char *name);
#endif
