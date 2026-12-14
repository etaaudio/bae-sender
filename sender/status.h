/* The sender's status, handed to BAE Player instead of ETA's status socket. SPDX-License-Identifier: MPL-2.0
 * Same calls as ETA's linux/eta-send/status.h; implemented in sender.c. */
#ifndef STATUS_H
#define STATUS_H
#include <stdbool.h>
#include <stdint.h>
const char *status_default_path(void);
int status_start(const char *path);
void status_publish(const char *status, const char *peers, const char *interfaces);
bool status_take_unpair(void);
uint32_t status_take_cycle(void);
uint32_t status_take_rx_buffer(void);
#endif
