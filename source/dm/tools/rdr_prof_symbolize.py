#!/usr/bin/env python3
"""SEASONS RDR [engine]: names the host functions in DM_RDR_PROF's [rdr-prof] lines (dm/gfx/vk_android/vka_prof.c).

The APK's libnxhost.so is stripped, so the profiler prints host functions as libnxhost+0x<offset>. This tool replaces each such
offset with function+0x<delta>, from a symbol map of the unstripped library of the same build (`llvm-nm -n --defined-only`
output, kept beside the APK as libnxhost.syms), or from the unstripped library itself (--lib: llvm-nm is run on it).

  python3 dm/tools/rdr_prof_symbolize.py --map libnxhost.syms logcat.txt > named.txt
  python3 dm/tools/rdr_prof_symbolize.py --lib path/to/unstripped/libnxhost.so < logcat.txt
"""
import argparse
import bisect
import os
import re
import shutil
import subprocess
import sys

OFF = re.compile(r'libnxhost\+0x([0-9a-fA-F]+)')
FUNC_TYPES = set('tTwWiI')


def parse_map(lines):
    """(sorted starts, names) from `llvm-nm -n` lines: '<hex> <type> <name>'; code symbols only."""
    syms = {}
    for line in lines:
        parts = line.split(None, 2)
        if len(parts) != 3 or parts[1] not in FUNC_TYPES:
            continue
        try:
            a = int(parts[0], 16)
        except ValueError:
            continue
        name = parts[2].strip()
        if a and (a not in syms or name < syms[a]):   # one name per address, the same every run
            syms[a] = name
    starts = sorted(syms)
    return starts, [syms[a] for a in starts]


def find_nm():
    for c in [os.environ.get('LLVM_NM'), shutil.which('llvm-nm'), shutil.which('nm')]:
        if c:
            return c
    ndk = os.path.expanduser('~/android-sdk/ndk')
    if os.path.isdir(ndk):
        for v in sorted(os.listdir(ndk), reverse=True):
            for host in ('linux-x86_64', 'darwin-x86_64'):
                p = os.path.join(ndk, v, 'toolchains/llvm/prebuilt', host, 'bin/llvm-nm')
                if os.path.exists(p):
                    return p
    sys.exit('no llvm-nm found: set LLVM_NM or pass --map')


def symbolize(text, starts, names):
    def one(m):
        off = int(m.group(1), 16)
        i = bisect.bisect_right(starts, off) - 1
        if i < 0:
            return m.group(0)
        return '%s+%#x' % (names[i], off - starts[i])
    return OFF.sub(one, text)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument('--map', help='llvm-nm -n output of the unstripped libnxhost.so (libnxhost.syms)')
    g.add_argument('--lib', help='the unstripped libnxhost.so of the same build')
    ap.add_argument('log', nargs='?', help='log file (default: standard input)')
    a = ap.parse_args(argv)
    if a.map:
        with open(a.map, encoding='utf-8', errors='replace') as f:
            starts, names = parse_map(f)
    else:
        out = subprocess.run([find_nm(), '-n', '--defined-only', a.lib], check=True, capture_output=True, text=True).stdout
        starts, names = parse_map(out.splitlines())
    src = open(a.log, encoding='utf-8', errors='replace') if a.log else sys.stdin
    with src:
        for line in src:
            sys.stdout.write(symbolize(line, starts, names))
    return 0


if __name__ == '__main__':
    sys.exit(main())
