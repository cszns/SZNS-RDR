"""Compile the production affinity pass with deterministic fake tasks and affinity syscalls."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest


REPO = Path(__file__).resolve().parents[3]
VULKAN = REPO / "dm" / "gfx" / "vk_android"
CC = shutil.which(os.environ.get("CC", "cc"))
HEAD = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { BASE = 101, PRIME = 3 };
static const unsigned prime = 1u << PRIME;
static const char *const names[] = {"caller", "worker", "named-special", "new-worker"};
static unsigned masks[4];
static unsigned long long births[] = {1001, 2001, 3001, 4001};
static int count = 3, cursor, writes, scans;
static int bad_get, bad_set, reuse_on_get, restrict_on_readback, narrow_on_refresh, worker_reads;
static struct dirent row;
static int fake_sched_getaffinity(pid_t tid, size_t size, cpu_set_t *mask) {
    assert(size == sizeof *mask);
    if (tid == 0) tid = BASE;  // Legacy caller-only check must get the restricted mask.
    int i = tid - BASE;
    if (i < 0 || i >= count || !births[i]) { errno = ESRCH; return -1; }
    if (i == 1 && bad_get) { errno = EPERM; return -1; }
    CPU_ZERO(mask);
    unsigned value = masks[i];
    if (i == 1 && ++worker_reads == 2 && narrow_on_refresh) value &= ~2u;
    for (int c = 0; c < 8; ++c) if (value & (1u << c)) CPU_SET(c, mask);
    if (i == 1 && reuse_on_get) { ++births[i]; reuse_on_get = 0; }
    return 0;
}
static int fake_sched_setaffinity(pid_t tid, size_t size, const cpu_set_t *mask) {
    int i = tid - BASE;
    assert(size == sizeof *mask && i >= 0 && i < count);
    if (i == 1 && bad_set) { errno = EINVAL; return -1; }
    unsigned wanted = 0;
    for (int c = 0; c < 8; ++c) if (CPU_ISSET(c, mask)) wanted |= 1u << c;
    assert(wanted && !(wanted & prime) && !(wanted & ~masks[i]));
    masks[i] = i == 1 && restrict_on_readback ? wanted & 1u : wanted;
    ++writes;
    return 0;
}
#define sched_getaffinity fake_sched_getaffinity
#define sched_setaffinity fake_sched_setaffinity
#include "vka_cpuset.h"
#define VLOG(...) (void)fprintf(stderr, __VA_ARGS__)
#define VRED(...) VLOG(__VA_ARGS__)
static void vka_rdr_replay_priority_recheck(void) {}
static int g_naf;
static void af_parse(void) {}
static int rdr_launch_report(void) { return 1; }
static int topology = PRIME;
static int cs_prime_cpu(int *reason) { *reason = topology < 0 ? CS_TOPO_TIED : CS_TOPO_OK; return topology; }
static DIR *fake_opendir(const char *path) {
    assert(!strcmp(path, "/proc/self/task"));
    cursor = 0;
    ++scans;
    return (DIR *)&row;
}
static struct dirent *fake_readdir(DIR *dir) {
    assert(dir == (DIR *)&row);
    if (cursor == count) return NULL;
    snprintf(row.d_name, sizeof row.d_name, "%d", BASE + cursor++);
    return &row;
}
static int fake_closedir(DIR *dir) { assert(dir == (DIR *)&row); return 0; }
static FILE *fake_fopen(const char *path, const char *mode) {
    int tid;
    char leaf[8];
    (void)mode;
    assert(sscanf(path, "/proc/self/task/%d/%7s", &tid, leaf) == 2);
    int i = tid - BASE;
    if (i < 0 || i >= count || !births[i]) { errno = ESRCH; return NULL; }
    FILE *file = tmpfile();
    assert(file);
    if (!strcmp(leaf, "comm")) fprintf(file, "%s\n", names[i]);
    else {
        fprintf(file, "%d (test ) thread) S", tid);
        for (int field = 4; field <= 39; ++field)
            fprintf(file, " %llu", field == 22 ? births[i] : 1ull);
        fputc('\n', file);
    }
    rewind(file);
    return file;
}
#define opendir fake_opendir
#define readdir fake_readdir
#define closedir fake_closedir
#define fopen fake_fopen
'''

TAIL = r'''
int main(int argc, char **argv) {
    assert(argc == 2);
    const char *scenario = argv[1];
    masks[0] = 1u;  // Existing caller already excludes Prime.
    masks[1] = prime | 3u;
    masks[2] = prime | 2u;
    masks[3] = prime | 1u;
    assert(setenv("DM_RDR_AFFINITY", "named=3", 1) == 0);
    assert(setenv("DM_RDR_CPUSET", !strcmp(scenario, "off") ? "0" : "launch-noprime", 1) == 0);
    if (!strcmp(scenario, "unsupported")) topology = -1;
    if (!strcmp(scenario, "cpuset")) bad_set = 1;
    if (!strcmp(scenario, "get-failure")) bad_get = 1;
    if (!strcmp(scenario, "reuse")) reuse_on_get = 1;
    if (!strcmp(scenario, "exit")) births[1] = 0;
    if (!strcmp(scenario, "readback")) restrict_on_readback = 1;
    if (!strcmp(scenario, "narrowing")) narrow_on_refresh = 1;
    vka_rdr_cpuset_apply();
    if (!strcmp(scenario, "off") || !strcmp(scenario, "unsupported")) {
        nxhost_rdr_affinity_reconcile(1);
        assert(!nxhost_rdr_affinity_ready() && !scans && !writes);
        return 0;
    }
    assert(nxhost_rdr_affinity_ready() && scans == 1);
    assert(masks[0] == 1u && masks[2] == (prime | 2u)); // Named rule takes precedence.
    vka_rdr_cpuset_apply();
    assert(scans == 1); // The existing render cadence performs no scan.
    if (bad_get || bad_set || !strcmp(scenario, "reuse") || !strcmp(scenario, "exit")) {
        assert(!writes && masks[1] == (prime | 3u));
        if (!strcmp(scenario, "cpuset")) {
            bad_set = 0;
            nxhost_rdr_affinity_reconcile(2);
            assert(masks[1] == 3u && writes == 1);
        }
        return 0;
    }
    assert(writes == 1 && masks[1] == (narrow_on_refresh || restrict_on_readback ? 1u : 3u));
    if (restrict_on_readback || narrow_on_refresh) return 0;
    masks[0] = prime; // Prime-only is left as-is.
    masks[1] |= prime;
    count = 4;
    nxhost_rdr_affinity_reconcile(1);
    assert(scans == 2 && writes == 3 && masks[0] == prime && masks[1] == 3u && masks[3] == 1u);
    masks[1] |= prime;
    nxhost_rdr_affinity_reconcile(3);
    assert(scans == 3 && writes == 4 && masks[1] == 3u);
    nxhost_rdr_affinity_shutdown();
    nxhost_rdr_affinity_reconcile(1);
    assert(scans == 3);
    return 0;
}
'''


@unittest.skipUnless(sys.platform.startswith("linux") and CC, "Linux host C compiler required")
class O39NativeAffinity(unittest.TestCase):
    def test_launch_and_lifecycle_reconciliation(self):
        text = (VULKAN / "vka_rdr.c").read_text(encoding="utf-8")
        # Use the actual named lookup with one injected rule. Topology selection
        # itself is exercised by the existing t_android_cpuset suite.
        a = text.index("enum { CS_MODE_OFF,")
        b = text.index("static long cs_read", a)
        policy = text[a:b].replace("g_af[r].name", "test_named_rule")
        a = text.index("static int cs_task_stat")
        b = text.index("void vka_rdr_affinity_tick", a)
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)
            # The fixture declares a policy rule without enabling named writes.
            head = HEAD.replace("static int g_naf;", 'static int g_naf = 1;\nstatic const char test_named_rule[] = "named";')
            (path / "fixture.c").write_text(head + "\n" + policy + "\n" + text[a:b] + "\n" + TAIL)
            flags = shlex.split(os.environ.get("O39_AFFINITY_CFLAGS", ""))
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-pthread", *flags,
                            "-I", str(VULKAN), str(path / "fixture.c"), "-o", str(path / "fixture")], check=True)
            for case in ("mixed", "off", "unsupported", "cpuset", "get-failure", "reuse",
                         "exit", "readback", "narrowing"):
                with self.subTest(case=case):
                    result = subprocess.run([path / "fixture", case], capture_output=True, text=True)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    if case in {"cpuset", "get-failure", "reuse", "exit", "readback"}:
                        self.assertIn("stage=launch pass=0 effective=partial", result.stderr)


if __name__ == "__main__":
    unittest.main()
