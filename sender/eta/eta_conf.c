/* SPDX-License-Identifier: MIT */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE   /* getentropy on macOS */
#include "eta_conf.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/random.h>   /* getentropy */

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

int eta_conf_load(const char *path, eta_conf_kv *kv, size_t n)
{
    for (size_t i = 0; i < n; i++) snprintf(kv[i].value, sizeof kv[i].value, "%s", kv[i].dflt ? kv[i].dflt : "");
    FILE *f = fopen(path, "r");
    if (!f) return -errno;
    char line[512];
    int lineno = 0, r = 0;
    while (fgets(line, sizeof line, f)) {
        lineno++;
        if (!strchr(line, '\n') && !feof(f)) {
            fprintf(stderr, "%s:%d: line too long, ignored\n", path, lineno);
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') {}
            continue;
        }
        char *s = trim(line), *eq = strchr(s, '=');
        if (!*s || *s == '#') continue;
        if (!eq) { fprintf(stderr, "%s:%d: no '=', ignored\n", path, lineno); continue; }
        *eq = 0;
        char *key = trim(s), *val = trim(eq + 1);
        size_t i = 0;
        while (i < n && strcmp(kv[i].key, key)) i++;
        if (i == n) { fprintf(stderr, "%s:%d: unknown key '%s', ignored\n", path, lineno, key); continue; }
        if (strlen(val) >= sizeof kv[i].value) {
            fprintf(stderr, "%s:%d: value for '%s' too long\n", path, lineno, key);
            r = -EINVAL;
            continue;
        }
        strcpy(kv[i].value, val);
    }
    fclose(f);
    return r;
}

int eta_state_save(const char *path, const void *data, size_t len)
{
    char tmp[PATH_MAX], dir[PATH_MAX];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return -ENAMETOOLONG;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -errno;
    const char *p = data;
    int r = 0;
    while (len && !r) {
        ssize_t w = write(fd, p, len);
        if (w > 0) { p += w; len -= (size_t)w; }
        else if (errno != EINTR) r = -errno;
    }
    if (!r && fsync(fd)) r = -errno;
    if (close(fd) && !r) r = -errno;
    if (!r && rename(tmp, path)) r = -errno;
    if (r) { unlink(tmp); return r; }
    /* Make the rename itself durable. */
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) *(slash == dir ? slash + 1 : slash) = 0; else strcpy(dir, ".");
    if ((fd = open(dir, O_RDONLY)) >= 0) { fsync(fd); close(fd); }
    return 0;
}

ssize_t eta_state_load(const char *path, void *data, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -errno;
    size_t got = 0;
    while (got < cap) {
        ssize_t r = read(fd, (char *)data + got, cap - got);
        if (r > 0) got += (size_t)r;
        else if (r == 0) break;
        else if (errno != EINTR) { int e = errno; close(fd); return -e; }
    }
    close(fd);
    return (ssize_t)got;
}

int eta_device_id(const char *path, unsigned char id[16])
{
    if (eta_state_load(path, id, 16) == 16) return 0;
    if (getentropy(id, 16)) return -errno;
    return eta_state_save(path, id, 16);
}
