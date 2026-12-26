/* BAE's sender has no file player: ETA Player stays the file player. SPDX-License-Identifier: MPL-2.0
 * Stand-ins for ETA's linux/eta-send/player.h, so eta_send.c compiles unchanged around them. */
#ifndef PLAYER_H
#define PLAYER_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "eta_format.h"
static inline void player_init(void) {}
static inline bool player_want(eta_phys *phys, uint32_t *rate) { (void)phys; (void)rate; return false; }
static inline void player_dop(void) {}
static inline void player_dsd_changed(void) {}
static inline void player_unplayable(const char *why) { (void)why; }
static inline uint32_t player_read(uint8_t *out, uint32_t frames) { (void)out; (void)frames; return 0; }
static inline void player_json(char *out, size_t cap) { if (cap) { out[0] = 0; if (cap > 4) { out[0] = 'n'; out[1] = 'u'; out[2] = 'l'; out[3] = 'l'; out[4] = 0; } } }
static inline bool player_take_started(void) { return false; }
static inline void player_songs_begin(eta_phys phys, uint32_t rate) { (void)phys; (void)rate; }   /* no files, so none are stored ahead */
static inline void player_songs_heard(uint64_t frame, bool unsure) { (void)frame; (void)unsure; }
static inline bool player_songs_stop(void) { return true; }
static inline bool player_songs_jump(void) { return true; }
static inline void player_songs_over(uint64_t frame) { (void)frame; }
#endif
