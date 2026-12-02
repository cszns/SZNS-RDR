"""SEASONS RDR [engine]: dm/tools/rdr_prof_symbolize.py names the libnxhost+0x<offset> entries of DM_RDR_PROF's [rdr-prof] lines
from an llvm-nm symbol map, and leaves everything else as it was."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import rdr_prof_symbolize as rps  # noqa: E402

MAP = """0000000000001000 T exec
0000000000001400 t opk_of
0000000000002000 d some_data
0000000000002000 T worker_main
0000000000003000 W weak_fn
""".splitlines()


class Symbolize(unittest.TestCase):
    def test_map_keeps_code_only(self):
        starts, names = rps.parse_map(MAP)
        self.assertEqual(starts, [0x1000, 0x1400, 0x2000, 0x3000])
        self.assertEqual(names, ['exec', 'opk_of', 'worker_main', 'weak_fn'])

    def test_line(self):
        starts, names = rps.parse_map(MAP)
        line = '[rdr-prof] thread vk-replay 123 host and library functions: libnxhost+0x1010 31.2%, libc.so:memcpy 5.0%, libnxhost+0x2004 (wait) 2.0%, libnxhost+0x10 1%\n'
        out = rps.symbolize(line, starts, names)
        self.assertIn('exec+0x10 31.2%', out)
        self.assertIn('libc.so:memcpy 5.0%', out)
        self.assertIn('worker_main+0x4 (wait)', out)
        self.assertIn('libnxhost+0x10 1%', out)   # before the first symbol: left as it was

    def test_other_lines_unchanged(self):
        starts, names = rps.parse_map(MAP)
        s = 'I nxnative: [rdr-replay] jobs a frame: 4.1 ms\n'
        self.assertEqual(rps.symbolize(s, starts, names), s)


if __name__ == '__main__':
    unittest.main()
