"""SEASONS RDR [rdr] (Phase O correction, CLAUDE.md rule 4): the standalone SZNS RDR app is recognised from the build's identity (BuildConfig.NX_SZNS_RDR,
set in android/app/build.gradle from -PnxAppId with the same conditions as applicationId), never from a package-name literal in Java."""
import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
JAVA = REPO / 'android/app/src/main/java'


class StandaloneIdentity(unittest.TestCase):
    def test_no_package_literal_in_java(self):
        hits = [f'{p.relative_to(REPO)}: {m.group(0)}' for p in JAVA.rglob('*.java')
                for m in re.finditer(r'"dev\.nxnative\.android\.seasonsrdr"', p.read_text(encoding='utf-8'))]
        self.assertEqual(hits, [])

    def test_both_checks_read_the_build_identity(self):
        r = (JAVA / 'dev/nxnative/android/RdrCpuScheduling.java').read_text(encoding='utf-8')
        b = (JAVA / 'dev/peanuts/ui/SeasonsBrand.java').read_text(encoding='utf-8')
        self.assertRegex(r, r'static boolean standalone\(Context context\) \{\s+return BuildConfig\.NX_SZNS_RDR;')
        self.assertRegex(b, r'public static boolean isRdr\(Context c\) \{\s+return dev\.nxnative\.android\.BuildConfig\.NX_SZNS_RDR;')

    def test_flag_has_the_application_id_conditions(self):
        g = (REPO / 'android/app/build.gradle').read_text(encoding='utf-8')
        # applicationId: nxLive -> bananative, nxPlay -> play, nxApp -> dev.nxnative.android.<nxAppId>; the flag is true exactly for the last with seasonsrdr
        self.assertIn("""applicationId nxLive ? 'dev.bananative.android' : nxPlay ? 'dev.nxnative.android.play' : nxApp ? "dev.nxnative.android.$nxAppId" : 'dev.nxnative.android'""", g)
        self.assertIn("""buildConfigField 'boolean', 'NX_SZNS_RDR', "${!nxLive && !nxPlay && nxApp && nxAppId == 'seasonsrdr'}\"""", g)
        self.assertNotIn('applicationIdSuffix', g)   # a suffix would make the package differ from the flag's condition


if __name__ == '__main__':
    unittest.main()
