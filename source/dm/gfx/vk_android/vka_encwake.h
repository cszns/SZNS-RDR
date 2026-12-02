// SEASONS RDR [engine] (SZNSxAtlas): when the replay thread wakes a sleeping command encoder (vka_enc.c, DM_RDR_ENC_COALESCE=<KB>, default 0 = every hand-off wakes it).
// The replay hands calls over in batches (DM_VK_ENC_BATCH) and the encoder drains them faster than they come, so it empties the ring, sleeps on its futex and is woken
// at the next batch: about 120 sleep/wake cycles a frame at ~4,400 draws (a futex wake on the replay thread and a context switch on the encoder each time). With the
// switch, a hand-off while the encoder sleeps only stores the head; the wake comes once `cur` bytes wait, or at once at every flush point (vka_enc_sync / stop / switch,
// a full ring), which is before anything waits for the encoder: no call is lost or reordered, and nothing waits on a sleeping encoder. `cur` adapts per flush: a flush
// that had to wait for the encoder longer than WAIT_HI halves it (down to the batch size), one that waited under WAIT_LO lets it grow back to the configured size, so a
// part's end is never held up much by the calls the coalescing left for later (only a flush that woke an encoder left asleep with calls waiting
// counts: the plain wait for an awake encoder to finish is no cost of the coalescing). The host test dm/host/tests/t_android_encwake.c runs this protocol with real futexes.
#ifndef VKA_ENCWAKE_H
#define VKA_ENCWAKE_H
#include <stdint.h>

enum { ENCWAKE_WAIT_HI = 100000, ENCWAKE_WAIT_LO = 20000 };   // ns a flush waited for the encoder: shrink above, grow below

typedef struct { uint64_t cfg, cur, floor; uint64_t wakes, skips; int held, flush_held; } encwake;   // bytes: configured, now, smallest; counts (the replay thread's own);
// held: a hand-off left the encoder asleep since its last wake; flush_held: this flush woke it from such a sleep

// cfg_bytes 0 = off (every hand-off wakes a sleeping encoder, as before); floor_bytes: the hand-off batch
static inline void encwake_config(encwake *w, uint64_t cfg_bytes, uint64_t floor_bytes) {
    if (cfg_bytes && cfg_bytes < floor_bytes) cfg_bytes = floor_bytes;
    if (cfg_bytes != w->cfg) { w->cfg = cfg_bytes; w->cur = cfg_bytes; }
    w->floor = floor_bytes ? floor_bytes : 1;
    if (w->cur > w->cfg) w->cur = w->cfg;
}
// A hand-off while the encoder sleeps: wake it now? pending: bytes handed over and not taken; force: a flush point
static inline int encwake_now(encwake *w, uint64_t pending, int force) {
    if (force || !w->cur || pending >= w->cur) { w->wakes++; if (force && w->held) w->flush_held = 1; w->held = 0; return 1; }
    w->skips++; w->held = 1; return 0;
}
// A flush point waited wait_ns for the encoder to finish
static inline void encwake_flushed(encwake *w, uint64_t wait_ns) {
    if (!w->cfg) return;
    int held = w->flush_held; w->flush_held = 0;
    if (held && wait_ns > ENCWAKE_WAIT_HI) { w->cur /= 2; if (w->cur < w->floor) w->cur = w->floor; }
    else if ((!held || wait_ns < ENCWAKE_WAIT_LO) && w->cur < w->cfg) { w->cur *= 2; if (w->cur > w->cfg) w->cur = w->cfg; }
}
#endif
