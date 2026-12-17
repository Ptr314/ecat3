#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Compare the PK-11/16 display with the S09 pin model.

import argparse
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory
from zlib import crc32

from PIL import Image

import beam_reference
from check_video import Beam, FIELD, equal, fixture, patterns, put, rgba
from video_reference import dac_line


ROOT = Path(__file__).resolve().parents[2]
HEADER = """# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Temporary PK-11 video comparison.
"""


def stress():
    ram = patterns()
    # Leave all 128 modes and the last row distinct. A nonzero sentinel
    # after 26 stripes distinguishes the extra fetch from a clipped walk.
    rows = [[(2, 0x340), (32, 0x8000)], [(2, 0x350), (3, 0x360), (21, 0x370)],
            [(1, 0x340)]*26, [(1, 0x350), (32, 0x080)], [(2, 0x350), (32, 0x080)]]
    for i, row in enumerate(rows):
        table = 0x5000 + 128*i
        put(ram, 0x2000+4*(128+i), table)
        for j, (n, flags) in enumerate(row):
            put(ram, table+4*j, 0x10000+256*j, flags | ((32-n) << 10))
        put(ram, table+4*len(row), 0x20000, 0x380)
    put(ram, 0x2000+4*133, 0x3ffffc)
    put(ram, 0x3ffffc, 0x3ffffc, 0x340)
    for i in range(34):
        a = 0x10000+256*(134+i)
        put(ram, 0x3000+4*(134+i), a, 0x200)
        if i < 32:
            ram[a:a+208] = (1 << i).to_bytes(4, 'little')*52
        else:
            ram[a:a+208] = bytes([0x55 if i == 32 else 0xaa])*208
    return ram


def edges():
    ram = stress()
    # Encode the 10-bit logical index injectively as H:L so that a wrong
    # bank, border or adjacent nibble cannot have the same visible color.
    for i in range(1024):
        a = 0x1000 + (i // 256)*512 + i % 256
        ram[a], ram[a+256] = i & 255, i >> 8
    seed = 0x11be0001
    for j in range(26):
        for i in range(256):
            seed = (1664525*seed + 1013904223) & 0xffffffff
            ram[0x10000 + 256*j + i] = seed >> 24
    # Full-width VD=0 and a final row with 26 one-stripe descriptors.
    put(ram, 0x3000+4*298, 0x10000, 0x080)
    put(ram, 0x2000+4*299, 0x5100)
    return ram


def test(exe, memory):
    ram = memory()
    with TemporaryDirectory(dir=ROOT) as folder:
        d = Path(folder)
        (d/'ram.bin').write_bytes(ram)
        (d/'test.ext').write_text(HEADER.replace('# ', '// ') +
                                  '@extends ../../tests/files/pk11-start.ext\n'
                                  '@version Compare video\nram:size = _4096k\n', encoding='utf8')
        script = d/'compare.ecat'
        script.write_text(HEADER + f"""MACHINE "../{d.name}/test.ext"
COMMAND cpu.pause()
COMMAND ram.load("ram.bin")
COMMAND rom.set16(0,001000,000600)
COMMAND rom.set16(001000,000777)
COMMAND power.set(0,1)
COMMAND power.set(0,0)
COMMAND display.trace(_18463)
COMMAND cpu.go()
WAITFOR display.frame == 1, _100
COMMAND cpu.pause()
LOGDEFS _16,_16
LOG display.frame
LOG display.trace
LOG display.line_crc(0,_299)
LOG display.frame_crc
SCREEN "visible.png"
EXIT
""", encoding='utf8')
        r = subprocess.run([exe, '--speed', 'max', '--no-sound', '--script', script],
                           cwd=ROOT/'deploy', capture_output=True, timeout=30)
        if r.returncode or r.stderr:
            raise RuntimeError((r.returncode, r.stderr))
        log = next(d.glob('compare-*.log')).read_text(encoding='utf-8-sig')
        values = {field: [int(v, 16) for v in re.findall(r'\$([0-9A-Fa-f]+)', data)]
                  for field, data in re.findall(r'\[display\.(\w+)\] (.*)', log)}
        equal(values['frame'], [1], 'WAITFOR')
        with Image.open(d/'visible.png') as im:
            equal(im.size, (832, 300), 'surface')
            raw = im.convert('RGBA').tobytes()

    beam = Beam(ram, dac=True)
    tail = beam.advance(FIELD)[-2:]
    rows = []
    for line in range(300):
        start = beam.t
        samples = beam.advance(1024)
        pixels = list(dac_line(beam, tail, samples))
        tail = samples[-2:]
        row = b''.join(rgba(color) for _, color in pixels)
        rows.append(row)
        actual = raw[line*3328:(line+1)*3328]
        if actual != row:
            x = next(i//4 for i, (a, b) in enumerate(zip(actual, row)) if a != b)
            pa = next(a for t, a in reversed(beam.fetches) if t <= start+x)
            equal(actual[x*4:x*4+4].hex(), row[x*4:x*4+4].hex(),
                  'RGBA index=%d' % pixels[x][0], start+x, samples[x].mode, pa)
        equal(values['line_crc'][line], crc32(row), 'line CRC32', start)
    equal(values['frame_crc'], [crc32(b''.join(rows))], 'frame CRC32')
    trace = values['trace']
    equal(len(trace), len(beam.fetches)*6, 'DMA trace size')
    for i, (t, pa) in enumerate(beam.fetches):
        lo, hi, address, data, mode, count = trace[6*i:6*i+6]
        equal((lo + (hi << 32), address, data), (t, pa, int.from_bytes(ram[pa:pa+4], 'little')),
              'DMA T, PA, page (D68=%d)' % count, t, mode, pa)
    print('%s: %d pairs, 300 lines, %d RGBA bytes, CRC32 %08x' %
          (memory.__name__, len(beam.fetches), len(raw), crc32(raw)))


def timed(exe):
    # The script uses just three populated rows of beam_reference.memory().
    ram = bytearray(65536)
    src = beam_reference.memory()
    for a, n in [(4, 8), (0x104c, 4), (0x114c, 4), (0x2000, 8),
                 (0x24ac, 4), (0x3000, 4), (0x4000, 8)]:
        ram[a:a+n] = src[a:a+n]
    frames, _, fetches = beam_reference.run([(12310, 0x4004, 0x5555)], ram=ram)
    script = (ROOT/'tests/scripts/timing-pk11-beam.ecat').read_text(encoding='utf8')
    script = script.replace('../results/timing-pk11-beam.png', 'visible.png')
    before = None
    for command in ('cpu.tstep(1)', 'cpu.until(001030)'):
        with TemporaryDirectory(dir=ROOT) as folder:
            path = Path(folder)/'beam.ecat'
            path.write_text(script.replace('cpu.tstep(1)', command), encoding='utf8')
            r = subprocess.run([exe, '--speed', 'max', '--no-sound', '--script', path],
                               cwd=ROOT/'deploy', capture_output=True, timeout=60)
            if r.returncode or r.stderr:
                raise RuntimeError((r.returncode, r.stderr))
            log = next(path.parent.glob('beam-*.log')).read_text(encoding='utf-8-sig')
            with Image.open(path.parent/'visible.png') as im:
                equal(im.size, (832, 300), 'timed surface')
                pixels = im.convert('RGBA').tobytes()
        if before is not None:
            equal(log, before, 'step vs breakpoint')
        before = log
        if pixels != frames[0]:
            i = next(i for i, (a, b) in enumerate(zip(pixels, frames[0])) if a != b)
            equal(pixels[i], frames[0][i], 'SCREEN', FIELD+i//3328*1024+i//4%832)

        def values(name):
            return [list(map(int, row.split())) for row in
                    re.findall(r'\[' + re.escape(name) + r'\] (.*)', log)]

        times = [v[0] for v in values('display.time')]
        equal(times, [2*v[0] for v in values('cpu.bus_clocks')], 'CPU/beam')
        equal(times[2], times[3], 'pause')
        equal(times[-1]-times[3], 195000*1024, '625 frames')
        queued, entered, idle = values('cpu.bus_accesses')
        equal(queued, [513, 2], 'before WAIT', times[1])
        equal(entered, [queued[0]+1, queued[1]], 'WAIT A+2', times[2])
        equal(idle, entered, 'WAIT idle', times[-1])
        equal(values('display.frame_crc'), [[crc32(p)] for p in frames], 'visible CRC')
        for name, factor in [('display.dma', 1), ('display.cas', 2)]:
            a, b = values(name)
            equal(b[0]-a[0], 625*18463*factor, name)
        t1, t2 = [t for t, pa in fetches.items() if pa == 0x4004][:2]
        equal(values('display.trace'), [[t1, 0, 0x4004, 0xe4e4e4e4, 52, 7,
                                         t2, 0, 0x4004, 0xe4e45555, 52, 7]], 'MOV DMA')
        print('%s: T=%d/%d, CRC32 %08x -> %08x, 99840000 CLC' %
              (command, t1, t2, crc32(frames[0]), crc32(frames[1])))


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, required=True)
    args = parser.parse_args()
    for case in (fixture, stress, edges):
        test(args.exe.resolve(), case)
    timed(args.exe.resolve())
