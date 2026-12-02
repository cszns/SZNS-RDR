// SEASONS RDR [engine] (SZNSxAtlas): batched occlusion-query completion for vka_exec.c (DM_RDR_OQ_BATCH=1, default off). One submission's counted
// samples-passed reports carry back-to-back ranges of the query ring (each report's segment starts where the last one ended), and the original path reads each
// report's range with its own vkGetQueryPoolResults and gives it back with its own vkResetQueryPool. Here the completion of one submission reads the results once for
// as long a run of contiguous sequence numbers as its reports need (up to OQB_MAX queries a call, never across the ring's end), and gives the slots back as merged
// ranges once the submission's reports are written. Nothing else changes:
//   - the values: each query's own 64-bit result with its own availability bit, read without waiting after the submission's fence, exactly as before; a query not
//     available counts 1, as before; a failed call (VkResult < 0) makes every query it covered count 1, as a failed call per report did;
//   - the order: the caller writes the reports into guest memory in submission order, as before; reading ahead is a read only;
//   - reuse: a slot is reset only after every report of the submission that needs it has been read, and the ring's ready mark moves on only after its reset, so the
//     replay never begins a query on a slot that is not reset (a merged range is given back no later than the end of the same submission's completion).
// No driver type here: the caller hands in the two driver calls, so the host test (dm/host/tests/t_android_oqb.c) runs it against a fake ring.
#ifndef VKA_OQB_H
#define VKA_OQB_H
#include <stdint.h>
#include <string.h>

enum { OQB_MAX = 512 };   // queries read at a time (16 bytes each: 8 KB a window)

// get: results of count queries from ring slot first, {value, availability} each, 64-bit, no wait; returns the VkResult (< 0 an error). reset: host reset of count
// slots from first. ready: the slots before sequence number end are reset and the replay may take them again (vka_exec.c: g_oq_ready = end + ring)
typedef int (*oqb_get_fn)(void *ctx, uint32_t first, uint32_t count, uint64_t *out);
typedef void (*oqb_reset_fn)(void *ctx, uint32_t first, uint32_t count);
typedef void (*oqb_ready_fn)(void *ctx, uint64_t end);

typedef struct {
    uint32_t ring, cap;          // slots in the ring; queries a read covers (<= OQB_MAX)
    uint64_t c0, c1; int e;      // the window: results of sequence numbers c0..c1, the call's VkResult
    uint64_t z0, z1; int nz;     // slots waiting to be given back (sequence numbers z0..z1), nz: any
    uint64_t gets, resets;       // driver calls made (the [rdr-query] line, the test)
    uint64_t r[2 * OQB_MAX];
} oqb;

static inline void oqb_begin(oqb *b, uint32_t ring, uint32_t cap) {   // one submission's completion
    b->ring = ring; b->cap = cap && cap <= OQB_MAX ? cap : OQB_MAX; b->c0 = b->c1 = 0; b->e = 0; b->nz = 0; b->gets = b->resets = 0;
}

// The result of sequence number q: 1 with *v when available, 0 when not (it then counts 1). end: the end of the run of contiguous sequence numbers the submission's
// reports still need from q (the caller's chain of reports); a read covers q..end, at most cap queries, not across the ring's end
static inline int oqb_result(oqb *b, uint64_t q, uint64_t end, oqb_get_fn get, void *ctx, uint64_t *v) {
    if (q < b->c0 || q >= b->c1) {
        uint32_t s = (uint32_t)(q % b->ring); uint64_t k = end > q ? end - q : 1;
        if (k > b->ring - s) k = b->ring - s;
        if (k > b->cap) k = b->cap;
        memset(b->r, 0, 16 * (size_t)k);   // (an unavailable query's value is not written: it stays 0, availability 0)
        b->e = get(ctx, s, (uint32_t)k, b->r); b->c0 = q; b->c1 = q + k; b->gets++;
    }
    const uint64_t *r = &b->r[2 * (q - b->c0)];
    if (b->e < 0 || !r[1]) return 0;
    *v = r[0]; return 1;
}

static inline void oqb_flush(oqb *b, oqb_reset_fn reset, oqb_ready_fn ready, void *ctx) {   // the waiting slots reset, in order, then the ready mark moved on
    if (!b->nz) return;
    for (uint64_t q = b->z0; q < b->z1;) {
        uint32_t s = (uint32_t)(q % b->ring); uint64_t k = b->z1 - q; if (k > b->ring - s) k = b->ring - s;
        reset(ctx, s, (uint32_t)k); b->resets++; q += k;
    }
    ready(ctx, b->z1); b->nz = 0;
}

// The slots of sequence numbers q0..q1 given back after their report: joined to the waiting range when they follow it, else the waiting range goes first (as the
// per-report path would have done it by then)
static inline void oqb_give(oqb *b, uint64_t q0, uint64_t q1, oqb_reset_fn reset, oqb_ready_fn ready, void *ctx) {
    if (q1 <= q0) return;
    if (b->nz && q0 == b->z1) { b->z1 = q1; return; }
    oqb_flush(b, reset, ready, ctx);
    b->z0 = q0; b->z1 = q1; b->nz = 1;
}
#endif
