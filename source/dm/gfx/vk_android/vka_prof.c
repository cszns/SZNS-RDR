// SEASONS RDR [engine]: DM_RDR_PROF, an in-process sampling profiler (no root, no perf_event_open, which apps may not use).
// DM_RDR_PROF=1 samples at 500 Hz of each thread's own CPU time (=<n> with n from 50 to 2000: that rate). Each thread of the process (the Java runtime's own threads
// left out by name) gets a POSIX timer on its CPU-time clock that sends SIGPROF to that thread (timer_create on the thread's CPU clock, SIGEV_THREAD_ID): a thread is
// sampled only while it runs, in proportion to the CPU it uses. The handler stores the interrupted PC and the link register (x30: the caller of a leaf, or of a libc
// call) in the thread's ring and returns; no unwinding, no allocation, no lock. A low-priority thread (vk-prof) does the rest every 300 frames, off the frame path: it places
// timers on new threads, drains the rings and groups the samples:
//   - host code in libnxhost: by function, the function found from the library's .eh_frame_hdr table (every function's start, loaded with the library), printed as
//     libnxhost+<offset> (the APK's library is stripped: dm/tools/rdr_prof_symbolize.py names the offsets from the build's symbol map);
//   - other libraries (libc, the Vulkan driver, libart): by the nearest exported symbol (dladdr), else by library and 4 KiB page;
//   - guest code (the game's rewritten modules): by PC, as module+offset with the nearest function symbol of the module when it has one; the rewriter's patch area
//     (spin-loop copies, trampolines) is counted apart;
//   - waiting: samples in the host functions where a guest thread spins, yields or sleeps in steps (hle_thread.c dm_rdr_prof_wait_fns), also when the PC is in libc
//     and the caller is one of them (sched_yield, nanosleep).
// The log gets [rdr-prof] lines: per thread its samples, CPU ms a frame and how it splits, then its top 25 host / library functions and top 20 guest PCs, each with its
// share of that thread. A signal can interrupt a system call the thread is making; SA_RESTART restarts most, and the host's waits loop on their condition
#if defined(__ANDROID__)
#include "vka.h"
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

uint64_t vka_frame(void);
int dm_rdr_prof_wait_fns(const void **out, int max);   // hle_thread.c

enum { PF_SLOTS = 64, PF_RING = 8192 };   // 8192: 16 s of a thread busy all the time at 500 Hz, more than the longest report interval (15 s)
typedef struct { _Atomic uint32_t w; uint32_t r; int tid, live; timer_t t; char name[16]; uint64_t pc[PF_RING], lr[PF_RING]; } pf_slot;
static pf_slot *g_pf; static int g_hz;
int vka_rdr_prof_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_RDR_PROF"); int n = e ? atoi(e) : 0; v = n > 0; g_hz = n >= 50 ? (n > 2000 ? 2000 : n) : 500; } return v; }

static void on_prof(int sig, siginfo_t *si, void *ucv) {   // async-signal-safe: two stores and an atomic add
    (void)sig;
    int s = si->si_value.sival_int; if (s < 0 || s >= PF_SLOTS || !g_pf) return;
    ucontext_t *uc = ucv; pf_slot *p = &g_pf[s];
    uint32_t i = atomic_fetch_add_explicit(&p->w, 1, memory_order_relaxed) % PF_RING;
    p->pc[i] = uc->uc_mcontext.pc; p->lr[i] = uc->uc_mcontext.regs[30];
}

// ---- libnxhost's functions, from .eh_frame_hdr (its binary search table: initial location, FDE, both relative to the header, sorted) ----
// (the host's dm.h has its own minimal ELF types, so <elf.h> / <link.h> are not included: the library's own ELF and program headers are read through these)
typedef struct { uint8_t ident[16]; uint16_t type, machine; uint32_t version; uint64_t entry, phoff, shoff; uint32_t flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; } pf_ehdr;
typedef struct { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz, align; } pf_phdr;
enum { PF_PT_GNU_EH_FRAME = 0x6474e550, PF_STT_FUNC = 2 };
static uintptr_t g_lib_base; static const uint8_t *g_ehh; static const int32_t *g_eht; static uint32_t g_ehn;
static void eh_init(void) {
    Dl_info di; if (!dladdr((void *)(uintptr_t)&eh_init, &di) || !di.dli_fbase) return;
    g_lib_base = (uintptr_t)di.dli_fbase;   // the library is mapped from offset 0: its ELF header and program headers are in its first page
    const pf_ehdr *eh = (const pf_ehdr *)g_lib_base;
    if (memcmp(eh->ident, "\x7f" "ELF", 4) || eh->phentsize != sizeof(pf_phdr)) return;
    const pf_phdr *ph = (const pf_phdr *)(g_lib_base + eh->phoff);
    for (int i = 0; i < eh->phnum; i++) if (ph[i].type == PF_PT_GNU_EH_FRAME) g_ehh = (const uint8_t *)(g_lib_base + ph[i].vaddr);
    if (!g_ehh || g_ehh[0] != 1 || g_ehh[3] != 0x3b || (g_ehh[2] & 0x0f) != 0x03) { VLOG("[rdr-prof] no usable .eh_frame_hdr in libnxhost (functions shown by 64-byte block)"); g_ehh = NULL; return; }
    int ptr_size = (g_ehh[1] & 0x0f) == 0x0b || (g_ehh[1] & 0x0f) == 0x03 ? 4 : 8;   // the eh_frame pointer's encoding: sdata4 / udata4 or 8 bytes
    const uint8_t *q = g_ehh + 4 + ptr_size; memcpy(&g_ehn, q, 4); g_eht = (const int32_t *)(q + 4);
}
static uintptr_t host_fn(uintptr_t pc) {   // the start of the libnxhost function holding pc (absolute), 0 when not found
    if (!g_ehh || !g_ehn) return pc & ~(uintptr_t)63;
    int64_t rel = (int64_t)(pc - (uintptr_t)g_ehh); uint32_t lo = 0, hi = g_ehn;
    if (rel < g_eht[0]) return 0;
    while (hi - lo > 1) { uint32_t mid = (lo + hi) / 2; if (g_eht[2 * mid] <= rel) lo = mid; else hi = mid; }
    return (uintptr_t)g_ehh + g_eht[2 * lo];
}
static int in_lib(uintptr_t pc) { Dl_info di; return dladdr((void *)pc, &di) && (uintptr_t)di.dli_fbase == g_lib_base; }
static uintptr_t g_wait_fn[8]; static int g_nwait;
static int is_wait(uintptr_t fn) { for (int i = 0; i < g_nwait; i++) if (fn && fn == g_wait_fn[i]) return 1; return 0; }

// ---- threads and timers ----
static int skip_name(const char *n) {   // the Java runtime's and the platform's own threads, and this profiler
    static const char *const x[] = {"Binder", "binder", "HeapTaskDaemon", "ReferenceQueueD", "FinalizerDaemon", "FinalizerWatchd", "Signal Catcher", "Jit thread", "Profile Saver",
                                    "RenderThread", "hwui", "perfetto", "ADB-JDWP", "vk-prof", "queued-work", "Thread-", "android.", "OkHttp", "mali-", "GLThread"};
    for (size_t i = 0; i < sizeof x / sizeof x[0]; i++) if (!strncmp(n, x[i], strlen(x[i]))) return 1;
    return 0;
}
static void place_timers(void) {
    DIR *d = opendir("/proc/self/task"); if (!d) return;
    int seen[256], ns = 0; struct dirent *de; int self = (int)gettid();
    while ((de = readdir(d))) {
        int tid = atoi(de->d_name); if (tid <= 0 || tid == self) continue;
        if (ns < 256) seen[ns++] = tid;
        int have = 0; for (int s = 0; s < PF_SLOTS; s++) if (g_pf[s].live && g_pf[s].tid == tid) { have = 1; break; }
        if (have) continue;
        char p[64], name[32] = ""; snprintf(p, sizeof p, "/proc/self/task/%d/comm", tid);
        FILE *f = fopen(p, "re"); if (f) { if (fgets(name, sizeof name, f)) name[strcspn(name, "\n")] = 0; fclose(f); }
        if (skip_name(name)) continue;
        int s = -1; for (int i = 0; i < PF_SLOTS; i++) if (!g_pf[i].live) { s = i; break; }
        if (s < 0) break;
        struct sigevent ev; memset(&ev, 0, sizeof ev);
        ev.sigev_notify = SIGEV_THREAD_ID; ev.sigev_signo = SIGPROF; ev.sigev_value.sival_int = s;
#ifdef sigev_notify_thread_id
        ev.sigev_notify_thread_id = tid;
#else
        ev._sigev_un._tid = tid;
#endif
        clockid_t clk = (clockid_t)(((~(unsigned)tid) << 3) | 6);   // the thread's CPU-time clock (Linux MAKE_THREAD_CPUCLOCK, CPUCLOCK_SCHED)
        timer_t t;
        if (timer_create(clk, &ev, &t)) { static int n; if (n++ < 4) VLOG("[rdr-prof] no timer for thread %s %d (errno %d)", name, tid, errno); continue; }
        pf_slot *ps = &g_pf[s]; atomic_store(&ps->w, 0); ps->r = 0; ps->tid = tid; ps->t = t; snprintf(ps->name, sizeof ps->name, "%s", name);
        long per = 1000000000L / g_hz; struct itimerspec it = {{per / 1000000000L, per % 1000000000L}, {per / 1000000000L, per % 1000000000L}};
        if (timer_settime(t, 0, &it, NULL)) { timer_delete(t); continue; }
        ps->live = 1;
    }
    closedir(d);
    for (int s = 0; s < PF_SLOTS; s++) if (g_pf[s].live) {   // threads gone: their timers deleted
        int alive = 0; for (int i = 0; i < ns; i++) if (seen[i] == g_pf[s].tid) { alive = 1; break; }
        if (!alive) { timer_delete(g_pf[s].t); g_pf[s].live = 0; }
    }
}

// ---- grouping ----
typedef struct { uint64_t key; uint32_t n; uint8_t kind; } hent;   // kind: 1 host, 2 library, 3 guest, 4 guest patch area
enum { HN = 8192 };
static hent g_h[HN];
static void h_add(uint64_t key, uint8_t kind) {
    uint32_t i = (uint32_t)((key * 0x9e3779b97f4a7c15ull) >> 51) & (HN - 1);
    for (int k = 0; k < HN; k++, i = (i + 1) & (HN - 1)) { if (!g_h[i].n) { g_h[i].key = key; g_h[i].kind = kind; g_h[i].n = 1; return; } if (g_h[i].key == key && g_h[i].kind == kind) { g_h[i].n++; return; } }
}
static int by_n(const void *a, const void *b) { return (int)((const hent *)b)->n - (int)((const hent *)a)->n; }
static void guest_name(uintptr_t pc, char *o, size_t on, int *patch) {
    module_t *m = module_of((void *)pc); *patch = 0;
    if (!m) { snprintf(o, on, "?%#lx", (unsigned long)pc); return; }
    int64_t off = (int64_t)(pc - (uintptr_t)m->base);
    if (off < 0 || (uint64_t)off >= m->size || (m->patch_off >= 0 && off >= m->patch_off && (uint64_t)off < (uint64_t)m->patch_off + m->patch_len)) *patch = 1;
    const char *best = NULL; uint64_t bv = 0;   // the function symbol with the largest start at or below off that does not end before it
    if (!*patch && m->symtab && m->strtab) for (unsigned i = 0; i < m->nsym; i++) { const Elf64_Sym *s = &m->symtab[i];
        if ((s->st_info & 0xf) != PF_STT_FUNC || !s->st_value || s->st_value > (uint64_t)off || s->st_value < bv) continue;
        if (s->st_size && (uint64_t)off >= s->st_value + s->st_size) continue;
        bv = s->st_value; best = m->strtab + s->st_name; }
    if (best) snprintf(o, on, "%s+%#llx (%s+%#llx)", m->name, (unsigned long long)off, best, (unsigned long long)((uint64_t)off - bv));
    else snprintf(o, on, "%s+%#llx%s", m->name, (unsigned long long)off, *patch ? " (patch area)" : "");
}
static void lib_name(uintptr_t pc, char *o, size_t on) {
    Dl_info di; if (!dladdr((void *)pc, &di)) { snprintf(o, on, "?%#lx", (unsigned long)pc); return; }
    const char *b = di.dli_fname ? strrchr(di.dli_fname, '/') : NULL; b = b ? b + 1 : di.dli_fname ? di.dli_fname : "?";
    if ((uintptr_t)di.dli_fbase == g_lib_base) { snprintf(o, on, "libnxhost+%#lx", (unsigned long)(pc - g_lib_base)); return; }
    if (di.dli_sname && pc - (uintptr_t)di.dli_saddr < 65536) snprintf(o, on, "%s:%s", b, di.dli_sname);
    else snprintf(o, on, "%s+%#lx", b, (unsigned long)((pc - (uintptr_t)di.dli_fbase) & ~(uintptr_t)4095));
}
static void report(uint64_t frames, double secs) {
    struct { int s; uint32_t n; } th[PF_SLOTS]; int nth = 0; uint64_t all = 0;
    static uint32_t cnt[PF_SLOTS];
    for (int s = 0; s < PF_SLOTS; s++) { pf_slot *p = &g_pf[s]; uint32_t w = atomic_load(&p->w); cnt[s] = w - p->r; if (cnt[s] > PF_RING) { p->r = w - PF_RING; cnt[s] = PF_RING; } all += cnt[s]; if (cnt[s]) th[nth++] = (typeof(th[0])){s, cnt[s]}; }
    for (int a = 0; a < nth; a++) for (int b = a + 1; b < nth; b++) if (th[b].n > th[a].n) { typeof(th[0]) x = th[a]; th[a] = th[b]; th[b] = x; }
    double per_ms = 1000.0 / g_hz;
    VLOG("[rdr-prof] %.1f s, %llu frames, %d threads sampled at %d Hz of their CPU, %llu samples (≈ %.0f ms CPU)", secs, (unsigned long long)frames, nth, g_hz, (unsigned long long)all, all * per_ms);
    for (int t = 0; t < nth && t < 16; t++) {
        pf_slot *p = &g_pf[th[t].s]; uint32_t n = th[t].n; if (n * 100 < all) break;
        memset(g_h, 0, sizeof g_h); uint32_t c_guest = 0, c_patch = 0, c_wait = 0, c_host = 0, c_lib = 0;
        for (uint32_t k = 0; k < n; k++) {
            uint32_t i = (p->r + k) % PF_RING; uintptr_t pc = p->pc[i], lr = p->lr[i];
            module_t *m = module_of((void *)pc);
            if (m) { int64_t off = (int64_t)(pc - (uintptr_t)m->base);
                int patch = off < 0 || (uint64_t)off >= m->size || (m->patch_off >= 0 && off >= m->patch_off && (uint64_t)off < (uint64_t)m->patch_off + m->patch_len);
                if (patch) c_patch++; else c_guest++; h_add(pc & ~(uintptr_t)3, patch ? 4 : 3); continue; }
            if (in_lib(pc)) { uintptr_t f = host_fn(pc); if (is_wait(f)) { c_wait++; h_add(f, 1); } else { c_host++; h_add(f, 1); } continue; }
            if (in_lib(lr) && is_wait(host_fn(lr))) { c_wait++; h_add(host_fn(lr), 1); continue; }
            c_lib++; Dl_info di; uintptr_t key = dladdr((void *)pc, &di) && di.dli_sname && pc - (uintptr_t)di.dli_saddr < 65536 ? (uintptr_t)di.dli_saddr : (pc & ~(uintptr_t)4095);
            h_add(key, 2);
        }
        p->r += n;
        VLOG("[rdr-prof] thread %s %d: %u samples, ≈ %.2f ms CPU a frame; guest code %.0f%%, guest patch area (spin-loop copies, trampolines) %.0f%%, waiting (spin gate, yield, stepped sleeps) %.0f%%, host %.0f%%, libraries and driver %.0f%%",
             p->name, p->tid, n, frames ? n * per_ms / frames : 0, 100.0 * c_guest / n, 100.0 * c_patch / n, 100.0 * c_wait / n, 100.0 * c_host / n, 100.0 * c_lib / n);
        static hent top[HN]; int nt = 0; for (int i = 0; i < HN; i++) if (g_h[i].n) top[nt++] = g_h[i];
        qsort(top, (size_t)nt, sizeof top[0], by_n);
        char line[2400]; size_t o = 0; int k = 0;
        for (int i = 0; i < nt && k < 25 && o + 1 < sizeof line; i++) { if (top[i].kind > 2) continue; char nm[160];
            if (top[i].kind == 1) snprintf(nm, sizeof nm, "libnxhost+%#lx%s", (unsigned long)(top[i].key - g_lib_base), is_wait(top[i].key) ? " (wait)" : ""); else lib_name(top[i].key, nm, sizeof nm);
            o += (size_t)snprintf(line + o, sizeof line - o, "%s %s %.1f%%", k ? "," : "", nm, 100.0 * top[i].n / n); k++; }
        if (k) VLOG("[rdr-prof] thread %s %d host and library functions:%s", p->name, p->tid, line);
        o = 0; k = 0;
        for (int i = 0; i < nt && k < 20 && o + 1 < sizeof line; i++) { if (top[i].kind < 3) continue; char nm[200]; int patch; guest_name(top[i].key, nm, sizeof nm, &patch);
            o += (size_t)snprintf(line + o, sizeof line - o, "%s %s %.1f%%", k ? "," : "", nm, 100.0 * top[i].n / n); k++; }
        if (k) VLOG("[rdr-prof] thread %s %d guest PCs:%s", p->name, p->tid, line);
    }
    for (int s = 0; s < PF_SLOTS; s++) g_pf[s].r = atomic_load(&g_pf[s].w);   // (threads below the 1 % line: their samples dropped)
}
void vka_rdr_replay_report(uint64_t frames);   // vka_rdr.c (item 3's counters, printed with the profile)
static void *prof_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-prof"); setpriority(PRIO_PROCESS, 0, 10);
    uint64_t f0 = vka_frame(), t0 = now_ns(), tp = 0;
    uint64_t tmax = (uint64_t)(0.9e9 * PF_RING / g_hz); if (tmax > 15000000000ull) tmax = 15000000000ull;   // before a busy thread's ring wraps
    for (;;) {   // a report every 300 frames (or after 15 s, less above 500 Hz, when frames are slow: loading), new threads looked for every 5 s
        uint64_t t = now_ns(), f = vka_frame();
        if (t - tp >= 5000000000ull) { place_timers(); tp = t; }
        if (f - f0 >= 300 || t - t0 >= tmax) { report(f - f0, (t - t0) / 1e9); vka_rdr_replay_report(f - f0); f0 = f; t0 = t; }
        struct timespec ts = {0, 250000000}; nanosleep(&ts, NULL);
    }
    return NULL;
}
void vka_rdr_prof_start(void) {
    if (!vka_rdr_prof_on()) return;
    g_pf = calloc(PF_SLOTS, sizeof *g_pf); if (!g_pf) return;
    eh_init();
    const void *w[8]; g_nwait = dm_rdr_prof_wait_fns(w, 8); for (int i = 0; i < g_nwait; i++) g_wait_fn[i] = host_fn((uintptr_t)w[i]) ? host_fn((uintptr_t)w[i]) : (uintptr_t)w[i];
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = on_prof; sa.sa_flags = SA_SIGINFO | SA_RESTART | SA_ONSTACK; sigemptyset(&sa.sa_mask);
    if (sigaction(SIGPROF, &sa, NULL)) { VLOG("[rdr-prof] SIGPROF handler not set (errno %d)", errno); return; }
    pthread_t th; if (pthread_create(&th, NULL, prof_main, NULL)) return; pthread_detach(th);
    VLOG("[rdr-prof] on: %d Hz of each thread's CPU time; libnxhost at %#lx, %u functions in its .eh_frame_hdr; reports every 300 frames (15 s at most)", g_hz, (unsigned long)g_lib_base, g_ehn);
}
#endif
