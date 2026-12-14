/* Config files and saved state (design item 15).
 * SPDX-License-Identifier: MIT
 *
 * Startup and helper-thread code only: these functions do file I/O. */
#ifndef ETA_CONF_H
#define ETA_CONF_H

#include <stddef.h>
#include <sys/types.h>

typedef struct {
    const char *key;
    char        value[128];
    const char *dflt;   /* NULL means "" */
} eta_conf_kv;

/* Read `key = value` lines into kv. Blank lines and lines starting with '#'
 * are skipped; whitespace around keys and values is trimmed; the last
 * duplicate wins. Unknown keys and lines without '=' are logged to stderr and
 * ignored. Keys not in the file keep their default.
 * Returns 0, -errno if the file can't be opened, or -EINVAL for a value that
 * doesn't fit (logged): a truncated interface name must not run. */
int eta_conf_load(const char *path, eta_conf_kv *kv, size_t n);

/* Replace `path` atomically: write path.tmp (mode 0600), fsync, rename, fsync
 * the directory. After a crash the file holds the old or the new data, never
 * a mix. Returns 0 or -errno; on failure the old file is untouched. */
int eta_state_save(const char *path, const void *data, size_t len);

/* Read up to cap bytes. Returns the length read, or -errno (-ENOENT: never saved). */
ssize_t eta_state_load(const char *path, void *data, size_t cap);

/* This device's DEVICE_ID (SPEC 11.1): read from `path`, or made from 16
 * random bytes and saved there on first use. Returns 0 or -errno. */
int eta_device_id(const char *path, unsigned char id[16]);

#endif
