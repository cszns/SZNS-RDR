"""Run the production encoder ring and futex handshake on Linux; mock only driver calls and AArch64 WFE.

By Nociif, from 71f6a73a on branch fix/mkw of inazuma2k8/BananaNative, without its DM_VK_ENC_WAKE part (not in this change).
"""
from pathlib import Path
import shutil
import sys
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


class EncoderWait(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cc"), "C compiler required")
    @unittest.skipUnless(sys.platform.startswith("linux"), "needs Linux (linux/futex.h, the encoder's futex)")
    def test_ring_sleep_flush_and_wrap(self):
        vk = ROOT / "dm/gfx/vk_android"
        src = (vk / "vka_enc.c").read_text()
        ids = src[src.index("#define ENC_FNS("):src.index("#define ENC_REAL(")]
        sync_start = src.index("void vka_enc_sync(void) {")
        sync = src[sync_start:src.index("void vka_enc_wake_stats(", sync_start)]
        ring = src[src.index("enum { RING ="):src.index("// ---------- The records:")]
        # Observe entry after the worker's head recheck, then execute the actual
        # futex. This distinguishes a parked consumer from a merely set sleep flag.
        ring = ring.replace("static long fwait(", "static long fwait_real(", 1)
        wake = ring.index("static void fwake(")
        ring = ring[:wake] + r'''
        static _Atomic int consumer_waiting;
        static long fwait(_Atomic uint32_t *a, uint32_t v) {
            if (a != &g_cseq) return fwait_real(a, v);
            atomic_store(&consumer_waiting, 1);
            long result = fwait_real(a, v);
            int error = errno;
            atomic_store(&consumer_waiting, 0);
            errno = error;
            return result;
        }
        ''' + ring[wake:]
        a = ring.index("static inline uint64_t wait_change(")
        b = ring.index("static uint64_t mono_ns(", a)
        # Linux x86 has no WFE: model an event-stream wake at 100 us. Keep all
        # production publication, flag/sequence ordering, futex and ring code.
        ring = ring[:a] + r'''
        static _Atomic unsigned monitor_waits, producer_waits;
        static _Atomic int release_on_producer_spin;
        static inline uint64_t wait_change(_Atomic uint64_t *a, uint64_t old) {
            if (a == &g_head) atomic_fetch_add(&monitor_waits, 1);
            if (a == &g_tail) {
                atomic_fetch_add(&producer_waits, 1);
                atomic_store(&release_on_producer_spin, 0);
            }
            uint64_t v = atomic_load_explicit(a, memory_order_acquire);
            if (v == old) { struct timespec ts = {0, 100000}; nanosleep(&ts, NULL); }
            return v;
        }
        ''' + ring[b:]
        # PEANUTS(upstream-candidate): include the worker's real tail batching and statistics, with a portable counter.
        start = src.index("static _Atomic uint32_t g_tail_every")
        worker = src[start:src.index("// ---------- Interface", start)]
        counter = worker.index("static inline uint64_t enc_cnt(")
        worker = worker[:counter] + "#define enc_cnt mono_ns\n" + worker[worker.index("#define KADD", counter):]
        pre = r'''
        #define _GNU_SOURCE
        #include <assert.h>
        #include <errno.h>
        #include <linux/futex.h>
        #include <pthread.h>
        #include <sched.h>
        #include <stdatomic.h>
        #include <stdint.h>
        #include <stdio.h>
        #include <stdlib.h>
        #include <string.h>
        #include <sys/resource.h>
        #include <sys/syscall.h>
        #include <time.h>
        #include <unistd.h>
        #include "vka_encwake.h"
        typedef void *VkCommandBuffer;
        #define VLOG(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
        #define VRED(...) do { fprintf(stderr, __VA_ARGS__); abort(); } while (0)
        static void vka_fp_host(const char *thread) { (void)thread; }
        static void vka_perf_thread(int nice) { (void)nice; }
        static int vka_rdr_prof_on(void) { return 1; }
        '''
        driver = r'''
        static uint64_t expected;
        static void run(const hdr *r) {
            while (atomic_load(&release_on_producer_spin)) sched_yield();
            const uint64_t *p = (const uint64_t *)(r + 1);
            assert(r->id == E_CALL && p[0] == expected++);
            for (unsigned i = 1; i < (r->size - sizeof *r) / sizeof *p; ++i)
                assert(p[i] == (p[0] ^ (UINT64_C(0x8123987654321000) + i)));
        }
        '''
        post = r'''
        static void idle(void) {
            uint64_t t0 = mono_ns();
            while (!atomic_load(&consumer_waiting) || !atomic_load(&g_csleep)) {
                assert(mono_ns() - t0 < 2000000000);
                sched_yield();
            }
        }
        static void record(uint64_t seq) {
            size_t n = 64 + seq % 31 * 8;
            hdr *r = rec_alloc(E_CALL, n);
            uint64_t *p = (uint64_t *)(r + 1); p[0] = seq;
            for (unsigned i = 1; i < (n - sizeof *r) / sizeof *p; ++i)
                p[i] = seq ^ (UINT64_C(0x8123987654321000) + i);
            rec_done(n);
        }
        int main(void) {
            assert(!setenv("DM_RDR_ENC_NICE", "0", 1));
            assert(!setenv("DM_RDR_ENC_PROFILE", "1", 1));
            assert(!setenv("DM_RDR_ENC_WAIT_STATS", "1", 1));
            g_ring = malloc(RING); assert(g_ring);
            pthread_t th; assert(!pthread_create(&th, NULL, enc_main, NULL));
            idle();
            // A 200 us deadline cannot turn into 64 event-stream wakes.
            assert(atomic_load(&monitor_waits) <= 4);
            atomic_store_explicit(&g_consumer_spin_ns, 0, memory_order_relaxed);
            atomic_store_explicit(&g_spin_ns, 0, memory_order_relaxed);
            unsigned before = atomic_load(&monitor_waits), producer = atomic_load(&producer_waits);
            // A record below the normal batch threshold must be forced out by sync.
            record(0); assert(atomic_load(&g_head) == 0);
            wait_tail(g_ph); idle();
            assert(atomic_load(&monitor_waits) == before);
            assert(atomic_load(&producer_waits) == producer);
            // Hold the callback until the producer enters its monitor wait.
            // Give this positive control a non-expiring budget rather than
            // depending on the host getting scheduled in a 200 us window.
            atomic_store(&g_spin_ns, UINT64_MAX);
            atomic_store(&release_on_producer_spin, 1);
            uint64_t seq = 1;
            record(seq++); wait_tail(g_ph); idle();
            assert(atomic_load(&producer_waits) > producer);
            assert(atomic_load(&monitor_waits) == before);
            atomic_store(&g_spin_ns, 0);

            // Publish a small batch but leave the consumer asleep until sync.
            g_batch = 0;
            encwake_config(&g_ew, 4096, 64);
            uint32_t wake = atomic_load(&g_cseq);
            uint64_t skips = g_ew.skips, wakes = g_ew.wakes, tail = atomic_load(&g_tail);
            record(seq++);
            assert(g_pub == g_ph && atomic_load(&g_head) == g_ph);
            assert(g_ew.skips == skips + 1 && g_ew.held && g_ew.wakes == wakes);
            assert(atomic_load(&g_csleep) && atomic_load(&g_tail) == tail);
            assert(atomic_load(&g_cseq) == wake);
            vka_enc_sync(); idle();
            assert(atomic_load(&g_cseq) == wake + 1 && g_ew.wakes == wakes + 1);
            assert(!g_ew.held && !g_ew.flush_held && atomic_load(&g_tail) == g_ph);

            // Two small publications crossing the threshold wake without a flush.
            encwake_config(&g_ew, 128, 64);
            wake = atomic_load(&g_cseq);
            skips = g_ew.skips; wakes = g_ew.wakes;
            record(seq++);
            assert(g_ew.skips == skips + 1 && g_ew.held && atomic_load(&g_cseq) == wake);
            record(seq++);
            assert(g_ew.wakes == wakes + 1 && atomic_load(&g_cseq) == wake + 1);
            vka_enc_sync(); idle();

            // Wake a sleeping consumer with a run of ordinary batches.
            encwake_config(&g_ew, 0, 4096);
            g_batch = 4096;
            for (; seq < 500; seq++) record(seq);
            wait_tail(g_ph); idle();
            // Many transitions between idle, publishing, and producer tail waits.
            g_batch = 0;
            for (; seq < 20000; seq++) {
                if (!(seq % 97)) atomic_store_explicit(&g_spin_ns, seq % 2 ? 200000 : 0, memory_order_relaxed);
                if (!(seq % 113)) atomic_store_explicit(&g_consumer_spin_ns, seq % 2 ? 0 : 200000, memory_order_relaxed);
                record(seq);
                if (!(seq % 7)) wait_tail(g_ph);
            }
            // Fill past ring capacity with pending unpublished data: rec_alloc must
            // flush before waiting for room. Unequal record sizes force wrap padding.
            g_batch = RING * 2;
            for (; seq < 250000; seq++) record(seq);
            wait_tail(g_ph); idle();
            assert(atomic_load(&g_tail) == g_ph && expected == seq && g_ph > RING * 4);
            assert(atomic_load(&g_cmd_n[E_CALL]) == seq);
            assert(__atomic_load_n(&g_kn[E_CALL], __ATOMIC_RELAXED) == seq);
            assert(__atomic_load_n(&g_ktn[E_CALL], __ATOMIC_RELAXED) == seq / 16);
            assert(atomic_load(&g_rdr_sleep_count) > 0);
            puts("production ring: independent spin, coalescing, forced wake, payload, capacity and wrap passed");
            return 0;
        }
        '''
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "encoder.c"
            binary = Path(tmp) / "encoder"
            source.write_text(pre + ids + ring + driver + worker + sync + post)
            subprocess.run(["cc", "-O2", "-g", "-std=c11", "-Wall", "-Wextra",
                            "-Wno-unused-function", "-Wno-unused-variable", "-Werror",
                            "-pthread", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            "-I", str(vk), str(source), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], timeout=20, check=True)


if __name__ == "__main__":
    unittest.main()
