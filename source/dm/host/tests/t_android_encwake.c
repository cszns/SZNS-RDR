// SEASONS RDR [engine] (SZNSxAtlas): the command encoder's wake coalescing (dm/gfx/vk_android/vka_encwake.h, DM_RDR_ENC_COALESCE) in vka_enc.c's hand-off protocol,
// run here with real futexes: a producer (the replay thread) writes numbered calls into a ring, hands them over in batches and flushes at random points (sync, stop,
// part switch, a full ring), waiting each time for the consumer (the encoder) to take everything; the consumer drains, checks the numbers come in order, and sleeps on
// its futex when the ring is empty. It fails on a lost wakeup (the consumer's futex timing out while calls wait), a flush that waits out its timeout, or a call out of
// order, with coalescing off, at fixed sizes, and with the adaptive size, and reports the wakes each makes.
#include <errno.h>
#include <linux/futex.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include "../../gfx/vk_android/vka_encwake.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

enum { RING = 1 << 16, REC = 64 };   // bytes; one record (a call) of REC bytes holding its number
static uint64_t ring[RING / 8];
static _Atomic uint64_t g_head, g_tail;
static uint64_t g_ph, g_pub, g_batch;
static _Atomic int g_csleep, g_pwait, g_stop;
static _Atomic uint32_t g_cseq, g_pseq;
static _Atomic uint64_t g_pwant;
static encwake g_ew;
static _Atomic uint64_t g_lost, g_timeouts_p, g_sleeps;

static long fwait(_Atomic uint32_t *a, uint32_t v, long ms) { struct timespec t = {ms / 1000, (ms % 1000) * 1000000}; return syscall(SYS_futex, (uint32_t *)a, FUTEX_WAIT_PRIVATE, v, &t, NULL, 0); }
static void fwake(_Atomic uint32_t *a) { syscall(SYS_futex, (uint32_t *)a, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0); }

// ---------- vka_enc.c's protocol (publish, flush_pub, wait_tail; the consumer loop below) ----------
static void publish(int force) {
    atomic_store(&g_head, g_ph);
    atomic_thread_fence(memory_order_seq_cst);
    if (atomic_load(&g_csleep)) {
        if (!encwake_now(&g_ew, g_ph - atomic_load_explicit(&g_tail, memory_order_acquire), force)) return;
        if (atomic_exchange(&g_csleep, 0)) { atomic_fetch_add(&g_cseq, 1); fwake(&g_cseq); }
    }
}
static void flush_pub(void) {
    if (g_pub != g_ph) { g_pub = g_ph; publish(1); }
    else if (g_ew.cur && atomic_load(&g_csleep) && atomic_load_explicit(&g_tail, memory_order_acquire) != g_ph) publish(1);
}
static uint64_t wait_tail(uint64_t want) {   // the time waited (ns); no spin, as with DM_VK_ENC_SPIN=0
    flush_pub();
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    atomic_store(&g_pwant, want);
    for (;;) {
        uint32_t s = atomic_load(&g_pseq);
        atomic_store(&g_pwait, 1);
        atomic_thread_fence(memory_order_seq_cst);
        if (atomic_load(&g_tail) >= want) break;
        if (fwait(&g_pseq, s, 2000) && errno == ETIMEDOUT && atomic_load(&g_tail) < want) { atomic_fetch_add(&g_timeouts_p, 1); }
    }
    atomic_store(&g_pwait, 0);
    clock_gettime(CLOCK_MONOTONIC, &b);
    return (uint64_t)(b.tv_sec - a.tv_sec) * 1000000000ull + (uint64_t)(b.tv_nsec - a.tv_nsec);
}
static void sync_(void) { flush_pub(); uint64_t w = 0; if (g_ph != atomic_load(&g_tail)) w = wait_tail(g_ph); encwake_flushed(&g_ew, w); }
static void put(uint64_t n) {   // one call: room in the ring, then its number, then the batch hand-off (rec_alloc + rec_done)
    if (g_ph + REC - atomic_load_explicit(&g_tail, memory_order_acquire) > RING) wait_tail(g_ph + REC - RING);
    ring[(g_ph % RING) / 8] = n;
    g_ph += REC;
    if (g_ph - g_pub >= g_batch) { g_pub = g_ph; publish(0); }
}
static void *consumer(void *a) {
    (void)a; uint64_t t = 0, want = 0;
    for (;;) {
        uint64_t h = atomic_load_explicit(&g_head, memory_order_acquire);
        if (t == h) {
            if (atomic_load(&g_stop)) break;
            uint32_t s = atomic_load(&g_cseq);
            atomic_store(&g_csleep, 1);
            atomic_thread_fence(memory_order_seq_cst);
            if (atomic_load(&g_head) == t) {
                atomic_fetch_add(&g_sleeps, 1);
                if (fwait(&g_cseq, s, 2000) && errno == ETIMEDOUT && atomic_load(&g_head) != t && !atomic_load(&g_stop)) atomic_fetch_add(&g_lost, 1);   // calls waited and nobody woke it
            }
            atomic_store(&g_csleep, 0);
            continue;
        }
        while (t != h) {
            uint64_t n = ring[(t % RING) / 8];
            if (n != want) { CHECK(0, "call %llu taken where %llu was due", (unsigned long long)n, (unsigned long long)want); want = n; }
            want++; t += REC;
            if (t == h || atomic_load_explicit(&g_pwait, memory_order_relaxed)) {
                atomic_store(&g_tail, t);
                atomic_thread_fence(memory_order_seq_cst);
                if (atomic_load(&g_pwait) && t >= atomic_load(&g_pwant)) { atomic_fetch_add(&g_pseq, 1); fwake(&g_pseq); }
                if (t == h) h = atomic_load_explicit(&g_head, memory_order_acquire);
            }
        }
    }
    return NULL;
}

static void run(const char *what, uint64_t coalesce, uint64_t batch, int calls, int pause_every) {
    memset(&g_ew, 0, sizeof g_ew); g_head = g_tail = 0; g_ph = g_pub = 0; g_batch = batch; g_stop = 0; g_lost = g_timeouts_p = g_sleeps = 0; g_csleep = g_pwait = 0;
    encwake_config(&g_ew, coalesce, batch);
    pthread_t c; pthread_create(&c, NULL, consumer, NULL);
    uint64_t r = 0x9e3779b97f4a7c15ull;
    for (int i = 0; i < calls; i++) {
        put((uint64_t)i);
        r ^= r << 13; r ^= r >> 7; r ^= r << 17;
        if (r % 700 == 0) sync_();                                   // a part's end, a sync
        if (pause_every && r % (uint64_t)pause_every == 0) { struct timespec ts = {0, 30000}; nanosleep(&ts, NULL); }   // the replay off doing other work: the encoder catches up and sleeps
    }
    sync_();
    CHECK(atomic_load(&g_tail) == g_ph, "%s: the last flush left %llu bytes", what, (unsigned long long)(g_ph - atomic_load(&g_tail)));
    atomic_store(&g_stop, 1); atomic_fetch_add(&g_cseq, 1); fwake(&g_cseq); pthread_join(c, NULL);
    CHECK(!g_lost, "%s: %llu lost wakeups (the encoder slept out its timeout with calls waiting)", what, (unsigned long long)g_lost);
    CHECK(!g_timeouts_p, "%s: %llu flushes waited out their timeout", what, (unsigned long long)g_timeouts_p);
    printf("  %-28s %7d calls: encoder sleeps %6llu, wakes %6llu, hand-offs left asleep %6llu, final size %llu\n", what, calls, (unsigned long long)g_sleeps,
           (unsigned long long)g_ew.wakes, (unsigned long long)g_ew.skips, (unsigned long long)g_ew.cur);
}

int main(void) {
    printf("t_android_encwake: the encoder hand-off with wake coalescing\n");
    run("off (every hand-off)", 0, 8192, 200000, 9);
    run("32 KB", 32768, 8192, 200000, 9);
    run("64 KB", 65536, 8192, 200000, 9);
    run("256 KB (ring 64 KB: full)", 262144, 8192, 200000, 9);   // larger than the ring: only flushes and full-ring waits wake it
    run("64 KB, batch 0 (each call)", 65536, 0, 100000, 5);
    run("64 KB, no pauses", 65536, 8192, 300000, 0);
    if (fails) { printf("t_android_encwake: %d failures\n", fails); return 1; }
    printf("t_android_encwake: all checks passed\n");
    return 0;
}
