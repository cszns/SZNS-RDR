// SEASONS RDR [engine] (SZNSxAtlas): the batched occlusion-query completion (dm/gfx/vk_android/vka_oqb.h, DM_RDR_OQ_BATCH=1) against a fake query ring and a copy of
// the per-report path (vka_exec.c oq_done): over random submissions (contiguous and broken segment chains, empty segments, queries given back unread, the ring's end,
// small and full windows, unavailable queries, a failing driver from some call on) every report must read the same sum, every slot must be reset once per use, and the
// ready mark must only cover reset slots and end where the per-report path ends it. A second part runs a replay thread that begins queries only below the ready mark
// against a completion thread, and fails on any query begun on a slot that is not reset or any report that reads the wrong sum.
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vk_android/vka_oqb.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

// ---------- The fake ring ----------
enum { RMAX = 16384 };
typedef struct {
    uint32_t n; uint64_t val[RMAX]; int avail[RMAX], reset[RMAX];   // reset: given back and not begun again
    uint64_t calls, fail_from;                                      // calls made; from this call on every results call fails (0: never)
    uint64_t ready, ready_calls;
} ring;
static int r_get(void *c, uint32_t first, uint32_t count, uint64_t *out) {
    ring *g = c; g->calls++;
    if (first + count > g->n || !count) { fails++; printf("FAIL: a read past the ring's end (%u + %u of %u)\n", first, count, g->n); return -3; }
    if (g->fail_from && g->calls >= g->fail_from) return -4;   // VK_ERROR_DEVICE_LOST
    int nr = 0;
    for (uint32_t i = 0; i < count; i++) { uint32_t s = first + i; if (g->avail[s]) out[2 * i] = g->val[s]; else nr = 1; out[2 * i + 1] = (uint64_t)g->avail[s]; }   // (no value for an unavailable one)
    return nr;   // VK_NOT_READY = 1
}
static void r_reset(void *c, uint32_t first, uint32_t count) {
    ring *g = c;
    if (first + count > g->n || !count) { fails++; printf("FAIL: a reset past the ring's end\n"); return; }
    for (uint32_t i = 0; i < count; i++) { g->reset[first + i]++; g->avail[first + i] = 0; }
}
static void r_ready(void *c, uint64_t end) { ring *g = c; g->ready = end; g->ready_calls++; }

typedef struct { int kind; uint64_t v, q0, q1; int mode; } op;   // kind 5 counted report (v: draws that count 1; mode: from 0), 6 given back unread

// The per-report path: oq_done's reads (OQ_RB at a time, not across the ring's end) and its reset per report
static uint64_t ref_sum(ring *g, const op *o, uint32_t rb, uint64_t *unav) {
    uint64_t sum = o->v, r[2 * 512];
    for (uint64_t q = o->q0; q < o->q1;) {
        uint32_t s = (uint32_t)(q % g->n), k = (uint32_t)(o->q1 - q < g->n - s ? o->q1 - q : g->n - s); if (k > rb) k = rb;
        memset(r, 0, 16 * (size_t)k);
        int e = r_get(g, s, k, r);
        for (uint32_t i = 0; i < k; i++) if (e < 0 || !r[2 * i + 1]) { sum++; (*unav)++; } else sum += r[2 * i];
        q += k;
    }
    return sum;
}
static void ref_give(ring *g, const op *o) {
    for (uint64_t q = o->q0; q < o->q1;) { uint32_t s = (uint32_t)(q % g->n), k = (uint32_t)(o->q1 - q < g->n - s ? o->q1 - q : g->n - s); r_reset(g, s, k); q += k; }
    if (o->q1 > o->q0) r_ready(g, o->q1);
}
// The batched path as vka_exec.c runs it: the chain of contiguous segments from report i on, then oqb_result / oqb_give per report and oqb_flush at the end.
// bad_end: hand oqb_result a too short chain end (correctness must not depend on it, only the number of reads)
static uint64_t chain_end(const op *ops, int n, int i) {
    uint64_t end = ops[i].q1;
    for (int j = i + 1; j < n; j++) { if (ops[j].q0 != end) break; end = ops[j].q1; if (end - ops[i].q0 >= OQB_MAX) break; }
    return end;
}
static void batch_run(oqb *b, ring *g, const op *ops, int n, uint32_t cap, int bad_end, uint64_t *sums, uint64_t *unav) {
    oqb_begin(b, g->n, cap);
    for (int i = 0; i < n; i++) {
        const op *o = &ops[i];
        if (o->kind == 5) {
            uint64_t sum = o->v, end = 0;
            for (uint64_t q = o->q0; q < o->q1; q++) {
                uint64_t v = 0;
                if ((q < b->c0 || q >= b->c1) && !end) end = bad_end ? q + 1 : chain_end(ops, n, i);
                if (oqb_result(b, q, end, r_get, g, &v)) sum += v; else { sum++; (*unav)++; }
            }
            sums[i] = sum;
        }
        oqb_give(b, o->q0, o->q1, r_reset, r_ready, g);
    }
    oqb_flush(b, r_reset, r_ready, g);
}

static uint64_t rnd_s = 88172645463325252ull;
static uint64_t rnd(void) { rnd_s ^= rnd_s << 13; rnd_s ^= rnd_s >> 7; rnd_s ^= rnd_s << 17; return rnd_s; }

// One random submission's ops from sequence number *head on (the GPU's results already in the ring)
static int make_sub(ring *g, op *ops, uint64_t *head, int gaps) {
    int n = 1 + (int)(rnd() % 40);
    for (int i = 0; i < n; i++) {
        if (gaps && rnd() % 7 == 0) *head += 1 + rnd() % 3;   // a broken chain (not seen in vka_exec.c's posts, handled anyway)
        uint64_t k = rnd() % 5 == 0 ? 0 : 1 + rnd() % (rnd() % 9 == 0 ? 700 : 12);   // empty segments, short ones, now and then a long one
        ops[i] = (op){rnd() % 6 == 0 ? 6 : 5, rnd() % 3, *head, *head + k, rnd() % 4 == 0};
        for (uint64_t q = *head; q < *head + k; q++) { uint32_t s = (uint32_t)(q % g->n); g->val[s] = rnd() % 4 == 0 ? 0 : rnd() % 100000; g->avail[s] = rnd() % 25 != 0; g->reset[s] = 0; }
        *head += k;
    }
    return n;
}

static void equivalence(uint32_t ringn, uint32_t cap, uint32_t rb, int gaps, int bad_end, uint64_t fail_after, int subs) {
    static ring a, b; static oqb w; static op ops[64];
    a.n = b.n = ringn; uint64_t head = 0, acc_a = 0, acc_b = 0, calls_a = 0, calls_b = 0, resets_b = 0;
    a.fail_from = b.fail_from = 0;
    for (int sub = 0; sub < subs; sub++) {
        uint64_t h0 = head; int n = make_sub(&a, ops, &head, gaps);
        if (head - h0 > ringn) { head = h0; continue; }   // (a submission never holds more than the ring: the replay waits for the ready mark)
        memcpy(b.val, a.val, sizeof a.val); memcpy(b.avail, a.avail, sizeof a.avail); memset(a.reset, 0, sizeof a.reset); memset(b.reset, 0, sizeof b.reset);
        if (fail_after && sub == subs / 2) { a.fail_from = a.calls + 1; b.fail_from = b.calls + 1; }   // the device lost from here on
        uint64_t ua = 0, ub = 0, sums[64] = {0};
        a.calls = b.calls = 0;   // (per submission; once the device is lost every call from the first fails)
        if (a.fail_from) { a.fail_from = 1; b.fail_from = 1; }
        for (int i = 0; i < n; i++) { if (ops[i].kind == 5) { uint64_t s = ref_sum(&a, &ops[i], rb, &ua); if (ops[i].mode) acc_a = 0; acc_a += s; sums[i] = acc_a; } ref_give(&a, &ops[i]); }
        uint64_t sb[64] = {0}; batch_run(&w, &b, ops, n, cap, bad_end, sb, &ub);
        for (int i = 0; i < n; i++) if (ops[i].kind == 5) { if (ops[i].mode) acc_b = 0; acc_b += sb[i]; CHECK(acc_b == sums[i], "ring %u cap %u sub %d report %d: batched %llu, per report %llu", ringn, cap, sub, i, (unsigned long long)acc_b, (unsigned long long)sums[i]); }
        CHECK(ua == ub, "ring %u cap %u sub %d: unavailable %llu batched, %llu per report", ringn, cap, sub, (unsigned long long)ub, (unsigned long long)ua);
        for (uint32_t s = 0; s < ringn; s++) CHECK(a.reset[s] == b.reset[s], "ring %u sub %d slot %u: reset %d times batched, %d per report", ringn, sub, s, b.reset[s], a.reset[s]);
        CHECK(a.ready == b.ready, "ring %u sub %d: ready %llu batched, %llu per report", ringn, sub, (unsigned long long)b.ready, (unsigned long long)a.ready);
        calls_a += a.calls; calls_b += b.calls; resets_b += w.resets;
        CHECK(w.gets == b.calls, "the window counts its reads");
    }
    if (!gaps && !bad_end && !fail_after && cap >= 64) CHECK(calls_b * 2 <= calls_a, "ring %u cap %u: batched reads %llu, per report %llu: no fewer", ringn, cap, (unsigned long long)calls_b, (unsigned long long)calls_a);
    printf("  ring %4u window %3u%s%s%s: %d submissions, results calls %llu per report / %llu batched, resets %llu batched\n", ringn, cap, gaps ? " gaps" : "", bad_end ? " short-chain" : "",
           fail_after ? " device-lost" : "", subs, (unsigned long long)calls_a, (unsigned long long)calls_b, (unsigned long long)resets_b);
}

// The ready mark covers only reset slots, at every move (the replay may begin on any slot below it at once)
static ring vr; static uint64_t vr_prev;
static void vr_ready(void *c, uint64_t end) {
    ring *g = c;
    for (uint64_t q = vr_prev; q < end; q++) CHECK(g->reset[q % g->n] == 1, "ready mark %llu moved over slot %llu before its reset", (unsigned long long)end, (unsigned long long)(q % g->n));
    CHECK(end >= vr_prev, "the ready mark went back (%llu after %llu)", (unsigned long long)end, (unsigned long long)vr_prev);
    vr_prev = end;
}
static void ready_order(void) {
    static oqb w; static op ops[64]; vr.n = 256; uint64_t head = 0;
    for (int sub = 0; sub < 300; sub++) {
        uint64_t h0 = head; int n = make_sub(&vr, ops, &head, 0); if (head - h0 > vr.n) { head = h0; continue; }
        memset(vr.reset, 0, sizeof vr.reset); vr_prev = h0;
        for (uint64_t q = h0; q < head; q++) vr.reset[q % vr.n] = 0;
        oqb_begin(&w, vr.n, 8);
        uint64_t s = 0;
        for (int i = 0; i < n; i++) { if (ops[i].kind == 5) for (uint64_t q = ops[i].q0; q < ops[i].q1; q++) { uint64_t v = 0; if (oqb_result(&w, q, ops[i].q1, r_get, &vr, &v)) s += v; else s++; }
                                      oqb_give(&w, ops[i].q0, ops[i].q1, r_reset, vr_ready, &vr); }
        oqb_flush(&w, r_reset, vr_ready, &vr);
        (void)s;
    }
}

// ---------- A replay thread against a completion thread ----------
enum { CR = 512, SUBS = 4000, QMAX = 64 };
static _Atomic int c_state[CR];          // 0 reset, 1 begun (its value written), 2 given back but not reset yet
static uint64_t c_val[CR];
static _Atomic uint64_t c_ready = CR;     // queries below it may begin
static pthread_mutex_t c_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t c_cv = PTHREAD_COND_INITIALIZER;
typedef struct { op o[QMAX]; int n; uint64_t want[QMAX]; } csub;
static csub c_q[64]; static int c_qh, c_qt, c_done;
static pthread_mutex_t c_oqmu = PTHREAD_MUTEX_INITIALIZER;   // g_oq_mu
static int c_get(void *c, uint32_t first, uint32_t count, uint64_t *out) {
    (void)c; for (uint32_t i = 0; i < count; i++) { uint32_t s = first + i; int st = atomic_load(&c_state[s]); out[2 * i] = c_val[s]; out[2 * i + 1] = st == 1; } return 0;
}
static void c_reset(void *c, uint32_t first, uint32_t count) { (void)c; for (uint32_t i = 0; i < count; i++) atomic_store(&c_state[first + i], 0); }
static void c_readyf(void *c, uint64_t end) { (void)c; atomic_store_explicit(&c_ready, end + CR, memory_order_release); }
static void *replay(void *a) {
    (void)a; uint64_t head = 0, r = 12345;
    for (int sub = 0; sub < SUBS; sub++) {
        csub s; s.n = 1 + (int)(r % 20); r = r * 6364136223846793005ull + 1442695040888963407ull;
        for (int i = 0; i < s.n; i++) {
            uint64_t k = (r >> 33) % 9; r = r * 6364136223846793005ull + 1442695040888963407ull; uint64_t q0 = head, sum = 0;
            for (uint64_t j = 0; j < k; j++) {
                while (head >= atomic_load_explicit(&c_ready, memory_order_acquire)) sched_yield();   // the ring full: wait (the real replay counts the draw 1 instead)
                uint32_t sl = (uint32_t)(head % CR);
                CHECK(atomic_load(&c_state[sl]) == 0, "query %llu begun on slot %u that is not reset (state %d)", (unsigned long long)head, sl, atomic_load(&c_state[sl]));
                c_val[sl] = (r >> 20) % 1000; sum += c_val[sl]; atomic_store(&c_state[sl], 1); head++;
            }
            s.o[i] = (op){5, 0, q0, head, 0}; s.want[i] = sum;
        }
        pthread_mutex_lock(&c_mu); while ((c_qt + 1) % 64 == c_qh) pthread_cond_wait(&c_cv, &c_mu); c_q[c_qt] = s; c_qt = (c_qt + 1) % 64; pthread_cond_broadcast(&c_cv); pthread_mutex_unlock(&c_mu);
    }
    pthread_mutex_lock(&c_mu); c_done = 1; pthread_cond_broadcast(&c_cv); pthread_mutex_unlock(&c_mu);
    return NULL;
}
static void *complete(void *a) {
    (void)a; static oqb w;
    for (;;) {
        pthread_mutex_lock(&c_mu); while (c_qh == c_qt && !c_done) pthread_cond_wait(&c_cv, &c_mu);
        if (c_qh == c_qt) { pthread_mutex_unlock(&c_mu); break; }
        csub s = c_q[c_qh]; c_qh = (c_qh + 1) % 64; pthread_cond_broadcast(&c_cv); pthread_mutex_unlock(&c_mu);
        oqb_begin(&w, CR, 16);
        pthread_mutex_lock(&c_oqmu);
        for (int i = 0; i < s.n; i++) {
            uint64_t sum = 0;
            for (uint64_t q = s.o[i].q0; q < s.o[i].q1; q++) { uint64_t v = 0; CHECK(oqb_result(&w, q, chain_end(s.o, s.n, i), c_get, NULL, &v), "query %llu not available after its submission", (unsigned long long)q); sum += v; }
            CHECK(sum == s.want[i], "report %d read %llu, wanted %llu", i, (unsigned long long)sum, (unsigned long long)s.want[i]);
            oqb_give(&w, s.o[i].q0, s.o[i].q1, c_reset, c_readyf, NULL);
        }
        pthread_mutex_unlock(&c_oqmu);
        pthread_mutex_lock(&c_oqmu); oqb_flush(&w, c_reset, c_readyf, NULL); pthread_mutex_unlock(&c_oqmu);
    }
    return NULL;
}

int main(void) {
    printf("t_android_oqb: batched against per-report completion\n");
    equivalence(16384, OQB_MAX, 256, 0, 0, 0, 3000);   // vka_exec.c's sizes
    equivalence(64, 4, 256, 0, 0, 0, 3000);            // the ring's end often, small windows
    equivalence(64, 4, 3, 1, 0, 0, 3000);              // broken chains, the per-report path reading 3 at a time
    equivalence(1024, 64, 256, 1, 1, 0, 2000);         // a too short chain end: more reads, the same results
    equivalence(256, 32, 256, 0, 0, 1, 2000);          // the device lost halfway: everything after counts 1 on both paths
    equivalence(4096, OQB_MAX, 256, 1, 0, 0, 2000);
    ready_order();
    pthread_t t1, t2; pthread_create(&t2, NULL, complete, NULL); pthread_create(&t1, NULL, replay, NULL); pthread_join(t1, NULL); pthread_join(t2, NULL);
    printf("  replay against completion: %d submissions, ring %d, window 16\n", SUBS, CR);
    if (fails) { printf("t_android_oqb: %d failures\n", fails); return 1; }
    printf("t_android_oqb: all checks passed\n");
    return 0;
}
