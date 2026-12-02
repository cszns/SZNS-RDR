// SEASONS RDR [engine] (SZNSxAtlas): the launch parameter a program restart hands to the run it restarts (hle_oe.c oe::RestartProgram / oe::TryPopLaunchParameter;
// the Android launcher passes the file: ProgramRestart.java). write: a temp file beside it, flushed, renamed over it (a crash leaves the old file or the whole new one;
// an empty parameter removes the file). pop: read once and removed (am hands a launch parameter over once). The host test t_android_restart.c covers both.
#ifndef DM_LAUNCH_PARAM_H
#define DM_LAUNCH_PARAM_H
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static inline int launch_param_write(const char *path, const void *param, size_t n) {   // 1 done, 0 failed (the old file, if any, stays)
    if (!path || !*path) return 0;
    if (!n || !param) return !unlink(path) || errno == ENOENT;
    char tmp[1100]; if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return 0;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600); if (fd < 0) return 0;
    size_t o = 0; while (o < n) { ssize_t w = write(fd, (const char *)param + o, n - o); if (w < 0 && errno == EINTR) continue; if (w <= 0) break; o += (size_t)w; }
    int ok = o == n && !fsync(fd); if (close(fd)) ok = 0;
    if (!ok || rename(tmp, path)) { unlink(tmp); return 0; }
    return 1;
}
// 1 = a parameter was there: up to n bytes copied to buf, *copied and *total set, the file removed; 0 = none
static inline int launch_param_pop(const char *path, void *buf, size_t n, size_t *copied, long *total) {
    if (copied) *copied = 0; if (total) *total = 0;
    if (!path || !*path) return 0;
    FILE *f = fopen(path, "rb"); if (!f) return 0;
    size_t k = buf && n ? fread(buf, 1, n, f) : 0;
    long t = fseek(f, 0, SEEK_END) ? (long)k : ftell(f);
    fclose(f); unlink(path);
    if (copied) *copied = k; if (total) *total = t;
    return 1;
}
#endif
