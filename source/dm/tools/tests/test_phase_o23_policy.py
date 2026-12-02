"""SEASONS RDR [rdr] (O23): firmware-resilient launch policy. Runs RdrPolicyJvmTest (android/app/src/jvmtest; skipped without a JDK): policy separation of the 57 former
candidate defaults, firmware mismatch, independent Thermal Efficiency / inline encoding qualification, Automatic always Android-managed, user precedence. The source
checks pin the wiring: defaults before the user's lines before the scheduling choice, RDR-in-the-standalone-app only (non-RDR isolation), empty qualification lists in
every other app, the native prime-core rule (vka_cpuset.h cs_pick_prime_safe; t_android_cpuset runs its cases) and the once-per-launch reporting."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
NX = REPO / 'android/app/src/main/java/dev/nxnative/android'
TEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/RdrPolicyJvmTest.java'


def read(p): return (REPO / p).read_text(encoding='utf-8')


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class PolicyOnJvm(unittest.TestCase):
    def test_policy(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(NX / 'RdrPolicy.java'), str(TEST)], check=True, capture_output=True, text=True)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.RdrPolicyJvmTest'], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('RdrPolicyJvmTest: all checks passed', r.stdout)


    def test_o39_event_recovery(self):
        with tempfile.TemporaryDirectory() as d:
            fixture = TEST.with_name('RdrAffinityRecoveryTest.java')
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d,
                            str(NX / 'RdrAffinityRecovery.java'), str(fixture)], check=True)
            subprocess.run(['java', '-cp', d, 'dev.nxnative.android.RdrAffinityRecoveryTest'], check=True)


class Wiring(unittest.TestCase):
    def test_launch_order_and_precedence(self):
        g = read('android/app/src/main/java/dev/nxnative/android/GameActivity.java')
        a, u, c = g.index('RdrCandidate.addDefaults(this, id, env);'), g.index('env.addAll(user);'), g.index('RdrCpuScheduling.configure(this, id, env);')
        self.assertLess(a, u)   # the policy's defaults first: the user's own lines (env.txt, extra environment) win
        self.assertLess(u, c)   # the scheduling choice last: the Settings choice owns DM_RDR_CPUSET / DM_RDR_AFFINITY
        self.assertLess(c, g.index('{ String rdrPolicy = RdrCandidate.report(this, id, user); if (rdrPolicy != null) Native.note(rdrPolicy); }'))

    def test_rdr_and_standalone_only(self):
        c = read('android/app/src/main/java/dev/nxnative/android/RdrCandidate.java')
        self.assertIn('if (RdrPolicy.TITLE.equals(titleId) && RdrCpuScheduling.standalone(context)) env.addAll(decision().env);', c)
        self.assertIn('if (!RdrPolicy.TITLE.equals(titleId) || !RdrCpuScheduling.standalone(context)) return null;', c)
        self.assertNotIn('Build.FINGERPRINT)', c.replace('sha256(Build.FINGERPRINT)', ''))   # the raw fingerprint is only hashed
        s = read('android/app/src/main/java/dev/nxnative/android/RdrCpuScheduling.java')
        self.assertIn('if (!standalone(context) || !"01007820196A6000".equals(titleId)) return;', s)
        self.assertIn('env.removeIf(entry -> entry.startsWith("DM_RDR_AFFINITY=") || entry.startsWith("DM_RDR_CPUSET="));', s)
        self.assertIn('env.add("DM_RDR_CPUSET=" + resolve(choice(context), thermalApproved()));', s)
        self.assertIn('return RdrCandidate.thermalQualified();', s)
        p = read('android/app/src/main/java/dev/nxnative/android/RdrPolicy.java')
        self.assertIn('static final String TITLE = "01007820196A6000";', p)
        self.assertNotIn('android.', p)   # plain Java: runs on the JVM

    def test_lists_empty_in_other_apps(self):
        gr = read('android/app/build.gradle')
        for f, v in (('NX_RDR_QUALIFIED_MODELS', 'nxRdrModels'), ('NX_RDR_FIRMWARE_FINGERPRINTS', 'nxRdrFirmwareFps'), ('NX_RDR_THERMAL_FINGERPRINTS', 'nxRdrThermalFps'),
                     ('NX_RDR_INLINE_FINGERPRINTS', 'nxRdrInlineFps')):
            self.assertIn("buildConfigField 'String', '" + f + "', \"\\\"${nxAppId == 'seasonsrdr' ? " + v + " : ''}\\\"\"", gr)
        self.assertIn("def nxRdrFpList = /[a-f0-9]{64}(,[a-f0-9]{64})*/", gr)

    def test_native_prime_rule_and_reports(self):
        h = read('dm/gfx/vk_android/vka_cpuset.h')
        self.assertIn('static inline int cs_pick_prime_safe(', h)
        self.assertIn('else if (ncap == np) { a = cap1; b = cap2; }', h)                   # capacity only when every present CPU has one
        self.assertIn('else if (ncap > 0) r = CS_TOPO_MIXED;', h)                            # never a capacity against a frequency
        self.assertIn('else if (nfreq == np) { a = freq1; b = freq2; }', h)
        self.assertIn('if (present[c] && a[c] != b[c]) r = CS_TOPO_UNSTABLE;', h)
        self.assertIn('if (r == CS_TOPO_OK && k != 1) r = CS_TOPO_TIED;', h)
        self.assertIn('return !off ? CS_APPLY_NONE : left ? CS_APPLY_PARTIAL : CS_APPLY_COMPLETE;', h)
        r = read('dm/gfx/vk_android/vka_rdr.c')
        p = r[r.index('static int cs_prime_cpu(int *reason) {'):]
        p = p[:p.index('\n}\n')]
        self.assertNotIn('af_cpu_rank', p)
        self.assertIn('cs_read(c, "cpu_capacity")', p); self.assertIn('cs_read(c, "cpufreq/cpuinfo_max_freq")', p)
        self.assertEqual(p.count('cs_read(c, "cpu_capacity")'), 2)                         # read twice: stability
        self.assertIn('return cs_pick_prime_safe(present, cap1, cap2, f1, f2, 64, reason);', p)
        f = r[r.index('void vka_rdr_cpuset_apply(void) {'):]
        f = f[:f.index('\nvoid vka_rdr_affinity_tick(void) {')]
        self.assertNotIn('sched_getaffinity(0,', f)  # One caller cannot classify a process.
        self.assertIn('cs_pass("launch", 0);', f)
        self.assertIn('cs_apply_task_checked(tid, g_cs_prime', r)
        self.assertIn('p.different + p.missing', r)
        self.assertIn('out != CS_APPLY_COMPLETE', r)
        t = r[r.index('void vka_rdr_affinity_tick(void) {'):]
        self.assertIn('if (!reported && rdr_launch_report()) { reported = 1;', t[:600])
        self.assertIn('getenv("DM_RDR_LAUNCH_REPORT")', r)
        self.assertRegex(read('docs/env_switches.tsv'), r'\nDM_RDR_LAUNCH_REPORT\tdiagnostic\t')

    def test_inline_and_thermal_are_separate_lists(self):
        gr = read('android/app/build.gradle')
        for p in ('nxRdrFirmwareFingerprints', 'nxRdrThermalFingerprints', 'nxRdrInlineFingerprints', 'nxRdrQualifiedModels'):
            self.assertIn(f"providers.gradleProperty('{p}')", gr)


if __name__ == '__main__':
    unittest.main()
