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
from check_video import Beam, FIELD, HEIGHT, equal, fixture, patterns, put, rgba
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


def transitions():
    # Cyclic de Bruijn sequence of order two. Include PN in each mode.
    modes = []
    for a in range(128):
        modes.append(a)
        for b in range(a+1, 128):
            modes.extend((a, b))
    assert len(set(zip(modes, modes[1:] + modes[:1]))) == 128**2

    # A row has 26 one-stripe descriptors and 25 joins. Repeat its last
    # mode at the start of the next row so no pair straddles blanking.
    for start in range(0, len(modes), 300*25):
        ram = edges()
        for row in range(300):
            table = 0x4000 + 128*row
            put(ram, 0x2000 + 4*row, table)
            for j in range(26):
                mode = modes[(start + 25*row + j) % len(modes)]
                flags = ((mode & 63) << 4) | ((mode & 64) << 9)
                put(ram, table + 4*j, 0x10000 + 256*j, flags | (31 << 10))
            put(ram, table + 4*26, 0x10000, 0x340)
        yield ram


def modules(kib):
    # Fetch the last aligned pair of each 512 KiB window, then cross it.
    ram = patterns()[:kib*1024]
    for i in range(8):
        end = (i+1) << 19
        put(ram, 0x3000+4*(10+i), end-4, 0x340)
        if end <= len(ram):
            ram[end-4:end] = bytes([0x12+i, 0x34+i, 0x56+i, 0x78+i])
    return ram


def capture(exe, ram, precise):
    with TemporaryDirectory(dir=ROOT) as folder:
        d = Path(folder)
        (d/'ram.bin').write_bytes(ram)
        (d/'test.ext').write_text(HEADER.replace('# ', '// ') +
                                  '@extends ../../tests/files/pk11-start.ext\n'
                                  f'@version Compare video\nram:size = _{len(ram)//1024}k\n', encoding='utf8')
        script = d/'compare.ecat'
        script.write_text(HEADER + f"""MACHINE "../{d.name}/test.ext"
COMMAND display.precise({precise})
COMMAND cpu.pause()
COMMAND ram.load("ram.bin")
COMMAND rom.set16(0,001000,000600)
COMMAND rom.set16(001000,000777)
COMMAND power.set(0,1)
COMMAND power.set(0,0)
# Startup Y211 (59 pairs) plus one full field (18463 pairs).
COMMAND display.trace(_18522)
COMMAND cpu.go()
WAITFOR display.frame == 1, _100
COMMAND cpu.pause()
LOGDEFS _16,_16
LOG display.precise_active
LOG display.frame
LOG display.time
LOG display.dma
LOG display.cas
LOG display.trace
LOG display.line_crc(0,_300)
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
        equal(values.pop('precise_active'), [precise], 'display schedule')
        equal(values['frame'], [1], 'WAITFOR')
        with Image.open(d/'visible.png') as im:
            equal(im.size, (832, HEIGHT), 'surface')
            return values, im.convert('RGBA').tobytes()


def test(exe, name, ram):
    # Static RAM: both schedules must agree, including the end of the step.
    values, raw = capture(exe, ram, 0)
    exact, exact_raw = capture(exe, ram, 1)
    for key, data in values.items():
        equal(len(exact[key]), len(data), key + ' length')
        if exact[key] != data:
            i = next(i for i, v in enumerate(data) if exact[key][i] != v)
            equal(exact[key][i], data[i], f'{key}[{i}] precise vs step')
    if exact_raw != raw:
        i = next(i for i, v in enumerate(raw) if exact_raw[i] != v)
        equal(exact_raw[i], raw[i], 'RGBA precise vs step', FIELD+i//3328*1024+i//4%832)

    # The pin model takes the entire physical address space. M256 pairs
    # repeat four times within a bank. Unpopulated banks read as zero.
    if len(ram) <= 0x100000:
        ram = ram[:0x80000]*4 + ram[0x80000:]*4
    ram = ram.ljust(0x400000, b'\0')
    beam = Beam(ram, dac=True)
    tail = beam.advance(FIELD)[-2:]
    rows = []
    for line in range(HEIGHT):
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
    print('%s (step + precise): %d pairs, 301 lines, %d RGBA bytes, CRC32 %08x' %
          (name, len(beam.fetches), len(raw), crc32(raw)))
    return {pa for _, pa in beam.fetches}


def timed(exe, precise):
    # The script uses just three populated rows of beam_reference.memory().
    ram = bytearray(65536)
    src = beam_reference.memory()
    for a, n in [(4, 8), (0x104c, 4), (0x114c, 4), (0x2000, 8),
                 (0x24b0, 4), (0x3000, 4), (0x4000, 8)]:
        ram[a:a+n] = src[a:a+n]
    # MOV starts at 12270. In step mode its result is visible throughout
    # the instruction, including the fetch at T=12299. DOUT is at 12310.
    visible = 12310 if precise else 12270
    frames, _, fetches = beam_reference.run([(visible, 0x4004, 0x5555)], ram=ram)
    script = (ROOT/'tests/scripts/timing-pk11-beam.ecat').read_text(encoding='utf8')
    script = script.replace('display.precise(1)', f'display.precise({precise})')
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
                equal(im.size, (832, HEIGHT), 'timed surface')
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
        first = 0xe4e4e4e4 if precise else 0xe4e45555
        equal(values('display.trace'), [[t1, 0, 0x4004, first, 52, 7,
                                         t2, 0, 0x4004, 0xe4e45555, 52, 7]], 'MOV DMA')
        print('precise=%d %s: T=%d/%d, CRC32 %08x -> %08x, 99840000 CLC' %
              (precise, command, t1, t2, crc32(frames[0]), crc32(frames[1])))


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, required=True)
    args = parser.parse_args()
    exe = args.exe.resolve()
    for case in (fixture, stress, edges):
        test(exe, case.__name__, case())
    for n, ram in enumerate(transitions(), 1):
        test(exe, 'transitions-%d' % n, ram)
    for kib in (512, 1024, 2048, 4096):
        addresses = test(exe, f'modules-{kib}', modules(kib))
        for end in range(0x80000, 0x400001, 0x80000):
            equal(end-4 in addresses, True, 'last DMA pair', address=end-4)
            equal((end & 0x3fffff) in addresses, True, 'next DMA pair', address=end & 0x3fffff)
    for precise in (0, 1):
        timed(exe, precise)
