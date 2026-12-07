#!/usr/bin/env python3
"""PGO, step 2 of 3 (see port/switch/CMakeLists.txt, RESOT_PGO).

Turns the stream(s) the instrumented NRO wrote (sdmc:/switch/rePOP/pgo/rePOP_pgo_<N>.stream, pgo_switch.c) into
.gcda files in the profile folder (gcov-tool merge-stream, which adds sessions together), then fills in their object
summary: __gcov_info_to_gcda writes it as zero (runs = 0, sum_max = 0), and -fprofile-use derives its hot and
never-executed thresholds from it, so with zeros every block would count as hot. Method and summary format from the
Renut 360 ports (renut_nx_ultimate_base tools/pgo_merge.py and tools/pgo_summary.py, from sa2-nx).

  python3 port/switch/tools/pgo_merge.py <stream> [<stream> ...] [--out <profile folder>]

The streams name the .gcda files with the profile folder the instrumented build was configured with (RESOT_PGO_DIR):
merge on this Mac. merge-stream ADDS to .gcda files already there, so this stops when the folder already has some
(move them aside first). All streams must come from the SAME instrumented build.
"""
import os
import struct
import subprocess
import sys

TOOL = '/opt/devkitpro/devkitA64/bin/aarch64-none-elf-gcov-tool'
TAG_SUMMARY = 0xA1000000
TAG_ARCS = 0x01A10000
MAGIC = 0x67636461  # 'gcda'


def records(data):
    if len(data) < 16 or struct.unpack_from('<I', data, 0)[0] != MAGIC:
        raise ValueError('not a little-endian gcda file')
    pos = 16
    while pos + 8 <= len(data):
        tag, length = struct.unpack_from('<Ii', data, pos)
        if length < 0:  # counters that are all zero: their count, negated, and no data
            yield tag, pos + 8, 0
            pos += 8
            continue
        yield tag, pos + 8, length
        pos += 8 + length


def fill_summary(folder, sessions):
    files = [os.path.join(d, f) for d, _, fs in os.walk(folder) for f in fs if f.endswith('.gcda')]
    top = 0
    for path in files:
        data = open(path, 'rb').read()
        for tag, start, length in records(data):
            if tag == TAG_ARCS:
                for i in range(length // 8):
                    top = max(top, struct.unpack_from('<Q', data, start + 8 * i)[0])
    sum_max = min(top, 0xFFFFFFFF)
    patched = 0
    for path in files:
        data = bytearray(open(path, 'rb').read())
        for tag, start, length in records(data):
            if tag == TAG_SUMMARY and length >= 8:
                struct.pack_into('<II', data, start, sessions, sum_max)
                patched += 1
                break
        open(path, 'wb').write(data)
    print('summary: runs=%d sum_max=%d in %d of %d files' % (sessions, sum_max, patched, len(files)))


def main():
    args = sys.argv[1:]
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
    out = os.path.join(root, 'pgo')
    if '--out' in args:
        i = args.index('--out')
        out = os.path.abspath(args[i + 1])
        del args[i:i + 2]
    if not args:
        sys.exit(__doc__)
    os.makedirs(out, exist_ok=True)
    if any(f.endswith('.gcda') for _, _, fs in os.walk(out) for f in fs):
        sys.exit(out + ' already has .gcda files: move them aside first (merge-stream would add to them)')
    for path in args:
        print('merging %s (%.1f MB)' % (path, os.path.getsize(path) / 1048576.0), flush=True)
        if subprocess.run([TOOL, 'merge-stream', path]).returncode:
            sys.exit('gcov-tool merge-stream failed on ' + path)
    count = sum(1 for _, _, fs in os.walk(out) for f in fs if f.endswith('.gcda'))
    if not count:
        sys.exit('no .gcda file in %s after merging: the streams name another folder' % out)
    fill_summary(out, len(args))
    print('%d session(s) merged into %d file(s) in %s' % (len(args), count, out))


if __name__ == '__main__':
    main()
