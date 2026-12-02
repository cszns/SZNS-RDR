// SEASONS RDR: the Vulkan layer's part of the [rdr-telemetry] summary, once every 300 frames with DM_RDR_TELEMETRY=1 (hle_nvn.c power_line calls vka_rdr_summary on the
// game's presenting thread): the display rate (asked and measured, DM_RDR_FRAMERATE), and the per-item lines the Blitz switches add below it
#if defined(__ANDROID__)
#include "vka.h"
#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include <stdlib.h>
#include <sched.h>
#include <errno.h>
#include <sys/resource.h>
#include <unistd.h>
#include "vka_cpuset.h"   // SEASONS RDR (SZNSxAtlas L): DM_RDR_CPUSET
#include <pthread.h>
#include <time.h>

void vka_present_rates(int *fps, double *hz);   // vka_present.c
int vka_rdr_framerate(void), vka_rdr_framerate_strategy(void);

static void display_line(uint64_t frame) {
    int fps = 0; double hz = 0; vka_present_rates(&fps, &hz);
    int forced = vka_rdr_framerate();
    VLOG("[rdr-telemetry] display up to frame %llu: window rate %d fps%s, panel measured %.2f Hz%s", (unsigned long long)frame, fps,
         forced ? (vka_rdr_framerate_strategy() ? " (DM_RDR_FRAMERATE, change strategy always)" : " (DM_RDR_FRAMERATE, plain setFrameRate)") : "",
         hz, hz > 0 && fps > 0 && hz > fps * 1.5 ? ": the panel runs faster than the game, a late frame costs extra refreshes" : "");
}
// [rdr-gpuparts]: per frame over the last 300 frames: render passes, barriers (full ALL_COMMANDS ones, scoped ones with DM_VK_BAR_SCOPED=1, image layout barriers), the
// submission parts the GPU ran and their busy time (the timestamps vka_exec.c already writes at each part's top and bottom: no extra queries), the longest part
extern uint64_t vka_n_rp, vka_n_bar, vka_n_sbar;   // vka_draw.c, vka_tex.c
extern _Atomic uint64_t vka_n_ibar;
extern _Atomic uint64_t vka_rdr_ls[5], vka_rdr_dc_seen, vka_rdr_dc_applied;   // vka_draw.c (load / store ops; DM_RDR_DONTCARE)
_Atomic uint64_t vka_rdr_part_ns, vka_rdr_parts, vka_rdr_part_max_ns;   // (vka_exec.c gpu_slot_done)
static void gpuparts_line(uint64_t frame, int first) {
    static uint64_t pf, prp, pbar, psbar, pibar, ppns, ppn, pls[5], pds, pda; uint64_t ls[5]; for (int k = 0; k < 5; k++) ls[k] = atomic_load(&vka_rdr_ls[k]);
    uint64_t ds = atomic_load(&vka_rdr_dc_seen), da = atomic_load(&vka_rdr_dc_applied);
    uint64_t rp = vka_n_rp, bar = vka_n_bar, sbar = vka_n_sbar, ibar = atomic_load(&vka_n_ibar), pns = atomic_load(&vka_rdr_part_ns), pn = atomic_load(&vka_rdr_parts);
    uint64_t pmax = atomic_exchange(&vka_rdr_part_max_ns, 0);
    if (!first && frame > pf) {
        double nf = (double)(frame - pf);
        VLOG("[rdr-gpuparts] up to frame %llu, per frame: render passes %.1f, barriers full %.1f / scoped %.1f (DM_VK_BAR_SCOPED %s) / image %.1f; GPU parts %.2f, busy %.2f ms (%.2f ms a part, longest %.2f ms)",
             (unsigned long long)frame, (rp - prp) / nf, (bar - pbar) / nf, (sbar - psbar) / nf, vka_bar_scoped() ? "on" : "off", (ibar - pibar) / nf,
             (pn - ppn) / nf, (pns - ppns) / 1e6 / nf, pn > ppn ? (pns - ppns) / 1e6 / (double)(pn - ppn) : 0.0, pmax / 1e6);
        VLOG("[rdr-gpuparts] up to frame %llu, attachments per frame: load %.1f / clear %.1f / don't care %.1f, store %.1f / don't care %.1f; game discards %.2f, loads skipped (DM_RDR_DONTCARE) %.2f",
             (unsigned long long)frame, (ls[0] - pls[0]) / nf, (ls[1] - pls[1]) / nf, (ls[2] - pls[2]) / nf, (ls[3] - pls[3]) / nf, (ls[4] - pls[4]) / nf, (ds - pds) / nf, (da - pda) / nf);
    }
    memcpy(pls, ls, sizeof pls); pds = ds; pda = da;
    pf = frame; prp = rp; pbar = bar; psbar = sbar; pibar = ibar; ppns = pns; ppn = pn;
}
// [rdr-telemetry] thread CPU: every thread's run time over the last 300 frames from /proc/self/task/<tid>/schedstat (ns, the kernel's per-thread CPU clock, what
// CLOCK_THREAD_CPUTIME_ID reads for the thread itself), the busiest 10 by name: the game's threads, vk-replay, vk-enc, vk-complete, vk-upload, the present, ...
enum { RT_NT = 192 };
static struct { int tid; uint64_t ns; } g_tcpu[RT_NT]; static int g_ntcpu;
static void threads_line(uint64_t frame, int first) {
    static uint64_t pf, pt;
    struct { int tid; uint64_t d; char name[20]; } top[10]; int ntop = 0;
    typeof(g_tcpu) now; int nn = 0;
    DIR *dir = opendir("/proc/self/task"); if (!dir) return;
    struct dirent *de; uint64_t total = 0;
    while ((de = readdir(dir)) && nn < RT_NT) {
        int tid = atoi(de->d_name); if (tid <= 0) continue;
        char p[64], b[96]; snprintf(p, sizeof p, "/proc/self/task/%d/schedstat", tid);
        FILE *f = fopen(p, "re"); if (!f) continue;
        unsigned long long run = 0; int ok = fscanf(f, "%llu", &run) == 1; fclose(f); if (!ok) continue;
        now[nn].tid = tid; now[nn++].ns = run;
        uint64_t prev = 0; int found = 0; for (int i = 0; i < g_ntcpu; i++) if (g_tcpu[i].tid == tid) { prev = g_tcpu[i].ns; found = 1; break; }
        if (!found || run < prev || first) continue;
        uint64_t d = run - prev; total += d;
        int k = ntop < 10 ? ntop++ : -1;
        if (k < 0) { int m = 0; for (int i = 1; i < 10; i++) if (top[i].d < top[m].d) m = i; if (top[m].d >= d) continue; k = m; }
        top[k].tid = tid; top[k].d = d; top[k].name[0] = 0;
        snprintf(p, sizeof p, "/proc/self/task/%d/comm", tid);
        if ((f = fopen(p, "re"))) { if (fgets(b, sizeof b, f)) { b[strcspn(b, "\n")] = 0; snprintf(top[k].name, sizeof top[k].name, "%s", b); } fclose(f); }
    }
    closedir(dir);
    memcpy(g_tcpu, now, sizeof(now[0]) * (size_t)nn); g_ntcpu = nn;
    uint64_t t = now_ns();
    if (!first && frame > pf && t > pt && ntop) {
        for (int i = 0; i < ntop; i++) for (int j = i + 1; j < ntop; j++) if (top[j].d > top[i].d) { typeof(top[0]) x = top[i]; top[i] = top[j]; top[j] = x; }
        double secs = (t - pt) / 1e9, nf = (double)(frame - pf); char line[900]; size_t o = 0;
        for (int i = 0; i < ntop && o + 1 < sizeof line; i++)
            o += (size_t)snprintf(line + o, sizeof line - o, "%s%s %d: %.0f%% (%.2f ms a frame)", i ? ", " : "", top[i].name[0] ? top[i].name : "?", top[i].tid, top[i].d / 1e7 / secs, top[i].d / 1e6 / nf);
        VLOG("[rdr-telemetry] thread CPU up to frame %llu (100%% = one core): all threads %.0f%%; busiest: %s", (unsigned long long)frame, total / 1e7 / secs, line);
    }
    pf = frame; pt = t;
}
// DM_RDR_AFFINITY=<name>=<cpus>[@<nice>]+... (read once, default unset = off): the process's host threads whose name starts with <name> (vk-replay, vk-enc, vk-complete,
// vk-upload, vk-pw-refill, ...) are pinned to <cpus> (a list and ranges, 3-6 or 3,4,5,6, or a hex mask 0x78) and given that nice value (-10 to 19; no realtime policy),
// at the first 300-frame summary and every 300 frames after, so threads started later are placed too. The game's own threads are left to the scheduler (the main thread
// keeps the prime core to itself when the entries leave it out). Each new placement is logged with its result as [rdr-affinity]
enum { AF_N = 12 };
static struct { char name[16]; cpu_set_t set; int nice, has_nice; } g_af[AF_N]; static int g_naf = -1;
// SEASONS RDR [engine] (SZNSxAtlas): <cpus> may also be a token that is worked out on the device instead of a fixed mask: "noprime" = the CPUs this process may run on
// (sched_getaffinity: the app's cpuset) less the fastest group, "mid" = less the fastest and the slowest group. Groups are CPUs of equal cpu_capacity (sysfs; else
// cpuinfo_max_freq). A token that leaves no CPU, or one that removes nothing (a single group), makes no rule. The topology is logged once as [rdr-affinity] topology
static long af_cpu_rank(int c) {   // cpu_capacity, else the max frequency (kHz), else -1
    char p[96]; long v = -1; FILE *f;
    snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpu_capacity", c);
    if ((f = fopen(p, "re"))) { if (fscanf(f, "%ld", &v) != 1) v = -1; fclose(f); }
    if (v < 0) { snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c); if ((f = fopen(p, "re"))) { if (fscanf(f, "%ld", &v) != 1) v = -1; fclose(f); } }
    return v;
}
static int af_token(const char *s, cpu_set_t *set) {   // 1 = a token with at least one CPU, 0 = a token with none, -1 = not a token
    int mid = !strncmp(s, "mid", 3) && (!s[3] || s[3] == '@'), np = !strncmp(s, "noprime", 7) && (!s[7] || s[7] == '@');
    if (!mid && !np) return -1;
    cpu_set_t allowed; CPU_ZERO(set); if (sched_getaffinity(0, sizeof allowed, &allowed)) return 0;
    long rank[64], hi = -1, lo = -1; char topo[400]; size_t o = 0;
    for (int c = 0; c < 64; c++) { rank[c] = CPU_ISSET(c, &allowed) ? af_cpu_rank(c) : -1; if (rank[c] < 0) continue;
        if (hi < 0 || rank[c] > hi) hi = rank[c]; if (lo < 0 || rank[c] < lo) lo = rank[c];
        if (o + 24 < sizeof topo) o += (size_t)snprintf(topo + o, sizeof topo - o, "%scpu%d %ld", o ? ", " : "", c, rank[c]); }
    static int logged; if (!logged) { logged = 1; VLOG("[rdr-affinity] topology (allowed CPUs, cpu_capacity or max kHz): %s", o ? topo : "unknown"); }
    if (hi < 0 || hi == lo) return 0;   // nothing known, or one group: nothing to leave out
    int any = 0; for (int c = 0; c < 64; c++) if (rank[c] >= 0 && rank[c] < hi && (!mid || rank[c] > lo)) { CPU_SET(c, set); any = 1; }
    return any;
}
static int af_cpus(const char *s, cpu_set_t *set) {   // 1 = at least one CPU
    { int k = af_token(s, set); if (k >= 0) return k; }   // SEASONS RDR: noprime / mid
    CPU_ZERO(set); int any = 0;
    if (!strncmp(s, "0x", 2)) { unsigned long long m = strtoull(s, NULL, 16); for (int c = 0; c < 64; c++) if (m >> c & 1) { CPU_SET(c, set); any = 1; } return any; }
    while (*s && *s != '@') {
        char *e; long a = strtol(s, &e, 10), b = a; if (e == s) break;
        if (*e == '-') { const char *f = e + 1; b = strtol(f, &e, 10); if (e == f) b = a; }
        for (long c = a; c <= b && c < CPU_SETSIZE; c++) if (c >= 0) { CPU_SET((int)c, set); any = 1; }
        s = e; if (*s == ',') s++;
    }
    return any;
}
static void af_parse(void) {
    g_naf = 0; const char *e = getenv("DM_RDR_AFFINITY"); if (!e || !*e) return;
    char buf[512]; snprintf(buf, sizeof buf, "%s", e);
    for (char *save = NULL, *it = strtok_r(buf, "+", &save); it && g_naf < AF_N; it = strtok_r(NULL, "+", &save)) {
        char *eq = strchr(it, '='); if (!eq) continue; *eq = 0;
        if (!af_cpus(eq + 1, &g_af[g_naf].set)) { VRED("DM_RDR_AFFINITY: no CPU in '%s' for %s", eq + 1, it); continue; }
        snprintf(g_af[g_naf].name, sizeof g_af[g_naf].name, "%s", it);
        char *at = strchr(eq + 1, '@'); g_af[g_naf].has_nice = at != NULL; if (at) { int n = atoi(at + 1); g_af[g_naf].nice = n < -10 ? -10 : n > 19 ? 19 : n; }
        g_naf++;
    }
    VLOG("[rdr-affinity] %d rule%s from DM_RDR_AFFINITY=%s (%ld CPUs online)", g_naf, g_naf == 1 ? "" : "s", e, sysconf(_SC_NPROCESSORS_ONLN));
}
static int g_af_done[256], g_naf_done;   // threads placed already (tids)
// SEASONS RDR [engine] (SZNSxAtlas L, corrected after the independent review): DM_RDR_CPUSET=noprime (read once; default unset = off, nothing changes). An experiment,
// outside the combined candidate until qualified: every thread of this game process (game threads, the host's, the launcher's Java threads, binder threads) is kept off
// the physical prime core.
//   - The prime core: the one CPU whose cpu_capacity (else cpuinfo_max_freq) is the highest of all, when exactly one CPU has it (SM8650: cpu7). No single such CPU: off.
//   - Each thread keeps its own restrictions: its new mask is its current mask (sched_getaffinity: Android's cpuset, an earlier rule) less the prime core. A thread already
//     off it is left alone; a thread whose mask is the prime core alone is left alone (counted).
//   - Precedence: a thread named by a DM_RDR_AFFINITY rule keeps that rule and is not touched here (the rule may include the prime core on purpose).
//   - Read back each change. The launch policy reconciles on bounded Android activity/window bursts.
//   - The separate legacy noprime mode retains its previous 300-frame cadence.
//   - Attribution: each pass counts the threads whose last CPU (/proc stat field 39) was the prime core; a Perfetto trace gives the full per-CPU picture.
// No system setting, other process, priority or clock is touched; the masks end with the process. [rdr-cpuset] lines whenever a count changes
// Selection is immutable after the host's launch environment is installed.
enum { CS_MODE_OFF, CS_MODE_LAUNCH, CS_MODE_PERIODIC, CS_MODE_UNKNOWN };
static int g_cs_mode;
static pthread_once_t g_cs_mode_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_cs_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_cs_ready, g_cs_attempted;
static int g_cs_prime = -1;
static const char *const cs_mode_name[] = {"off", "launch-noprime", "noprime", "unknown"};
static int rdr_launch_report(void);

static void cs_select_mode(void) {
    const char *mode = getenv("DM_RDR_CPUSET");
    if (!mode || !*mode || !strcmp(mode, "0")) {
        g_cs_mode = CS_MODE_OFF;
        if (mode && rdr_launch_report())
            VLOG("[rdr-launch] scheduling: Android-managed (DM_RDR_CPUSET=%s)", *mode ? mode : "unset");
    }
    else if (!strcmp(mode, "launch-noprime")) g_cs_mode = CS_MODE_LAUNCH;
    else if (!strcmp(mode, "noprime")) g_cs_mode = CS_MODE_PERIODIC;
    else g_cs_mode = CS_MODE_UNKNOWN;
}

int vka_rdr_launch_affinity_owned(void) {
    pthread_once(&g_cs_mode_once, cs_select_mode);
    return g_cs_mode == CS_MODE_LAUNCH;
}
static int af_named(const char *name) { for (int r = 0; r < (g_naf > 0 ? g_naf : 0); r++) if (!strncmp(name, g_af[r].name, strlen(g_af[r].name))) return 1; return 0; }
static long cs_read(int c, const char *leaf) {   // SEASONS RDR (O23): one sysfs number of cpu<c>, -1 when missing or unreadable
    char p[96]; long v = -1; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/%s", c, leaf);
    FILE *f = fopen(p, "re"); if (f) { if (fscanf(f, "%ld", &v) != 1) v = -1; fclose(f); }
    return v;
}
// SEASONS RDR (O23): the prime core from every present CPU, cpu_capacity and cpuinfo_max_freq read separately, twice (cs_pick_prime_safe: never mixed, stable, unique)
static int cs_prime_cpu(int *reason) {
    unsigned char present[64]; long cap1[64], cap2[64], f1[64], f2[64];
    for (int c = 0; c < 64; c++) { char p[64]; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d", c); present[c] = !access(p, F_OK);
        cap1[c] = present[c] ? cs_read(c, "cpu_capacity") : -1; f1[c] = present[c] ? cs_read(c, "cpufreq/cpuinfo_max_freq") : -1; }
    for (int c = 0; c < 64; c++) { cap2[c] = present[c] ? cs_read(c, "cpu_capacity") : -1; f2[c] = present[c] ? cs_read(c, "cpufreq/cpuinfo_max_freq") : -1; }
    return cs_pick_prime_safe(present, cap1, cap2, f1, f2, 64, reason);
}
static int rdr_launch_report(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_RDR_LAUNCH_REPORT"); v = e && atoi(e) != 0; } return v; }   // (O23, the RDR launcher sets it)
// Read the task's start tick from this process. Keep the existing last-CPU
// diagnostic separate from the kernel's effective affinity readback.
static int cs_task_stat(int tid, unsigned long long *start, int *cpu) {
    char path[64], buf[1024];
    snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
    FILE *file = fopen(path, "re");
    if (!file) return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, file);
    fclose(file);
    buf[n] = 0;
    char *tail = strrchr(buf, ')');
    if (!tail) return 0;
    int field = 2, have_start = 0;
    for (char *save = NULL, *t = strtok_r(tail + 1, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
        ++field;
        if (field == 22) {
            char *end;
            *start = strtoull(t, &end, 10);
            if (*end || end == t) return 0;
            have_start = 1;
            if (!cpu) break;
        } else if (field == 39) {
            *cpu = atoi(t);
            break;
        }
    }
    return have_start;
}

static int cs_same_task(pid_t tid, const void *expected) {
    unsigned long long now;
    return cs_task_stat(tid, &now, NULL) && now == *(const unsigned long long *)expected;
}

typedef struct {
    int moved, already, only, refused, different, missing, named, last_prime, error;
} cs_pass_result;

// g_cs_mu serializes startup, the legacy periodic mode and the Android worker.
// Each pass reads current masks and is free to remove only the detected Prime bit.
static void cs_pass(const char *stage, int delayed_pass) {
    struct timespec begin = {0}, end = {0};
    int timed = clock_gettime(CLOCK_MONOTONIC, &begin) == 0;
    DIR *dir = opendir("/proc/self/task");
    if (!dir) {
        VRED("[rdr-cpuset] stage=%s pass=%d effective=unverified (task directory errno %d)",
             stage, delayed_pass, errno);
        return;
    }
    cs_pass_result p = {0};
    struct dirent *entry;
    for (;;) {
        if (delayed_pass && !atomic_load(&g_cs_ready)) { ++p.missing; break; }
        errno = 0;
        entry = readdir(dir);
        if (!entry) {
            p.missing += errno != 0;
            break;
        }
        int tid = atoi(entry->d_name);
        if (tid <= 0) continue;
        unsigned long long start;
        int last_cpu = -1;
        if (!cs_task_stat(tid, &start, &last_cpu)) { ++p.missing; continue; }
        char path[64], name[32];
        snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
        FILE *file = fopen(path, "re");
        if (!file) { ++p.missing; continue; }
        int read_name = fgets(name, sizeof name, file) != NULL;
        fclose(file);
        if (!read_name) { ++p.missing; continue; }
        name[strcspn(name, "\n")] = 0;
        if (last_cpu == g_cs_prime) ++p.last_prime;
        if (af_named(name)) { ++p.named; continue; }
        switch (cs_apply_task_checked(tid, g_cs_prime, &p.error, cs_same_task, &start)) {
            case CS_ALREADY: ++p.already; break;
            case CS_ONLY_PRIME: ++p.only; break;
            case CS_MOVED: ++p.moved; break;
            case CS_REFUSED: ++p.refused; break;
            case CS_DIFFERENT: ++p.different; break;
            case CS_GONE: ++p.missing; break;
        }
    }
    closedir(dir);
    timed = timed && clock_gettime(CLOCK_MONOTONIC, &end) == 0;
    double elapsed_ms = timed ? (end.tv_sec - begin.tv_sec) * 1000.0 + (end.tv_nsec - begin.tv_nsec) / 1e6 : -1;
    int out = cs_apply_outcome(p.moved, p.already, p.only, p.refused, p.different + p.missing);
    static cs_pass_result previous;
    if (strcmp(stage, "periodic") || memcmp(&p, &previous, sizeof p)) {
        previous = p;
        VLOG("[rdr-cpuset] stage=%s pass=%d effective=%s prime=%d moved=%d already=%d only_prime=%d "
             "refused=%d readback_changed=%d unverified=%d named=%d last_prime=%d errno=%d elapsed_ms=%.3f",
             stage, delayed_pass, cs_outcome_name(out), g_cs_prime, p.moved, p.already, p.only,
             p.refused, p.different, p.missing, p.named, p.last_prime, p.error, elapsed_ms);
        if (!strcmp(stage, "launch") && (rdr_launch_report() || out != CS_APPLY_COMPLETE))
            VLOG("[rdr-launch] scheduling outcome: %s, %d verified off cpu%d",
                 cs_outcome_name(out), p.moved + p.already, g_cs_prime);
    }
}

void vka_rdr_cpuset_apply(void) {
    pthread_once(&g_cs_mode_once, cs_select_mode);
    if (g_cs_mode == CS_MODE_OFF ||
        (g_cs_mode != CS_MODE_PERIODIC && atomic_load(&g_cs_attempted))) return;
    pthread_mutex_lock(&g_cs_mu);
    if (!g_cs_attempted) {
        g_cs_attempted = 1;
        const char *mode = cs_mode_name[g_cs_mode];
        int reason = CS_TOPO_OK;
        if (g_cs_mode == CS_MODE_UNKNOWN) {
            VRED("[rdr-cpuset] requested=%s effective=unsupported_mode", mode);
        } else if ((g_cs_prime = cs_prime_cpu(&reason)) < 0) {
            VRED("[rdr-cpuset] requested=%s effective=unsupported_topology (%s)", mode, cs_topo_reason(reason));
        } else {
            if (g_naf < 0) af_parse();
            VLOG("[rdr-cpuset] requested=%s prime=%d verification=pending", mode, g_cs_prime);
            cs_pass("launch", 0);
            if (g_cs_mode == CS_MODE_LAUNCH) atomic_store(&g_cs_ready, 1);
        }
    } else if (g_cs_mode == CS_MODE_PERIODIC && g_cs_prime >= 0) {
        cs_pass("periodic", 0);
    }
    pthread_mutex_unlock(&g_cs_mu);
}

__attribute__((visibility("default"))) int nxhost_rdr_affinity_ready(void) {
    return atomic_load(&g_cs_ready);
}

void vka_rdr_replay_priority_recheck(void);

__attribute__((visibility("default"))) void nxhost_rdr_affinity_reconcile(int pass) {
    if (pass < 1 || pass > 8 || !nxhost_rdr_affinity_ready()) return;
    pthread_mutex_lock(&g_cs_mu);
    if (nxhost_rdr_affinity_ready()) {
        cs_pass("runtime", pass);
        vka_rdr_replay_priority_recheck();
    }
    pthread_mutex_unlock(&g_cs_mu);
}

__attribute__((visibility("default"))) void nxhost_rdr_affinity_shutdown(void) {
    atomic_store(&g_cs_ready, 0);
}
void vka_rdr_affinity_tick(void) {
    vka_rdr_cpuset_apply();   // launch mode returns here without enumeration after initialization
    { static int reported; if (!reported && rdr_launch_report()) { reported = 1; uint64_t vka_enc_total(void); const char *e = getenv("DM_VK_ENC"); uint64_t n = vka_enc_total();   // SEASONS RDR (O23): once, the encoder actually used
        VLOG("[rdr-launch] encoder: %s (DM_VK_ENC=%s; %llu commands through the encoder thread so far)", n ? "threaded" : "inline (the replay thread records directly)", e && *e ? e : "unset", (unsigned long long)n); } }
    if (g_naf < 0) af_parse();
    if (!g_naf) return;
    DIR *dir = opendir("/proc/self/task"); if (!dir) return;
    struct dirent *de;
    while ((de = readdir(dir))) {
        int tid = atoi(de->d_name); if (tid <= 0) continue;
        int seen = 0; for (int i = 0; i < g_naf_done; i++) if (g_af_done[i] == tid) { seen = 1; break; }
        if (seen) continue;
        char p[64], name[32] = ""; snprintf(p, sizeof p, "/proc/self/task/%d/comm", tid);
        FILE *f = fopen(p, "re"); if (!f) continue; if (fgets(name, sizeof name, f)) name[strcspn(name, "\n")] = 0; fclose(f);
        for (int r = 0; r < g_naf; r++) {
            if (strncmp(name, g_af[r].name, strlen(g_af[r].name))) continue;
            int ra = sched_setaffinity(tid, sizeof g_af[r].set, &g_af[r].set) ? errno : 0, rn = 0;
            if (g_af[r].has_nice) rn = setpriority(PRIO_PROCESS, tid, g_af[r].nice) ? errno : 0;
            char cpus[96]; size_t o = 0; for (int c = 0; c < 64 && o + 4 < sizeof cpus; c++) if (CPU_ISSET(c, &g_af[r].set)) o += (size_t)snprintf(cpus + o, sizeof cpus - o, "%s%d", o ? "," : "", c);
            VLOG("[rdr-affinity] %s %d: CPUs %s%s%s%s", name, tid, cpus, ra ? " (sched_setaffinity failed)" : "", g_af[r].has_nice ? (rn ? ", nice not set" : ", nice set") : "", "");
            if (g_naf_done < 256) g_af_done[g_naf_done++] = tid;
            break;
        }
    }
    closedir(dir);
}
// SEASONS RDR [engine] (SZNSxAtlas): DM_RDR_BENCH_STATS=1 (read once, default 0): one [rdr-bench] line every 300 frames (hle_nvn.c power_line, beside the affinity tick)
// with what a benchmark needs to compare builds, read at that boundary only (nothing per draw or per call): process CPU and its voluntary / involuntary context
// switches (getrusage), the busiest threads' CPU and their times on a CPU (schedstat's third field: switches in) per frame, the CPU clock policies' mean MHz and time
// at their top clock (cpufreq stats time_in_state where the app may read it, else one sample of scaling_cur_freq, marked "now"), the command encoder's wakes and the
// hand-offs DM_RDR_ENC_COALESCE left asleep, and the occlusion-query completion's results calls, host resets and lock acquisitions. CPU time and clocks are proxies for
// power, not a power measurement
void vka_oq_completion_counts(uint64_t *gets, uint64_t *resets, uint64_t *locks);   // vka_exec.c
void vka_enc_wake_stats(uint64_t *wakes, uint64_t *skips, uint64_t *cur);           // vka_enc.c
void mtl_stats(uint64_t *passes, uint64_t *draws);                                    // vka_draw.c (cumulative)
// SEASONS RDR (SZNSxAtlas, G7): the line also names the segment by draws a frame (gameplay >= 1500, light >= 200, else menu/loading: compare runs segment
// by segment, not frame number by frame number), each policy's hardware top clock beside its current cap (cpuinfo_max_freq / scaling_max_freq: the pace
// line's "CPU MHz now/cap" shows the cap, which the thermal and vendor limits move; time_in_state tops are the hardware table), and one sample of the
// battery's voltage x current where the app may read it (the whole device, one moment, sign as the driver reports it: a proxy, not an energy meter)
static long bs_read_long(const char *p) { FILE *f = fopen(p, "re"); long v = -1; if (f) { if (fscanf(f, "%ld", &v) != 1) v = -1; fclose(f); } return v; }
enum { BS_NT = 192, BS_NP = 8, BS_NF = 64 };
static struct { int tid; uint64_t run, sw; } g_bs_t[BS_NT]; static int g_bs_nt;
static struct { int pol; int nf; uint32_t khz[BS_NF]; uint64_t t[BS_NF]; } g_bs_p[BS_NP]; static int g_bs_np = -1;
static int bs_policies(void) {   // the cpufreq policies (policy0, policy2, ...), once
    if (g_bs_np >= 0) return g_bs_np;
    g_bs_np = 0;
    for (int c = 0; c < 64 && g_bs_np < BS_NP; c++) { char p[96]; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpufreq/policy%d", c); DIR *d = opendir(p); if (d) { closedir(d); g_bs_p[g_bs_np++].pol = c; } }
    return g_bs_np;
}
static int bs_tis(int pol, uint32_t *khz, uint64_t *t) {   // time_in_state: kHz and 10 ms units; the count read (0: not readable)
    char p[112]; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpufreq/policy%d/stats/time_in_state", pol);
    FILE *f = fopen(p, "re"); if (!f) return 0;
    int n = 0; unsigned long k; unsigned long long v; while (n < BS_NF && fscanf(f, "%lu %llu", &k, &v) == 2) { khz[n] = (uint32_t)k; t[n] = v; n++; }
    fclose(f); return n;
}
static int bench_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_RDR_BENCH_STATS"); v = e && atoi(e) != 0; } return v; }
void vka_rdr_bench_tick(uint64_t frame) {
    if (!bench_on()) return;
    static uint64_t pf, pt, pcpu, pvol, pinv, pgets, presets, plocks, pwakes, pskips, pdraws; static int first = 1;
    uint64_t draws = 0; mtl_stats(NULL, &draws);   // SEASONS RDR (G7)
    uint64_t t = now_ns(); struct timespec ts; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts); uint64_t cpu = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    struct rusage ru; getrusage(RUSAGE_SELF, &ru); uint64_t vol = (uint64_t)ru.ru_nvcsw, inv = (uint64_t)ru.ru_nivcsw;
    uint64_t gets = 0, resets = 0, locks = 0, wakes = 0, skips = 0, ecur = 0; vka_oq_completion_counts(&gets, &resets, &locks); vka_enc_wake_stats(&wakes, &skips, &ecur);
    double nf = frame > pf ? (double)(frame - pf) : 0, secs = t > pt ? (t - pt) / 1e9 : 0;
    // threads: run time and switches in since the last line, the busiest 8
    struct { int tid; uint64_t d, sw; char name[20]; } top[8]; int ntop = 0; uint64_t swall = 0;
    typeof(g_bs_t) now; int nn = 0;
    DIR *dir = opendir("/proc/self/task");
    if (dir) { struct dirent *de;
        while ((de = readdir(dir)) && nn < BS_NT) {
            int tid = atoi(de->d_name); if (tid <= 0) continue;
            char p[64]; snprintf(p, sizeof p, "/proc/self/task/%d/schedstat", tid);
            FILE *f = fopen(p, "re"); if (!f) continue;
            unsigned long long run = 0, wait = 0, sl = 0; int ok = fscanf(f, "%llu %llu %llu", &run, &wait, &sl) == 3; fclose(f); if (!ok) continue;
            now[nn].tid = tid; now[nn].run = run; now[nn++].sw = sl;
            uint64_t pr = 0, ps = 0; int found = 0; for (int i = 0; i < g_bs_nt; i++) if (g_bs_t[i].tid == tid) { pr = g_bs_t[i].run; ps = g_bs_t[i].sw; found = 1; break; }
            if (!found || run < pr || sl < ps || first) continue;
            uint64_t d = run - pr, sw = sl - ps; swall += sw;
            int k = ntop < 8 ? ntop++ : -1;
            if (k < 0) { int m = 0; for (int i = 1; i < 8; i++) if (top[i].d < top[m].d) m = i; if (top[m].d >= d) continue; k = m; }
            top[k].tid = tid; top[k].d = d; top[k].sw = sw; top[k].name[0] = 0;
            snprintf(p, sizeof p, "/proc/self/task/%d/comm", tid);
            if ((f = fopen(p, "re"))) { char b[32]; if (fgets(b, sizeof b, f)) { b[strcspn(b, "\n")] = 0; snprintf(top[k].name, sizeof top[k].name, "%s", b); } fclose(f); }
        }
        closedir(dir); memcpy(g_bs_t, now, sizeof(now[0]) * (size_t)nn); g_bs_nt = nn; }
    // clocks: per policy the mean MHz and the share at its top clock since the last line (time_in_state), else the clock now
    char clk[400]; size_t co = 0; clk[0] = 0;
    for (int i = 0; i < bs_policies(); i++) {
        uint32_t khz[BS_NF]; uint64_t tt[BS_NF]; int n = bs_tis(g_bs_p[i].pol, khz, tt);
        if (n) {
            if (!first && n == g_bs_p[i].nf) { uint64_t sum = 0, wsum = 0, top_ = 0; uint32_t mx = 0; for (int k = 0; k < n; k++) if (khz[k] > mx) mx = khz[k];
                for (int k = 0; k < n; k++) { uint64_t d = tt[k] >= g_bs_p[i].t[k] ? tt[k] - g_bs_p[i].t[k] : 0; sum += d; wsum += d * khz[k]; if (khz[k] == mx) top_ += d; }
                if (sum && co + 48 < sizeof clk) co += (size_t)snprintf(clk + co, sizeof clk - co, "%spolicy%d %.0f MHz (%.0f%% at %u)", co ? ", " : "", g_bs_p[i].pol, wsum / (double)sum / 1000, 100.0 * top_ / sum, mx / 1000); }
            g_bs_p[i].nf = n; memcpy(g_bs_p[i].khz, khz, sizeof khz[0] * (size_t)n); memcpy(g_bs_p[i].t, tt, sizeof tt[0] * (size_t)n);
            {   char q[112]; snprintf(q, sizeof q, "/sys/devices/system/cpu/cpufreq/policy%d/cpuinfo_max_freq", g_bs_p[i].pol); long hw = bs_read_long(q);   // SEASONS RDR (G7)
                snprintf(q, sizeof q, "/sys/devices/system/cpu/cpufreq/policy%d/scaling_max_freq", g_bs_p[i].pol); long cap = bs_read_long(q);
                if (!first && hw > 0 && cap > 0 && co + 40 < sizeof clk) co += (size_t)snprintf(clk + co, sizeof clk - co, " [hw %ld cap %ld]", hw / 1000, cap / 1000); }
        } else {
            char p[112]; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpufreq/policy%d/scaling_cur_freq", g_bs_p[i].pol); FILE *f = fopen(p, "re"); unsigned long k = 0;
            if (f) { if (fscanf(f, "%lu", &k) != 1) k = 0; fclose(f); }
            if (k && co + 32 < sizeof clk) co += (size_t)snprintf(clk + co, sizeof clk - co, "%spolicy%d now %lu MHz", co ? ", " : "", g_bs_p[i].pol, k / 1000);
        }
    }
    if (!first && nf > 0 && secs > 0) {
        for (int i = 0; i < ntop; i++) for (int j = i + 1; j < ntop; j++) if (top[j].d > top[i].d) { typeof(top[0]) x = top[i]; top[i] = top[j]; top[j] = x; }
        char th[700]; size_t o = 0; th[0] = 0;
        for (int i = 0; i < ntop && o + 1 < sizeof th; i++) o += (size_t)snprintf(th + o, sizeof th - o, "%s%s %.2f ms/%.0f sw", i ? ", " : "", top[i].name[0] ? top[i].name : "?", top[i].d / 1e6 / nf, top[i].sw / nf);
        double dpf = (draws - pdraws) / nf; const char *seg = dpf >= 1500 ? "gameplay" : dpf >= 200 ? "light" : "menu/loading";   // SEASONS RDR (G7)
        long uv = bs_read_long("/sys/class/power_supply/battery/voltage_now"), ua = bs_read_long("/sys/class/power_supply/battery/current_now");
        char pw[64]; if (uv > 0 && ua != -1) snprintf(pw, sizeof pw, "%.2f W", (double)uv * (double)ua / 1e12); else snprintf(pw, sizeof pw, "not readable");
        VLOG("[rdr-bench] segment %s, %.0f draws a frame; battery power sample %s", seg, dpf, pw);
        VLOG("[rdr-bench] up to frame %llu (%.1f s, %.1f fps): process CPU %.0f%% (%.2f ms a frame), context switches a frame %.0f voluntary / %.0f involuntary (all threads' switches in %.0f); "
             "per frame: %s; clocks: %s; encoder wakes %.1f, hand-offs left asleep %.1f (size %llu KB); occlusion completion: results calls %.1f, resets %.1f, locks %.1f",
             (unsigned long long)frame, secs, nf / secs, (cpu - pcpu) / 1e7 / secs, (cpu - pcpu) / 1e6 / nf, (vol - pvol) / nf, (inv - pinv) / nf, swall / nf, th, co ? clk : "not readable",
             (wakes - pwakes) / nf, (skips - pskips) / nf, (unsigned long long)(ecur / 1024), (gets - pgets) / nf, (resets - presets) / nf, (locks - plocks) / nf);
    }
    first = 0; pdraws = draws; pf = frame; pt = t; pcpu = cpu; pvol = vol; pinv = inv; pgets = gets; presets = resets; plocks = locks; pwakes = wakes; pskips = skips;
}
// SEASONS RDR [engine] (SZNSxAtlas): the PGO profile of an instrumented build (Gradle -PnxRdrPgo=gen, CMake NX_RDR_PGO=gen defines NX_RDR_PGO_GEN; nothing of this
// is compiled otherwise). Android ends a game's process without running exit handlers, so the profile the runtime would write at exit is lost: every
// DM_RDR_PGO_FLUSH_S seconds (default 30; at the 300-frame tick, hle_nvn.c power_line) the counters are written out (__llvm_profile_write_file: the whole
// profile again, the file replaced each time). The file is <DM_RDR_PGO_DIR or DM_TEMP>/nxhost-%m.profraw (%m: one file per binary, merged by the runtime),
// named at the first tick. Collect with run-as (the build is debuggable), merge with llvm-profdata merge, build with -PnxRdrPgo=<the .profdata>
#if defined(NX_RDR_PGO_GEN)
// SEASONS RDR (SZNSxAtlas L): two corrections for a representative profile. (1) With %m in the name the runtime merges every write into the file; the counters
// in memory are cumulative, so each 30 s write added everything since the start again (startup and menus counted once per flush): after a successful write the
// counters are reset, so each write adds only what ran since the last one. (2) DM_RDR_PGO_SCOPE=gameplay (default; =all: every window, written every
// DM_RDR_PGO_FLUSH_S seconds): at each 300-frame tick the window just ended is written if it averaged 1500 draws a frame or more (gameplay, as [rdr-bench]'s
// segments) and discarded otherwise (title, menus, loading, pauses: counters reset unwritten), so the profile is what gameplay runs. [rdr-pgo] logs kept / discarded
void __llvm_profile_set_filename(const char *name); int __llvm_profile_write_file(void); void __llvm_profile_reset_counters(void);
void mtl_stats(uint64_t *passes, uint64_t *draws);
void vka_rdr_pgo_tick(void) {   // (every 300 frames: hle_nvn.c power_line)
    static uint64_t last; static int named; uint64_t t = now_ns();
    if (!named) { named = 1; const char *d = getenv("DM_RDR_PGO_DIR"); if (!d || !*d) d = getenv("DM_TEMP");
        if (d && *d) { static char path[512]; snprintf(path, sizeof path, "%s/nxhost-%%m.profraw", d); __llvm_profile_set_filename(path); VLOG("[rdr-pgo] instrumented build: profile written to %s", path); }
        else VRED("[rdr-pgo] no DM_RDR_PGO_DIR or DM_TEMP: the profile goes to the runtime's default (the working folder, likely not writable)");
        last = t; __llvm_profile_reset_counters(); return; }   // (start counting from here: the launch is no gameplay)
    static int scope_all = -1; if (scope_all < 0) { const char *sc = getenv("DM_RDR_PGO_SCOPE"); scope_all = sc && !strcmp(sc, "all"); }
    static uint64_t pdraws; static int have; static unsigned kept, dropped; uint64_t draws = 0; mtl_stats(NULL, &draws);
    if (!scope_all) {   // gameplay scope: each 300-frame window is written at its tick (a gameplay one) or discarded (the rest), so nothing kept waits in memory for a discard
        uint64_t dw = have ? draws - pdraws : 0; int known = have; have = 1; pdraws = draws;
        if (!known || dw < 300ull * 1500) { __llvm_profile_reset_counters(); dropped++; return; }
        kept++;
    } else {   // all windows: written every DM_RDR_PGO_FLUSH_S seconds
        static int every = -1; if (every < 0) { const char *e = getenv("DM_RDR_PGO_FLUSH_S"); every = e && atoi(e) > 0 ? atoi(e) : 30; }
        if (t - last < (uint64_t)every * 1000000000ull) return;
    }
    uint64_t t0 = now_ns(); int r = __llvm_profile_write_file(); last = now_ns();
    if (r == 0) __llvm_profile_reset_counters();   // SEASONS RDR (SZNSxAtlas L): only what runs from now on goes into the next write (the file holds the rest)
    VLOG("[rdr-pgo] profile written (%d) in %.1f ms; gameplay windows kept %u, other windows discarded %u (DM_RDR_PGO_SCOPE=%s)", r, (last - t0) / 1e6, kept, dropped, scope_all ? "all" : "gameplay");
}
#else
void vka_rdr_pgo_tick(void) {}
#endif
// [rdr-telemetry] textures: per frame over the last 300 frames, the new images and the replay thread's time with them (vka_tex.c vka_tex_new_stats), and the pool-read
// images made in vka_tex_prepare and those DM_RDR_TEX_BUDGET put off
void vka_tex_new_stats(uint64_t *n, uint64_t *ns);
extern _Atomic uint64_t vka_rdr_tb_made, vka_rdr_tb_ns, vka_rdr_tb_deferred;
static void textures_line(uint64_t frame, int first) {
    static uint64_t pf, pn, pns, pm, pmn, pd; uint64_t n = 0, ns = 0; vka_tex_new_stats(&n, &ns);
    uint64_t m = atomic_load(&vka_rdr_tb_made), mn = atomic_load(&vka_rdr_tb_ns), d = atomic_load(&vka_rdr_tb_deferred);
    if (!first && frame > pf) { double nf = (double)(frame - pf);
        VLOG("[rdr-telemetry] textures up to frame %llu, per frame: new images %.1f (%.2f ms on the replay thread); pool-read images made %.2f (%.2f ms), put off by DM_RDR_TEX_BUDGET %.2f",
             (unsigned long long)frame, (n - pn) / nf, (ns - pns) / 1e6 / nf, (m - pm) / nf, (mn - pmn) / 1e6 / nf, (d - pd) / nf); }
    {   // DM_RDR_IMG_POOL (vka_imgmem.c): large image memory reused / allocated / kept / freed, and what the cache holds
        static uint64_t ph, pm2, pk, pfr; uint64_t h, mi, k, fr, b; vka_imem_pool_stats(&h, &mi, &k, &fr, &b);
        if (!first && (h != ph || mi != pm2 || k != pk || fr != pfr))
            VLOG("[rdr-telemetry] image pool up to frame %llu: reused %llu, allocated %llu, kept %llu, freed %llu (since the last line); %.0f MiB cached now",
                 (unsigned long long)frame, (unsigned long long)(h - ph), (unsigned long long)(mi - pm2), (unsigned long long)(k - pk), (unsigned long long)(fr - pfr), b / 1048576.0);
        ph = h; pm2 = mi; pk = k; pfr = fr;
    }
    pf = frame; pn = n; pns = ns; pm = m; pmn = mn; pd = d;
}
// SEASONS RDR: DM_RDR_TRANSIENT (vka_draw.c rdr_tr_eval): every copy, blit, resolve or image-to-buffer copy out of an image counts as a read of it. Wrapped once at device
// start, only with the switch on: the source is checked against the candidates' VkImages (at most 64, read without a lock), and a match backs the image out or keeps it
// from being learned. Whether the device has lazily allocated memory (where a transient attachment could live without RAM behind it) is logged
extern _Atomic(VkImage) vka_tr_img[64]; extern vka_img *_Atomic vka_tr_im[64];
extern _Atomic uint64_t vka_rdr_tr_on_n, vka_rdr_tr_back, vka_rdr_tr_skip;
static void tr_src(VkImage img) {
    if (!img) return;
    for (int i = 0; i < 64; i++) if (atomic_load_explicit(&vka_tr_img[i], memory_order_relaxed) == img) { vka_img *im = atomic_load(&vka_tr_im[i]); if (im) vka_rdr_tr_read(im); }
}
static PFN_vkCmdCopyImage n_copy; static PFN_vkCmdBlitImage n_blit; static PFN_vkCmdResolveImage n_resolve; static PFN_vkCmdCopyImageToBuffer n_i2b;
static VKAPI_ATTR void VKAPI_CALL w_copy(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r) { tr_src(s); n_copy(cb, s, sl, d, dl, n, r); }
static VKAPI_ATTR void VKAPI_CALL w_blit(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *r, VkFilter f) { tr_src(s); n_blit(cb, s, sl, d, dl, n, r, f); }
static VKAPI_ATTR void VKAPI_CALL w_resolve(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageResolve *r) { tr_src(s); n_resolve(cb, s, sl, d, dl, n, r); }
static VKAPI_ATTR void VKAPI_CALL w_i2b(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkBuffer d, uint32_t n, const VkBufferImageCopy *r) { tr_src(s); n_i2b(cb, s, sl, d, n, r); }
void vka_rdr_tr_install(void) {
    if (!vka_rdr_transient_on()) return;
    n_copy = vk.vkCmdCopyImage; vk.vkCmdCopyImage = w_copy; n_blit = vk.vkCmdBlitImage; vk.vkCmdBlitImage = w_blit;
    n_resolve = vk.vkCmdResolveImage; vk.vkCmdResolveImage = w_resolve; n_i2b = vk.vkCmdCopyImageToBuffer; vk.vkCmdCopyImageToBuffer = w_i2b;
    int lazy = -1; for (uint32_t i = 0; i < V.memp.memoryTypeCount; i++) if (V.memp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) { lazy = (int)i; break; }
    VLOG("[rdr-transient] on: targets never read and cleared at every pass store nothing after %d frames of that; lazily allocated memory %s", vka_rdr_transient_on() > 1 ? vka_rdr_transient_on() : 300,
         lazy >= 0 ? "exists (memory type listed; images are not made in it)" : "does not exist on this device: only the stores are saved");
}
// SEASONS RDR: DM_RDR_PASS_MERGE (vka_draw.c vka_rp_end_at): a pass ended lazily stays open in Vulkan until the next begin. Every command the vk table has that cannot be
// recorded inside a render pass (or must come after the pass's end) ends it for real first, in the command buffer it was left in: copies, blits, resolves, clears of
// images, fills, updates, dispatches, pipeline barriers, event waits, and render pass begins. Installed once at device start, only with the switch on
int vka_rdr_merge_on(void);
#define MG_W(cb) do { if (vka_rp_lazy_open(cb)) vka_rp_lazy_flush(__func__ + 2); } while (0)
static struct { PFN_vkCmdCopyBuffer cb_; PFN_vkCmdCopyImage ci; PFN_vkCmdBlitImage bi; PFN_vkCmdCopyBufferToImage b2i; PFN_vkCmdCopyImageToBuffer i2b; PFN_vkCmdUpdateBuffer ub; PFN_vkCmdFillBuffer fb;
                PFN_vkCmdClearColorImage cc; PFN_vkCmdClearDepthStencilImage cd; PFN_vkCmdResolveImage ri; PFN_vkCmdDispatch d; PFN_vkCmdDispatchIndirect di; PFN_vkCmdDispatchBase db;
                PFN_vkCmdPipelineBarrier pb; PFN_vkCmdWaitEvents we; PFN_vkCmdBeginRendering br; PFN_vkCmdBeginRenderPass brp; } MN;
static VKAPI_ATTR void VKAPI_CALL m_copy_buffer(VkCommandBuffer c, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *r) { MG_W(c); MN.cb_(c, s, d, n, r); }
static VKAPI_ATTR void VKAPI_CALL m_copy_image(VkCommandBuffer c, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r) { MG_W(c); MN.ci(c, s, sl, d, dl, n, r); }
static VKAPI_ATTR void VKAPI_CALL m_blit(VkCommandBuffer c, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *r, VkFilter f) { MG_W(c); MN.bi(c, s, sl, d, dl, n, r, f); }
static VKAPI_ATTR void VKAPI_CALL m_b2i(VkCommandBuffer c, VkBuffer s, VkImage d, VkImageLayout dl, uint32_t n, const VkBufferImageCopy *r) { MG_W(c); MN.b2i(c, s, d, dl, n, r); }
static VKAPI_ATTR void VKAPI_CALL m_i2b(VkCommandBuffer c, VkImage s, VkImageLayout sl, VkBuffer d, uint32_t n, const VkBufferImageCopy *r) { MG_W(c); MN.i2b(c, s, sl, d, n, r); }
static VKAPI_ATTR void VKAPI_CALL m_update(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkDeviceSize n, const void *p) { MG_W(c); MN.ub(c, b, o, n, p); }
static VKAPI_ATTR void VKAPI_CALL m_fill(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkDeviceSize n, uint32_t v) { MG_W(c); MN.fb(c, b, o, n, v); }
static VKAPI_ATTR void VKAPI_CALL m_clear_color(VkCommandBuffer c, VkImage i, VkImageLayout l, const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *r) { MG_W(c); MN.cc(c, i, l, v, n, r); }
static VKAPI_ATTR void VKAPI_CALL m_clear_ds(VkCommandBuffer c, VkImage i, VkImageLayout l, const VkClearDepthStencilValue *v, uint32_t n, const VkImageSubresourceRange *r) { MG_W(c); MN.cd(c, i, l, v, n, r); }
static VKAPI_ATTR void VKAPI_CALL m_resolve(VkCommandBuffer c, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageResolve *r) { MG_W(c); MN.ri(c, s, sl, d, dl, n, r); }
static VKAPI_ATTR void VKAPI_CALL m_dispatch(VkCommandBuffer c, uint32_t x, uint32_t y, uint32_t z) { MG_W(c); MN.d(c, x, y, z); }
static VKAPI_ATTR void VKAPI_CALL m_dispatch_ind(VkCommandBuffer c, VkBuffer b, VkDeviceSize o) { MG_W(c); MN.di(c, b, o); }
static VKAPI_ATTR void VKAPI_CALL m_dispatch_base(VkCommandBuffer c, uint32_t bx, uint32_t by, uint32_t bz, uint32_t x, uint32_t y, uint32_t z) { MG_W(c); MN.db(c, bx, by, bz, x, y, z); }
static VKAPI_ATTR void VKAPI_CALL m_barrier(VkCommandBuffer c, VkPipelineStageFlags s, VkPipelineStageFlags d, VkDependencyFlags f, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb,
                                            const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i) { MG_W(c); MN.pb(c, s, d, f, nm, m, nb, b, ni, i); }
static VKAPI_ATTR void VKAPI_CALL m_wait_events(VkCommandBuffer c, uint32_t ne, const VkEvent *e, VkPipelineStageFlags s, VkPipelineStageFlags d, uint32_t nm, const VkMemoryBarrier *m,
                                                uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i) { MG_W(c); MN.we(c, ne, e, s, d, nm, m, nb, b, ni, i); }
static VKAPI_ATTR void VKAPI_CALL m_begin_rendering(VkCommandBuffer c, const VkRenderingInfo *r) { MG_W(c); MN.br(c, r); }
static VKAPI_ATTR void VKAPI_CALL m_begin_rp(VkCommandBuffer c, const VkRenderPassBeginInfo *r, VkSubpassContents s) { MG_W(c); MN.brp(c, r, s); }
#define MG_HOOK(f, slot, w) do { if (vk.f) { MN.slot = vk.f; vk.f = w; } } while (0)
void vka_rdr_merge_install(void) {
    if (!vka_rdr_merge_on()) return;
    MG_HOOK(vkCmdCopyBuffer, cb_, m_copy_buffer); MG_HOOK(vkCmdCopyImage, ci, m_copy_image); MG_HOOK(vkCmdBlitImage, bi, m_blit); MG_HOOK(vkCmdCopyBufferToImage, b2i, m_b2i);
    MG_HOOK(vkCmdCopyImageToBuffer, i2b, m_i2b); MG_HOOK(vkCmdUpdateBuffer, ub, m_update); MG_HOOK(vkCmdFillBuffer, fb, m_fill); MG_HOOK(vkCmdClearColorImage, cc, m_clear_color);
    MG_HOOK(vkCmdClearDepthStencilImage, cd, m_clear_ds); MG_HOOK(vkCmdResolveImage, ri, m_resolve); MG_HOOK(vkCmdDispatch, d, m_dispatch); MG_HOOK(vkCmdDispatchIndirect, di, m_dispatch_ind);
    MG_HOOK(vkCmdDispatchBase, db, m_dispatch_base); MG_HOOK(vkCmdPipelineBarrier, pb, m_barrier); MG_HOOK(vkCmdWaitEvents, we, m_wait_events); MG_HOOK(vkCmdBeginRendering, br, m_begin_rendering);
    MG_HOOK(vkCmdBeginRenderPass, brp, m_begin_rp);
    VLOG("[rdr-merge] on: render passes begun again on the same targets with nothing between are continued%s", getenv("DM_RDR_PASS_MERGE_VERIFY") ? " (verify mode: one candidate in n, each logged)" : "");
}
// SEASONS RDR: DM_RDR_BIND_DEDUP=1 (read once, default 0). The draw path's main graphics bind is already filtered (DM_VK_DYN_FILTER: a bind of the pipeline bound is
// skipped), as are push descriptor sets that repeat the last (DM_VK_PUSH_DEDUP). Binds elsewhere are not: the instancing paths', every dispatch's compute bind, the
// helper passes'. This wraps vkCmdBindPipeline for the replay's command buffer: a bind of the pipeline already bound at that bind point in that command buffer is not
// recorded. Pipeline bindings outlast render passes and pipeline layout changes in Vulkan, so the tracking is reset only where a command buffer begins (sub begin, part
// switch) and wherever the replay drops its own state cache (vka_dyn_invalidate), which is more often than needed. Counted for [rdr-redundant]
static PFN_vkCmdBindPipeline n_bind; static VkCommandBuffer g_bd_cb; static VkPipeline g_bd_p[2]; static int g_bd_on = -1;
static _Atomic uint64_t g_bd_made, g_bd_skip;
void vka_rdr_bind_reset(void) { g_bd_p[0] = g_bd_p[1] = VK_NULL_HANDLE; g_bd_cb = VK_NULL_HANDLE; }
static VKAPI_ATTR void VKAPI_CALL w_bind(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) {
    int k = bp == VK_PIPELINE_BIND_POINT_GRAPHICS ? 0 : bp == VK_PIPELINE_BIND_POINT_COMPUTE ? 1 : -1;
    if (k < 0 || cb != vka_rp_cb()) { n_bind(cb, bp, p); return; }   // (the replay's command buffer only: the present and helpers record their own)
    if (cb != g_bd_cb) { g_bd_p[0] = g_bd_p[1] = VK_NULL_HANDLE; g_bd_cb = cb; }
    if (p && p == g_bd_p[k]) { atomic_fetch_add_explicit(&g_bd_skip, 1, memory_order_relaxed); return; }
    g_bd_p[k] = p; atomic_fetch_add_explicit(&g_bd_made, 1, memory_order_relaxed); n_bind(cb, bp, p);
}
void vka_rdr_bind_install(void) {
    const char *e = getenv("DM_RDR_BIND_DEDUP"); g_bd_on = e && atoi(e) != 0;
    if (!g_bd_on || !vk.vkCmdBindPipeline) return;
    n_bind = vk.vkCmdBindPipeline; vk.vkCmdBindPipeline = w_bind;
    VLOG("[rdr-bind] on: pipeline binds that repeat the one bound in the replay's command buffer are not recorded");
}
// SEASONS RDR: DM_RDR_VB_DEDUP=1 (read once, default 0) and the [rdr-binds] counters (DM_RDR_TELEMETRY=1). The counts of [rdr-replay] are taken in the encoder,
// after the draw path's own filters (DM_VK_VB_FILTER, DM_VK_DYN_FILTER, DM_VK_VIN_SKIP: vka_rdr_flt, vka_draw.c). These wrappers sit between the draw path and the
// encoder and track, for the replay's command buffer, what Vulkan holds bound: the vertex buffers (buffer, offset, size by slot), the index buffer (buffer, offset,
// size, type, and which call bound it), the vertex input state (dynamic, vkCmdSetVertexInputEXT) and the pipeline at each bind point. A call that repeats exactly
// what is bound is counted; with the switch it is not recorded. What Vulkan keeps:
//   - vertex and index buffer bindings last until the command buffer ends (not touched by pipeline binds or render passes). A vkCmdBindVertexBuffers2 with strides
//     is never skipped (it also sets strides); one without strides changes only buffers, offsets and sizes;
//   - dynamic vertex input set with vkCmdSetVertexInputEXT stays across binds of graphics pipelines that have VK_DYNAMIC_STATE_VERTEX_INPUT_EXT and is replaced by
//     a pipeline without it. Which pipelines have it is taken from their creation (wrapped here: their own dynamic states when they hold the vertex input
//     interface or are complete, or any library they link that has it); a pipeline not known (made before the wrappers, a full table) counts as one without.
// Tracking starts again at each command buffer (vka_draw.c sub begin and part switch), and when calls come for another command buffer (the replay records no secondary command buffers: vkCmdExecuteCommands is not in its table)
static int g_vbd_on = -1, g_vbc_on;
static PFN_vkCmdBindVertexBuffers2 n_vb2; static PFN_vkCmdBindIndexBuffer n_ib; static PFN_vkCmdBindIndexBuffer2KHR n_ib2; static PFN_vkCmdSetVertexInputEXT n_vin;
static PFN_vkCmdBindPipeline n_vbp; static PFN_vkCreateGraphicsPipelines n_cgp; static PFN_vkDestroyPipeline n_dp;
enum { VBT_SLOTS = 34, VBT_VB = 34, VBT_VA = 34 };
static struct {
    VkCommandBuffer cb; uint64_t vbm; VkBuffer b[VBT_SLOTS]; VkDeviceSize o[VBT_SLOTS], sz[VBT_SLOTS];
    int ibv, ibk; VkBuffer ib; VkDeviceSize io, isz; VkIndexType it;
    int vinv; uint32_t nb, na; VkVertexInputBindingDescription2EXT vb[VBT_VB]; VkVertexInputAttributeDescription2EXT va[VBT_VA];
    VkPipeline p[2];
} VT;
// per kind: 0 vkCmdBindVertexBuffers2, 1 index buffer binds, 2 vkCmdSetVertexInputEXT, 3 graphics / compute pipeline binds: calls seen, exact repeats, repeats not recorded
static _Atomic uint64_t g_vbc_n[4], g_vbc_rep[4], g_vbc_skip[4], g_vbc_vininv;
void vka_rdr_vb_newcb(void) { VT.cb = VK_NULL_HANDLE; }
static int vt_mine(VkCommandBuffer cb) {   // tracked: the replay's command buffer, from the replay thread (vka_rp_cb is that thread's)
    if (cb != vka_rp_cb()) return 0;
    if (VT.cb != cb) { VT.cb = cb; VT.vbm = 0; VT.ibv = 0; VT.vinv = 0; VT.p[0] = VT.p[1] = VK_NULL_HANDLE; }
    return 1;
}
static void vbc_count(int k, int rep, int skip) {
    atomic_fetch_add_explicit(&g_vbc_n[k], 1, memory_order_relaxed);
    if (rep) atomic_fetch_add_explicit(&g_vbc_rep[k], 1, memory_order_relaxed);
    if (skip) atomic_fetch_add_explicit(&g_vbc_skip[k], 1, memory_order_relaxed);
}
// Pipelines with dynamic vertex input: an open-addressed set of handles, written under a lock at creation and destruction, read without one at each bind
enum { VPS_N = 1 << 17, VPS_TOMB = 1 };
static _Atomic uint64_t *g_vps; static pthread_mutex_t g_vps_mu = PTHREAD_MUTEX_INITIALIZER; static int g_vps_used; static _Atomic int g_vps_full;
static uint32_t vps_h(uint64_t k) { return (uint32_t)((k * 0x9e3779b97f4a7c15ull) >> 40) & (VPS_N - 1); }
static int vps_has(uint64_t k) {
    if (!g_vps || !k) return 0;
    for (uint32_t i = vps_h(k), n = 0; n < VPS_N; n++, i = (i + 1) & (VPS_N - 1)) { uint64_t v = atomic_load_explicit(&g_vps[i], memory_order_acquire); if (!v) return 0; if (v == k) return 1; }
    return 0;
}
static void vps_put(uint64_t k) {   // under g_vps_mu
    if (!g_vps || !k || vps_has(k)) return;
    if (g_vps_used >= VPS_N / 4 * 3) { if (!atomic_exchange(&g_vps_full, 1)) VLOG("[rdr-binds] the set of pipelines with dynamic vertex input is full: later pipelines count as without it (no skips after their binds)"); return; }
    for (uint32_t i = vps_h(k);; i = (i + 1) & (VPS_N - 1)) { uint64_t v = atomic_load_explicit(&g_vps[i], memory_order_relaxed); if (!v) { atomic_store_explicit(&g_vps[i], k, memory_order_release); g_vps_used++; return; } }
}
static void vps_del(uint64_t k) {   // under g_vps_mu; the slot stays used (a tombstone)
    if (!g_vps || !k) return;
    for (uint32_t i = vps_h(k), n = 0; n < VPS_N; n++, i = (i + 1) & (VPS_N - 1)) { uint64_t v = atomic_load_explicit(&g_vps[i], memory_order_relaxed); if (!v) return; if (v == k) { atomic_store_explicit(&g_vps[i], VPS_TOMB, memory_order_release); return; } }
}
static int ci_vin_dyn(const VkGraphicsPipelineCreateInfo *ci) {
    const VkBaseInStructure *s = ci->pNext; int part = -1; const VkPipelineLibraryCreateInfoKHR *libs = NULL;
    for (; s; s = s->pNext) {
        if (s->sType == VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT) part = (int)((const VkGraphicsPipelineLibraryCreateInfoEXT *)s)->flags;
        else if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR) libs = (const VkPipelineLibraryCreateInfoKHR *)s;
    }
    if (part < 0 || (part & VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT)) {   // a complete pipeline, or the part that holds the vertex input
        const VkPipelineDynamicStateCreateInfo *d = ci->pDynamicState;
        if (d) for (uint32_t i = 0; i < d->dynamicStateCount; i++) if (d->pDynamicStates[i] == VK_DYNAMIC_STATE_VERTEX_INPUT_EXT) return 1;
    }
    if (libs) for (uint32_t i = 0; i < libs->libraryCount; i++) if (vps_has((uint64_t)libs->pLibraries[i])) return 1;
    return 0;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_cgp(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    VkResult r = n_cgp(d, c, n, ci, a, p);
    pthread_mutex_lock(&g_vps_mu);
    for (uint32_t i = 0; i < n; i++) if (p[i]) { if (ci_vin_dyn(&ci[i])) vps_put((uint64_t)p[i]); else vps_del((uint64_t)p[i]); }   // (a handle used again: what it is now)
    pthread_mutex_unlock(&g_vps_mu);
    return r;
}
static VKAPI_ATTR void VKAPI_CALL w_dp(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) {
    if (p) { pthread_mutex_lock(&g_vps_mu); vps_del((uint64_t)p); pthread_mutex_unlock(&g_vps_mu); }
    n_dp(d, p, a);
}
static VKAPI_ATTR void VKAPI_CALL w_vb2(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *o, const VkDeviceSize *sz, const VkDeviceSize *st) {
    if (!vt_mine(cb) || first + n > VBT_SLOTS) { n_vb2(cb, first, n, b, o, sz, st); return; }
    int rep = !st && n;
    for (uint32_t i = 0; i < n && rep; i++) { uint32_t s = first + i; VkDeviceSize z = sz ? sz[i] : VK_WHOLE_SIZE;
        rep = (VT.vbm >> s & 1) && VT.b[s] == b[i] && VT.o[s] == o[i] && VT.sz[s] == z; }
    int skip = rep && g_vbd_on; vbc_count(0, rep, skip);
    if (skip) return;
    for (uint32_t i = 0; i < n; i++) { uint32_t s = first + i; VT.b[s] = b[i]; VT.o[s] = o[i]; VT.sz[s] = sz ? sz[i] : VK_WHOLE_SIZE; VT.vbm |= 1ull << s; }
    n_vb2(cb, first, n, b, o, sz, st);
}
static int ib_call(VkCommandBuffer cb, int kind, VkBuffer b, VkDeviceSize o, VkDeviceSize sz, VkIndexType t) {   // 1: not recorded
    if (!vt_mine(cb)) return 0;
    int rep = VT.ibv && VT.ibk == kind && VT.ib == b && VT.io == o && VT.isz == sz && VT.it == t, skip = rep && g_vbd_on;
    vbc_count(1, rep, skip);
    if (skip) return 1;
    VT.ibv = 1; VT.ibk = kind; VT.ib = b; VT.io = o; VT.isz = sz; VT.it = t;
    return 0;
}
static VKAPI_ATTR void VKAPI_CALL w_ib(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkIndexType t) { if (!ib_call(cb, 0, b, o, 0, t)) n_ib(cb, b, o, t); }
static VKAPI_ATTR void VKAPI_CALL w_ib2(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkDeviceSize sz, VkIndexType t) { if (!ib_call(cb, 1, b, o, sz, t)) n_ib2(cb, b, o, sz, t); }
static VKAPI_ATTR void VKAPI_CALL w_vin(VkCommandBuffer cb, uint32_t nb, const VkVertexInputBindingDescription2EXT *b, uint32_t na, const VkVertexInputAttributeDescription2EXT *a) {
    if (!vt_mine(cb)) { n_vin(cb, nb, b, na, a); return; }
    int ok = nb <= VBT_VB && na <= VBT_VA;   // trackable: within the arrays, no extension structures
    for (uint32_t i = 0; i < nb && ok; i++) ok = !b[i].pNext;
    for (uint32_t i = 0; i < na && ok; i++) ok = !a[i].pNext;
    int rep = ok && VT.vinv && VT.nb == nb && VT.na == na;
    for (uint32_t i = 0; i < nb && rep; i++) rep = VT.vb[i].binding == b[i].binding && VT.vb[i].stride == b[i].stride && VT.vb[i].inputRate == b[i].inputRate && VT.vb[i].divisor == b[i].divisor;
    for (uint32_t i = 0; i < na && rep; i++) rep = VT.va[i].location == a[i].location && VT.va[i].binding == a[i].binding && VT.va[i].format == a[i].format && VT.va[i].offset == a[i].offset;
    int skip = rep && g_vbd_on; vbc_count(2, rep, skip);
    if (skip) return;
    VT.vinv = ok; VT.nb = nb; VT.na = na;
    if (ok) { memcpy(VT.vb, b, nb * sizeof *b); memcpy(VT.va, a, na * sizeof *a); }
    n_vin(cb, nb, b, na, a);
}
static VKAPI_ATTR void VKAPI_CALL w_vbp(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) {   // counted only; it keeps or drops the vertex input tracking
    if (!vt_mine(cb)) { n_vbp(cb, bp, p); return; }
    int k = bp == VK_PIPELINE_BIND_POINT_GRAPHICS ? 0 : bp == VK_PIPELINE_BIND_POINT_COMPUTE ? 1 : -1;
    if (k >= 0) { vbc_count(3, p && VT.p[k] == p, 0); VT.p[k] = p; }
    if (k == 0 && VT.vinv && !vps_has((uint64_t)p)) { VT.vinv = 0; atomic_fetch_add_explicit(&g_vbc_vininv, 1, memory_order_relaxed); }
    if (k < 0) VT.vinv = 0;   // (another bind point: not known to keep it)
    n_vbp(cb, bp, p);
}
// SEASONS RDR: [rdr-multidraw] (DM_RDR_TELEMETRY=1): draws that VK_EXT_multi_draw could join to the draw before them. A vkCmdDrawIndexed (vkCmdDraw) in the replay's
// command buffer qualifies when the encoder recorded nothing between it and the last draw of the same kind (no bind, push, barrier or anything else: vka_enc_total) and
// it has the same instance count and first instance (a multi-draw call shares those). Counted after DM_RDR_VB_DEDUP. Runs: how many such draws in a row, by bucket
// (2, 3-4, 5-8, 9+ draws a run). Without the encoder (DM_VK_ENC=0) nothing is counted. A shader that reads gl_DrawID would see other values in a multi-draw: not checked here
static PFN_vkCmdDrawIndexed n_mdi; static PFN_vkCmdDraw n_mdd;
static _Atomic uint64_t g_md_n[2], g_md_ok[2], g_md_run[4];
static struct { uint64_t mark; uint32_t inst, first; int kind, run; } MD;
uint64_t vka_enc_total(void); int vka_enc_on(void);
static void md_note(VkCommandBuffer cb, int kind, uint32_t inst, uint32_t first) {
    if (cb != vka_rp_cb() || !vka_enc_on()) return;
    atomic_fetch_add_explicit(&g_md_n[kind], 1, memory_order_relaxed);
    int ok = VT.cb == cb && MD.kind == kind && MD.mark == vka_enc_total() && MD.inst == inst && MD.first == first && MD.mark;
    if (ok) { atomic_fetch_add_explicit(&g_md_ok[kind], 1, memory_order_relaxed); MD.run++; }
    else { if (MD.run >= 2) atomic_fetch_add_explicit(&g_md_run[MD.run == 2 ? 0 : MD.run <= 4 ? 1 : MD.run <= 8 ? 2 : 3], 1, memory_order_relaxed); MD.run = 1; }
    MD.kind = kind; MD.inst = inst; MD.first = first;
}
static VKAPI_ATTR void VKAPI_CALL w_mdi(VkCommandBuffer cb, uint32_t ic, uint32_t inst, uint32_t fi, int32_t vo, uint32_t first) {
    md_note(cb, 0, inst, first); n_mdi(cb, ic, inst, fi, vo, first); if (cb == vka_rp_cb()) MD.mark = vka_enc_total();
}
static VKAPI_ATTR void VKAPI_CALL w_mdd(VkCommandBuffer cb, uint32_t vc, uint32_t inst, uint32_t fv, uint32_t first) {
    md_note(cb, 1, inst, first); n_mdd(cb, vc, inst, fv, first); if (cb == vka_rp_cb()) MD.mark = vka_enc_total();
}
void vka_rdr_vb_install(void) {
    const char *e = getenv("DM_RDR_VB_DEDUP"); g_vbd_on = e && atoi(e) != 0;
    const char *t = getenv("DM_RDR_TELEMETRY"); g_vbc_on = t && !strcmp(t, "1");
    if (!g_vbd_on && !g_vbc_on) return;
    if (!vk.vkCmdBindVertexBuffers2 || !vk.vkCmdBindIndexBuffer || !vk.vkCmdBindPipeline || !vk.vkCreateGraphicsPipelines || !vk.vkDestroyPipeline) { VLOG("[rdr-binds] off: a bind entry point is missing"); g_vbd_on = 0; return; }
    g_vps = calloc(VPS_N, sizeof *g_vps); if (!g_vps) { g_vbd_on = 0; return; }
    n_cgp = vk.vkCreateGraphicsPipelines; vk.vkCreateGraphicsPipelines = w_cgp; n_dp = vk.vkDestroyPipeline; vk.vkDestroyPipeline = w_dp;
    n_vb2 = vk.vkCmdBindVertexBuffers2; vk.vkCmdBindVertexBuffers2 = w_vb2; n_ib = vk.vkCmdBindIndexBuffer; vk.vkCmdBindIndexBuffer = w_ib;
    if (vk.vkCmdBindIndexBuffer2KHR) { n_ib2 = vk.vkCmdBindIndexBuffer2KHR; vk.vkCmdBindIndexBuffer2KHR = w_ib2; }
    if (vk.vkCmdSetVertexInputEXT) { n_vin = vk.vkCmdSetVertexInputEXT; vk.vkCmdSetVertexInputEXT = w_vin; }
    n_vbp = vk.vkCmdBindPipeline; vk.vkCmdBindPipeline = w_vbp;
    if (g_vbc_on && vk.vkCmdDrawIndexed && vk.vkCmdDraw) { n_mdi = vk.vkCmdDrawIndexed; vk.vkCmdDrawIndexed = w_mdi; n_mdd = vk.vkCmdDraw; vk.vkCmdDraw = w_mdd; }   // [rdr-multidraw]
    VLOG("[rdr-binds] on: %s", g_vbd_on ? "vertex buffer, index buffer and vertex input calls that repeat what the replay's command buffer holds are not recorded (DM_RDR_VB_DEDUP)" : "repeats counted only");
}
extern uint64_t vka_rdr_flt[4]; extern _Atomic uint64_t vka_rdr_pipe_same;
extern uint64_t vka_rdr_pd_hist[2][7], vka_rdr_pd_type[4], vka_rdr_eds3[4];
static void phase1_lines(uint64_t frame, int first) {   // SEASONS RDR: Blitz6 phase 1 (DM_RDR_TELEMETRY=1): what decides descriptor buffers, multi-draw and EDS3
    static uint64_t pf, ph[2][7], pt[4], pe[4], pmn[2], pmo[2], pmr[4];
    uint64_t h[2][7], ty[4], e[4], mn[2], mo[2], mr[4];
    for (int a = 0; a < 2; a++) for (int b = 0; b < 7; b++) h[a][b] = __atomic_load_n(&vka_rdr_pd_hist[a][b], __ATOMIC_RELAXED);
    for (int i = 0; i < 4; i++) { ty[i] = __atomic_load_n(&vka_rdr_pd_type[i], __ATOMIC_RELAXED); e[i] = __atomic_load_n(&vka_rdr_eds3[i], __ATOMIC_RELAXED); mr[i] = atomic_load(&g_md_run[i]); }
    for (int i = 0; i < 2; i++) { mn[i] = atomic_load(&g_md_n[i]); mo[i] = atomic_load(&g_md_ok[i]); }
    if (!first && frame > pf) {
        double nf = (double)(frame - pf); char b0[200], b1[200]; static const char *const bn[7] = {"1", "2", "3-4", "5-8", "9-16", "17-32", "33+"};
        size_t o0 = 0, o1 = 0; double np = 0, sp = 0, sf = 0;
        static const double mid[7] = {1, 2, 3.5, 6.5, 12.5, 24.5, 40};
        for (int b = 0; b < 7; b++) { double x0 = (h[0][b] - ph[0][b]) / nf, x1 = (h[1][b] - ph[1][b]) / nf; np += x0; sp += x0 * mid[b]; sf += x1 * mid[b];
            o0 += (size_t)snprintf(b0 + o0, sizeof b0 - o0, "%s %s:%.0f", b ? "," : "", bn[b], x0); o1 += (size_t)snprintf(b1 + o1, sizeof b1 - o1, "%s %s:%.0f", b ? "," : "", bn[b], x1); }
        VLOG("[rdr-desc] per frame: %.0f descriptor pushes (about %.1f descriptors each, whole sets about %.1f); descriptors a push by bucket:%s; whole set sizes:%s; "
             "descriptor types in whole sets: uniform buffers %.0f, storage buffers %.0f, images and samplers %.0f, texel buffers %.0f",
             np, np > 0 ? sp / np : 0, np > 0 ? sf / np : 0, b0, b1, (ty[0] - pt[0]) / nf, (ty[1] - pt[1]) / nf, (ty[2] - pt[2]) / nf, (ty[3] - pt[3]) / nf);
        double ec = (e[0] - pe[0]) / nf;
        VLOG("[rdr-eds3] per frame: %.0f graphics pipeline binds compared with the one before: %.0f other shaders or layout, %.0f differ only in states extended dynamic state 3 "
             "sets (%.0f%%: could go), %.0f differ in other key fields too", ec, (e[1] - pe[1]) / nf, (e[2] - pe[2]) / nf, ec > 0 ? 100.0 * (e[2] - pe[2]) / nf / ec : 0, (e[3] - pe[3]) / nf);
        double di = (mn[0] - pmn[0]) / nf, oi = (mo[0] - pmo[0]) / nf, dd = (mn[1] - pmn[1]) / nf, od = (mo[1] - pmo[1]) / nf;
        VLOG("[rdr-multidraw] per frame: indexed draws %.0f, of which %.0f (%.0f%%) could join the draw before in one vkCmdDrawMultiIndexedEXT; plain draws %.0f, %.0f could join; "
             "runs of 2: %.1f, 3-4: %.1f, 5-8: %.1f, 9+: %.1f%s", di, oi, di > 0 ? 100.0 * oi / di : 0, dd, od, (mr[0] - pmr[0]) / nf, (mr[1] - pmr[1]) / nf, (mr[2] - pmr[2]) / nf, (mr[3] - pmr[3]) / nf,
             di > 0 && oi / di < 0.15 ? " (under 15%: multi-draw not worth doing)" : "");
    }
    pf = frame; memcpy(ph, h, sizeof ph); memcpy(pt, ty, sizeof pt); memcpy(pe, e, sizeof pe); memcpy(pmn, mn, sizeof pmn); memcpy(pmo, mo, sizeof pmo); memcpy(pmr, mr, sizeof pmr);
}
static void binds_line(uint64_t frame, int first) {
    if (!g_vbc_on && !g_vbd_on) return;
    static uint64_t pf, pn[4], pr[4], ps[4], pfl[4], ppsame, pinv;
    uint64_t n[4], r[4], s[4], fl[4], psame = atomic_load(&vka_rdr_pipe_same), inv = atomic_load(&g_vbc_vininv);
    for (int i = 0; i < 4; i++) { n[i] = atomic_load(&g_vbc_n[i]); r[i] = atomic_load(&g_vbc_rep[i]); s[i] = atomic_load(&g_vbc_skip[i]); fl[i] = __atomic_load_n(&vka_rdr_flt[i], __ATOMIC_RELAXED); }
    if (!first && frame > pf) {
        double nf = (double)(frame - pf);
        VLOG("[rdr-binds] per frame, as the draw path calls Vulkan (after its filters; before DM_RDR_VB_DEDUP): vertex buffer binds %.0f (%.0f repeat what is bound, %.0f not recorded), "
             "index buffer binds %.0f (%.0f, %.0f), vertex input sets %.0f (%.0f, %.0f), pipeline binds %.0f (%.0f repeat the bound one); vertex input tracking dropped by a pipeline "
             "without dynamic vertex input %.1f", (n[0] - pn[0]) / nf, (r[0] - pr[0]) / nf, (s[0] - ps[0]) / nf, (n[1] - pn[1]) / nf, (r[1] - pr[1]) / nf, (s[1] - ps[1]) / nf,
             (n[2] - pn[2]) / nf, (r[2] - pr[2]) / nf, (s[2] - ps[2]) / nf, (n[3] - pn[3]) / nf, (r[3] - pr[3]) / nf, (inv - pinv) / nf);
        VLOG("[rdr-binds] per frame, kept from Vulkan by the draw path's own filters (before the counts above): vertex buffer slots %.0f (DM_VK_VB_FILTER), vertex input sets %.0f, "
             "index buffer binds %.0f, draws with vertex input and buffers not looked at %.0f (DM_VK_VIN_SKIP), graphics pipeline binds %.0f (DM_VK_DYN_FILTER)",
             (fl[0] - pfl[0]) / nf, (fl[1] - pfl[1]) / nf, (fl[2] - pfl[2]) / nf, (fl[3] - pfl[3]) / nf, (psame - ppsame) / nf);
    }
    pf = frame; memcpy(pn, n, sizeof pn); memcpy(pr, r, sizeof pr); memcpy(ps, s, sizeof ps); memcpy(pfl, fl, sizeof pfl); ppsame = psame; pinv = inv;
    phase1_lines(frame, first);   // SEASONS RDR: [rdr-desc], [rdr-eds3], [rdr-multidraw]
}
// [rdr-shadow] (DM_RDR_TELEMETRY=1; a report only): the depth-only render passes of 1024x1024 or more in the last whole frame: which image (serial, its size and layers),
// which level and layers each pass draws into, its load op and draws. Cascaded shadow maps show as several such passes; whether they are layers or regions of one image
// or images of their own, and whether the same image is drawn twice in a frame, is what decides if they could share one attachment or one pass
typedef struct { uint64_t serial; uint32_t lv, l0, nl, w, h, iw, ih, il, fmt; char ld; uint64_t draws; } rdr_shpass;
extern rdr_shpass vka_rdr_sh_last[16]; extern int vka_rdr_sh_nlast; extern uint64_t vka_rdr_sh_lastf;
static void shadow_line(void) {
    int n = vka_rdr_sh_nlast; if (!n) return;
    char line[1400]; size_t o = 0; int distinct = 0; uint64_t draws = 0;
    for (int i = 0; i < n && o + 1 < sizeof line; i++) { const rdr_shpass *e = &vka_rdr_sh_last[i]; int seen = 0; for (int j = 0; j < i; j++) seen |= vka_rdr_sh_last[j].serial == e->serial; distinct += !seen; draws += e->draws;
        o += (size_t)snprintf(line + o, sizeof line - o, "%s serial %llu (%ux%u x%u) level %u layers %u+%u %ux%u fmt %u load %c, %llu draws%s", i ? ";" : "", (unsigned long long)e->serial, e->iw, e->ih, e->il,
                              e->lv, e->l0, e->nl, e->w, e->h, e->fmt, e->ld, (unsigned long long)e->draws, seen ? " (same image again)" : ""); }
    VLOG("[rdr-shadow] frame %llu: %d depth-only passes of 1024 or more, %d images, %llu draws:%s", (unsigned long long)vka_rdr_sh_lastf, n, distinct, (unsigned long long)draws, line);
}
// SEASONS RDR: [rdr-replay] (DM_RDR_PROF; printed by the profiler thread every 5 s, vka_prof.c): what the replay thread's time a frame is made of. The worker's jobs
// (submissions, presents, the rest) and its idle time; a submission's begin (with the texture prepare apart) and commit (waiting for the encoder, the upload batches,
// vkQueueSubmit); the time in each kind of command record (vka_exec.c exec); the vkCmd calls recorded into the replay's command buffers by kind (vka_enc.c), the bytes
// of push constants and buffer updates, descriptor writes in push sets and in vkUpdateDescriptorSets, command buffers begun and queue submits (wrapped below)
_Atomic uint64_t vka_rdr_job_ns[4];   // vka_worker.c: submissions, presents, other jobs, idle
_Atomic uint64_t vka_rdr_env_hits;    // DM_RDR_ENV_CACHE (vka.h vka_getenv_c)
int vka_rdr_env_cache_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_RDR_ENV_CACHE"); v = e && atoi(e) != 0; } return v; }
extern _Atomic uint64_t vka_rdr_opk_ns[9], vka_rdr_opk_n[9];
void vka_exec_phases(uint64_t *begin, uint64_t *prep, uint64_t *commit); void vka_exec_commit_parts(uint64_t *enc, uint64_t *up, uint64_t *sub);
int vka_enc_cmd_counts(uint64_t *n, const char **names, int max, uint64_t *pc_bytes, uint64_t *ub_bytes, uint64_t *pd_writes);
int vka_rdr_prof_on(void);
static PFN_vkUpdateDescriptorSets n_uds; static PFN_vkBeginCommandBuffer n_bcb; static PFN_vkQueueSubmit n_qs;
static _Atomic uint64_t g_uds_n, g_uds_w, g_bcb_n, g_qs_n;
static VKAPI_ATTR void VKAPI_CALL w_uds(VkDevice d, uint32_t nw, const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *c) {
    atomic_fetch_add_explicit(&g_uds_n, 1, memory_order_relaxed); atomic_fetch_add_explicit(&g_uds_w, nw, memory_order_relaxed); n_uds(d, nw, w, nc, c); }
static VKAPI_ATTR VkResult VKAPI_CALL w_bcb(VkCommandBuffer cb, const VkCommandBufferBeginInfo *b) { atomic_fetch_add_explicit(&g_bcb_n, 1, memory_order_relaxed); return n_bcb(cb, b); }
static VKAPI_ATTR VkResult VKAPI_CALL w_qs(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) { atomic_fetch_add_explicit(&g_qs_n, 1, memory_order_relaxed); return n_qs(q, n, s, f); }
void vka_rdr_prof_install(void) {
    if (!vka_rdr_prof_on()) return;
    if (vk.vkUpdateDescriptorSets) { n_uds = vk.vkUpdateDescriptorSets; vk.vkUpdateDescriptorSets = w_uds; }
    if (vk.vkBeginCommandBuffer) { n_bcb = vk.vkBeginCommandBuffer; vk.vkBeginCommandBuffer = w_bcb; }
    if (vk.vkQueueSubmit) { n_qs = vk.vkQueueSubmit; vk.vkQueueSubmit = w_qs; }
    void vka_rdr_prof_start(void); vka_rdr_prof_start();
}
void vka_rdr_replay_report(uint64_t frames) {
    if (!frames) return;
    static uint64_t pj[4], pb, pp, pc, pce, pcu, pcs, pk[9], pkn[9], pcmd[96], ppcb, pubb, ppdw, puds, pudw, pbcb, pqs;
    double nf = (double)frames; uint64_t j[4]; for (int i = 0; i < 4; i++) j[i] = atomic_load(&vka_rdr_job_ns[i]);
    uint64_t b, p, c, ce, cu, cs; vka_exec_phases(&b, &p, &c); vka_exec_commit_parts(&ce, &cu, &cs);
    VLOG("[rdr-replay] per frame: worker submissions %.2f ms, presents %.2f, other jobs %.2f, idle %.2f; submission begin %.2f (texture prepare %.2f), commit %.2f (encoder wait %.2f, upload batches %.2f, vkQueueSubmit %.2f)",
         (j[0] - pj[0]) / 1e6 / nf, (j[1] - pj[1]) / 1e6 / nf, (j[2] - pj[2]) / 1e6 / nf, (j[3] - pj[3]) / 1e6 / nf, (b - pb) / 1e6 / nf, (p - pp) / 1e6 / nf, (c - pc) / 1e6 / nf,
         (ce - pce) / 1e6 / nf, (cu - pcu) / 1e6 / nf, (cs - pcs) / 1e6 / nf);
    memcpy(pj, j, sizeof pj); pb = b; pp = p; pc = c; pce = ce; pcu = cu; pcs = cs;
    static const char *const kn[9] = {"draws", "dispatches", "clears", "copies", "uniform updates", "barriers", "render targets", "waits/events/counters", "state and binds"};
    char line[1600]; size_t o = 0;
    for (int i = 0; i < 9 && o + 1 < sizeof line; i++) { uint64_t ns = atomic_load(&vka_rdr_opk_ns[i]), n = atomic_load(&vka_rdr_opk_n[i]);
        o += (size_t)snprintf(line + o, sizeof line - o, "%s %s %.0f (%.2f ms)", i ? "," : "", kn[i], (n - pkn[i]) / nf, (ns - pk[i]) / 1e6 / nf); pk[i] = ns; pkn[i] = n; }
    VLOG("[rdr-replay] command records per frame:%s", line);
    uint64_t cn[96]; const char *cnm[96]; uint64_t pcb, ubb, pdw; int nc = vka_enc_cmd_counts(cn, cnm, 96, &pcb, &ubb, &pdw);
    int ord[96]; for (int i = 0; i < nc; i++) ord[i] = i;
    for (int a = 0; a < nc; a++) for (int bb = a + 1; bb < nc; bb++) if (cn[ord[bb]] - pcmd[ord[bb]] > cn[ord[a]] - pcmd[ord[a]]) { int x = ord[a]; ord[a] = ord[bb]; ord[bb] = x; }
    uint64_t tot = 0; for (int i = 0; i < nc; i++) tot += cn[i] - pcmd[i];
    o = 0; for (int r = 0; r < nc && r < 24 && o + 1 < sizeof line; r++) { int i = ord[r]; if (cn[i] == pcmd[i]) break; o += (size_t)snprintf(line + o, sizeof line - o, "%s %s %.0f", r ? "," : "", cnm[i], (cn[i] - pcmd[i]) / nf); }
    for (int i = 0; i < nc; i++) pcmd[i] = cn[i];
    uint64_t uds = atomic_load(&g_uds_n), udw = atomic_load(&g_uds_w), bcb = atomic_load(&g_bcb_n), qs = atomic_load(&g_qs_n);
    VLOG("[rdr-replay] vkCmd calls recorded per frame %.0f:%s; push constants %.1f KB, buffer updates %.1f KB, push descriptor writes %.0f; vkUpdateDescriptorSets %.1f calls / %.0f writes; command buffers begun %.1f, queue submits %.1f",
         tot / nf, line, (pcb - ppcb) / 1024.0 / nf, (ubb - pubb) / 1024.0 / nf, (pdw - ppdw) / nf, (uds - puds) / nf, (udw - pudw) / nf, (bcb - pbcb) / nf, (qs - pqs) / nf);
    ppcb = pcb; pubb = ubb; ppdw = pdw; puds = uds; pudw = udw; pbcb = bcb; pqs = qs;
}
static void transient_line(uint64_t frame) {
    if (!vka_rdr_transient_on()) return;
    static uint64_t pf, ps; uint64_t s = atomic_load(&vka_rdr_tr_skip); int nc = 0; for (int i = 0; i < 64; i++) nc += atomic_load_explicit(&vka_tr_img[i], memory_order_relaxed) != VK_NULL_HANDLE;
    if (frame > pf && pf) VLOG("[rdr-transient] up to frame %llu: %d candidates, %llu storing nothing so far, %llu backed out; stores skipped %.1f a frame",
                               (unsigned long long)frame, nc, (unsigned long long)atomic_load(&vka_rdr_tr_on_n), (unsigned long long)atomic_load(&vka_rdr_tr_back), (s - ps) / (double)(frame - pf));
    pf = frame; ps = s;
}
// [rdr-redundant] (DM_RDR_TELEMETRY=1; counters only, nothing changes): per frame over the last 300 frames, clears the same as the one just before with nothing between;
// clears done outside a pass (the pass after them loads the target) and whole clears that came late in a pass (the pass loaded the target first); passes begun again on
// the targets of the pass that just ended, with nothing between (could have been one pass; DM_VK_CHUNK_PASS's splits count here) and with work between; graphics pipeline
// binds asked for that were the pipeline already bound (the dynamic-state filter skips them) and push descriptor sets that were the same as the last (skipped)
extern _Atomic uint64_t vka_rdr_mg_n, vka_rdr_mg_bytes; void vka_rdr_merge_stats(char *o, size_t n);   // vka_draw.c (DM_RDR_PASS_MERGE)
extern _Atomic uint64_t vka_rdr_clr_same, vka_rdr_clr_out, vka_rdr_rp_same0, vka_rdr_rp_same1, vka_rdr_load_clr, vka_rdr_pipe_bind, vka_rdr_pipe_same, vka_rdr_push, vka_rdr_push_same;
static void redundant_line(uint64_t frame, int first) {
    static uint64_t pf, p[9]; uint64_t v[9] = {atomic_load(&vka_rdr_clr_same), atomic_load(&vka_rdr_clr_out), atomic_load(&vka_rdr_load_clr), atomic_load(&vka_rdr_rp_same0), atomic_load(&vka_rdr_rp_same1),
                                               atomic_load(&vka_rdr_pipe_bind), atomic_load(&vka_rdr_pipe_same), atomic_load(&vka_rdr_push), atomic_load(&vka_rdr_push_same)};
    if (!first && frame > pf) { double nf = (double)(frame - pf), d[9]; for (int i = 0; i < 9; i++) d[i] = (v[i] - p[i]) / nf;
        VLOG("[rdr-redundant] up to frame %llu, per frame: identical clears back to back %.1f; clears outside a pass %.1f, whole clears late in a loaded pass %.1f; passes again on the same targets with nothing between %.1f, with work between %.1f; "
             "pipeline binds %.0f made / %.0f the same as bound; push descriptor sets %.0f pushed / %.0f the same as the last",
             (unsigned long long)frame, d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[8]);
        static uint64_t pmn, pmb; uint64_t mn = atomic_load(&vka_rdr_mg_n), mb = atomic_load(&vka_rdr_mg_bytes); char ms[700]; vka_rdr_merge_stats(ms, sizeof ms);
        VLOG("[rdr-redundant] passes up to frame %llu: merged %.1f a frame (DM_RDR_PASS_MERGE %s), ~%.0f MiB of store and load saved a frame%s", (unsigned long long)frame, (mn - pmn) / nf,
             vka_rdr_merge_on() ? "on" : "off", (mb - pmb) / 1048576.0 / nf, ms);
        pmn = mn; pmb = mb;
        if (g_bd_on > 0) { static uint64_t pbm, pbs; uint64_t bm = atomic_load(&g_bd_made), bs = atomic_load(&g_bd_skip);
            VLOG("[rdr-redundant] binds up to frame %llu (DM_RDR_BIND_DEDUP): pipeline binds recorded %.0f a frame, not recorded as repeats %.0f a frame", (unsigned long long)frame, (bm - pbm) / nf, (bs - pbs) / nf);
            pbm = bm; pbs = bs; } }
    pf = frame; memcpy(p, v, sizeof p);
}
// [rdr-ubwc] (DM_RDR_TELEMETRY=1): every kind of image img_create_ makes (VkFormat, usage, flags, format list, samples, mipped, layered), with how many and how much
// memory. Whether a kind is compressed (UBWC on Adreno) is not something Vulkan reports, so the first image of each kind is probed: the same create info is made again
// with MUTABLE_FORMAT and no format list (which Turnip and Qualcomm's driver cannot compress) and its memory requirements compared; a smaller size without the flags means
// the real image carries compression metadata. Kinds under 64x64 are left out (no bandwidth to speak of). A line per new kind; a summary of the 12 largest every 300 frames
typedef struct { VkFormat f; VkImageUsageFlags u; VkImageCreateFlags fl; uint32_t nfl, smp, mip, lay, nvn; int ubwc, fix; uint64_t n, bytes, one, plain; uint32_t w, h; } ub_kind;
enum { UB_N = 160 };
static ub_kind g_ub[UB_N]; static int g_nub; static pthread_mutex_t g_ubmu = PTHREAD_MUTEX_INITIALIZER;
static void usage_str(VkImageUsageFlags u, char *o, size_t n) {
    snprintf(o, n, "%s%s%s%s%s%s%s", u & VK_IMAGE_USAGE_TRANSFER_SRC_BIT ? "src " : "", u & VK_IMAGE_USAGE_TRANSFER_DST_BIT ? "dst " : "", u & VK_IMAGE_USAGE_SAMPLED_BIT ? "sampled " : "",
             u & VK_IMAGE_USAGE_STORAGE_BIT ? "STORAGE " : "", u & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT ? "color " : "", u & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT ? "depth " : "",
             u & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT ? "transient " : "");
}
static void flags_str(VkImageCreateFlags f, uint32_t nfl, char *o, size_t n) {
    snprintf(o, n, "%s%s%s%s%s%s", f & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT ? (nfl ? "mutable+list " : "MUTABLE-NO-LIST ") : "", f & VK_IMAGE_CREATE_EXTENDED_USAGE_BIT ? "EXTENDED " : "",
             f & VK_IMAGE_CREATE_ALIAS_BIT ? "alias " : "", f & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT ? "cube " : "", f & VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT ? "2d-array " : "",
             f & VK_IMAGE_CREATE_SPARSE_BINDING_BIT ? "sparse " : "");
}
void vka_rdr_ubwc_note(const VkImageCreateInfo *ci, const VkMemoryRequirements *mr, uint32_t nvn_format, int ubfix) {
    if (ci->extent.width * ci->extent.height < 64 * 64) return;
    uint32_t nfl = 0; for (const VkBaseInStructure *p = ci->pNext; p; p = p->pNext) if (p->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) nfl = ((const VkImageFormatListCreateInfo *)p)->viewFormatCount;
    uint32_t mip = ci->mipLevels > 1, lay = ci->arrayLayers > 1 || ci->imageType == VK_IMAGE_TYPE_3D;
    pthread_mutex_lock(&g_ubmu);
    for (int i = 0; i < g_nub; i++) { ub_kind *k = &g_ub[i];
        if (k->f == ci->format && k->u == ci->usage && k->fl == ci->flags && k->nfl == nfl && k->smp == (uint32_t)ci->samples && k->mip == mip && k->lay == lay) { k->n++; k->bytes += mr->size; pthread_mutex_unlock(&g_ubmu); return; } }
    if (g_nub == UB_N) { pthread_mutex_unlock(&g_ubmu); return; }
    ub_kind *k = &g_ub[g_nub++]; memset(k, 0, sizeof *k);
    *k = (ub_kind){ci->format, ci->usage, ci->flags, nfl, (uint32_t)ci->samples, mip, lay, nvn_format, -1, ubfix, 1, mr->size, mr->size, 0, ci->extent.width, ci->extent.height};
    pthread_mutex_unlock(&g_ubmu);
    VkImageCreateInfo p = *ci; p.pNext = NULL; p.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;   // the probe: the same image the driver cannot compress
    VkImage img; VkMemoryRequirements pr = {0}; int ub = -1;
    if (!vk.vkCreateImage(V.dev, &p, NULL, &img)) { vk.vkGetImageMemoryRequirements(V.dev, img, &pr); vk.vkDestroyImage(V.dev, img, NULL); ub = (ci->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) && !nfl ? 0 : pr.size < mr->size; }
    k->ubwc = ub; k->plain = pr.size;
    char us[96], fs[96]; usage_str(ci->usage, us, sizeof us); flags_str(ci->flags, nfl, fs, sizeof fs);
    VLOG("[rdr-ubwc] new kind: VkFormat %d (NVN %#x) %ux%u, %u levels, %u layers, %u samples, tiling %s, usage %sflags %s(format list of %u): %llu bytes, %llu without compression: compressed %s%s",
         ci->format, nvn_format, ci->extent.width, ci->extent.height, ci->mipLevels, ci->arrayLayers, (unsigned)ci->samples, ci->tiling == VK_IMAGE_TILING_OPTIMAL ? "optimal" : "LINEAR",
         us, fs, nfl, (unsigned long long)mr->size, (unsigned long long)pr.size, ub < 0 ? "unknown (the probe was refused)" : ub ? "yes" : "NO", ubfix ? " (storage use dropped by DM_RDR_UBWC_FIX)" : "");
}
extern _Atomic uint64_t vka_rdr_ubfix_n, vka_rdr_ubfix_up;   // vka_tex.c (DM_RDR_UBWC_FIX)
static void ubwc_line(uint64_t frame) {
    ub_kind k[UB_N]; int n; pthread_mutex_lock(&g_ubmu); n = g_nub; memcpy(k, g_ub, sizeof(k[0]) * (size_t)n); pthread_mutex_unlock(&g_ubmu);
    if (!n) return;
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) if (k[j].bytes > k[i].bytes) { ub_kind x = k[i]; k[i] = k[j]; k[j] = x; }
    uint64_t on = 0, off = 0; for (int i = 0; i < n; i++) { if (k[i].ubwc == 1) on += k[i].bytes; else if (k[i].ubwc == 0) off += k[i].bytes; }
    char line[1600]; size_t o = 0;
    for (int i = 0; i < n && i < 12 && o + 1 < sizeof line; i++) { char us[96], fs[96]; usage_str(k[i].u, us, sizeof us); flags_str(k[i].fl, k[i].nfl, fs, sizeof fs);
        o += (size_t)snprintf(line + o, sizeof line - o, "%s VkFormat %d %s/%s%s x%llu %.0f MiB %s", i ? ";" : "", k[i].f, us, fs, k[i].smp > 1 ? " msaa" : "", (unsigned long long)k[i].n, k[i].bytes / 1048576.0,
                              k[i].ubwc < 0 ? "?" : k[i].ubwc ? "UBWC" : "NO-UBWC"); }
    VLOG("[rdr-ubwc] up to frame %llu: %d kinds made, %.0f MiB compressed, %.0f MiB not; DM_RDR_UBWC_FIX dropped storage on %llu images (%llu remade with it); largest:%s",
         (unsigned long long)frame, n, on / 1048576.0, off / 1048576.0, (unsigned long long)atomic_load(&vka_rdr_ubfix_n), (unsigned long long)atomic_load(&vka_rdr_ubfix_up), line);
}
// [rdr-telemetry] cost: what the telemetry itself takes. The clock read's cost is measured once on the device (1000 pairs); the timed calls since the last summary
// (DM_RDR_TELEMETRY_FULL=1) times it is the per-call timing's share, and this summary times itself (it runs on the game's presenting thread every 300 frames)
static void cost_line(uint64_t frame, int first, double summary_ms) {
    static double pair_ns = -1; static uint64_t pf, pcalls;
    if (pair_ns < 0) { uint64_t t0 = now_ns(); volatile uint64_t s = 0; for (int i = 0; i < 1000; i++) s += now_ns() + now_ns(); pair_ns = (now_ns() - t0) / 1000.0; (void)s; }
    uint64_t calls = 0; for (int k = 0; k < VRT_N; k++) calls += atomic_load(&vka_rt_n[k]);
    if (!first && frame > pf) { double nf = (double)(frame - pf), per = (calls - pcalls) / nf, ms = per * pair_ns / 1e6;
        VLOG("[rdr-telemetry] cost up to frame %llu: per-call timing %s, %.0f timed calls a frame, about %.3f ms a frame (%.1f%% of 16.7 ms; a clock pair %.0f ns); this summary %.2f ms every 300 frames",
             (unsigned long long)frame, vka_rt_on() ? "on (DM_RDR_TELEMETRY_FULL=1)" : "off", per, ms, ms / 16.67 * 100, pair_ns, summary_ms); }
    pf = frame; pcalls = calls;
}
void vka_rdr_summary(uint64_t frame) {
    static int calls; int first = !calls++; uint64_t ts0 = now_ns();
    display_line(frame);
    gpuparts_line(frame, first);
    threads_line(frame, first);
    textures_line(frame, first);
    ubwc_line(frame);
    transient_line(frame);
    redundant_line(frame, first);
    shadow_line();
    binds_line(frame, first);   // SEASONS RDR: [rdr-binds]
    { void dm_rdr_sync_report(uint64_t frame, int first); dm_rdr_sync_report(frame, first); }   // SEASONS RDR: [rdr-sync] (hle_thread.c)
    { void vka_rdr_query_line(uint64_t frame, int first); vka_rdr_query_line(frame, first); }   // SEASONS RDR: [rdr-query] (vka_exec.c)
    {   // SEASONS RDR: DM_RDR_FENCE_FAST and DM_RDR_LC_LAZY's counters, the address lookups' misses
        extern _Atomic uint64_t vka_rdr_fence_fast_n, vka_rdr_lc_miss, vka_rdr_lc_clear; int vka_rdr_fence_fast_on(void);
        static uint64_t pf, pff, plm, plc; uint64_t ff = atomic_load(&vka_rdr_fence_fast_n), lm = atomic_load(&vka_rdr_lc_miss), lc = atomic_load(&vka_rdr_lc_clear);
        const char *lz = getenv("DM_RDR_LC_LAZY"); int lazy = lz && atoi(lz) != 0;
        if (!first && frame > pf) { double nf = (double)(frame - pf);
            VLOG("[rdr-telemetry] hot path per frame: address lookup cache misses %.0f, new segment generations seen %.1f (%s); last-fence reads without the lock %.0f%s",
                 (lm - plm) / nf, (lc - plc) / nf, lazy ? "no cache clear: DM_RDR_LC_LAZY" : "each clears the cache", (ff - pff) / nf, vka_rdr_fence_fast_on() ? " (DM_RDR_FENCE_FAST)" : " (DM_RDR_FENCE_FAST off)"); }
        pf = frame; pff = ff; plm = lm; plc = lc;
    }
    {   // SEASONS RDR: DM_RDR_ENV_CACHE's counter (vka.h vka_getenv_c)
        static uint64_t peh, pf; uint64_t eh = atomic_load(&vka_rdr_env_hits);
        if (vka_rdr_env_cache_on() && !first && frame > pf) VLOG("[rdr-telemetry] env cache: %.1f getenv calls a frame answered from the cache (DM_RDR_ENV_CACHE)", (double)(eh - peh) / (double)(frame - pf));
        peh = eh; pf = frame;
    }
    cost_line(frame, first, (now_ns() - ts0) / 1e6);
}
#endif
