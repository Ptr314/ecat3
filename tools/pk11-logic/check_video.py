#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Independent PK-11/16 video walk, manual vectors and pin comparisons.

import argparse
import json
from pathlib import Path
from struct import pack_into, unpack_from
from zlib import crc32

from logic import LogicError
from video_reference import Beam, Control, Sequencer, raster, length_edge

# T=0 is Y211. The first complete field runs from Y511 through the next Y211.
FIELD = 12*1024
HEIGHT = 301
MASK = 0x3fffff


def equal(actual, expected, signal, t=0, mode=None, address=None):
    if actual != expected:
        line, x = divmod(t, 1024)
        raise LogicError("T=%d Y=%d x=%d p=%d mode=%s PA=%s %s expected=%s actual=%s" %
                         (t, 511-((line+300) % 312), x, x % 16, mode,
                          "-" if address is None else hex(address), signal, expected, actual))


def put(ram, where, address, flags=0):
    pack_into("<I", ram, where, (address >> 2) | (flags << 16))


def fixture():
    ram = bytearray(1 << 22)
    put(ram, 4, 0x1000)
    put(ram, 8, 0x2000)
    for i in range(2, HEIGHT+2):
        put(ram, 0x2000+4*i, 0x3000)
    put(ram, 0x3000, 0x4000, 0x1b40)
    ram[0x4000:0x4004] = bytes.fromhex("e4 e4 e4 e4")
    ram[0x104c:0x1050] = bytes.fromhex("00 1c e0 03")
    ram[0x114c:0x1150] = bytes.fromhex("00 18 e0 07")
    return ram


# §6.1 and §6.2, without clocks, PLMs, VRF, or knowledge of the sequencer.
def pointer(ram, pa):
    return (unpack_from("<I", ram, pa & MASK)[0] << 2) & MASK


def walk(ram, line, skip=2):
    tas = pointer(ram, 8)
    row = (tas + 4*(line+skip)) & MASK
    table = pointer(ram, row)
    start = 0
    while start < 832:
        h = unpack_from("<H", ram, table+2)[0]
        end = start + 32*(32-((h >> 10) & 31))
        yield row, table, pointer(ram, table), h, start, min(end, 832)
        start = end
        table = (table+4) & MASK


def index(ram, base, h, x):
    pb, vn, pn, vd = h >> 15, (h >> 6) & 3, (h >> 4) & 3, (h >> 8) & 3
    bpp = (1, 2, 4, 8 if pb else 4)[vn]
    byte = ram[(base + x*(2, 2, 4, 8)[vd]//32 + (2 if vd == 0 else 0)) & MASK]
    if vn == 0 and vd == 3:
        # Off-spec probe: VN0=0 shifts by one, two loads per four T.
        shift = (0, 1, 4, 5)[x % 4]
    else:
        shift = (x // (4*bpp//(2, 2, 4, 8)[vd]) * bpp) % 8
    code = (byte >> shift) & ((1 << bpp)-1)
    if bpp == 8:
        return 512 + 256*(pn % 2) + code
    return 256*pb + 64*vn + 16*pn + (14, 12, 0, 0)[vn] + code


def color(ram, i):
    a = pointer(ram, 4) + i//256*512 + i % 256
    return (ram[a & MASK] << 8) | ram[(a+256) & MASK]


def rgba(word):
    h, l = divmod(word, 256)
    r = (h & 28) | ((l >> 3) & 3)
    g = ((h >> 5) << 3) | (l >> 5)
    b = ((h & 3) << 3) | (l & 7)
    return bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2), 255))


def counters():
    slots = raster()
    equal(len(slots), 19968, "frame")
    for i, s in enumerate(slots):
        t = i*16
        equal(s.blank, int(s.y <= 210 or s.x >= 832), "/DAC_EN", t)
        equal(s.vsync, int(s.y <= 210), "VSYNC", t)
        low = (848 <= s.x < 928 or (207 <= s.y <= 209 and s.x < 768)
               or (208 <= s.y <= 210 and s.x >= 928))
        equal(s.csyn, int(not low), "CSYN", t)
    # Settling Y first removes just the 52 active slots before VSYNC.
    late = raster(settle_y_first=True)
    equal([(s.y, s.x) for s, other in zip(slots, late) if s != other],
          [(211, x) for x in range(0, 832, 16)], "D56.12 propagation order")
    print("312 x 1024T, DAC [0,832) Y511..211, blank Y210..200, VSYNC Y210..200")
    print("CSYN low [848,928); Y210 [848,1024); Y209/208 [0,768)+[848,1024); "
          "Y207 [0,768)+[848,928)")


def registers():
    q = Sequencer()
    q.r = 0xaffff
    q.mpc = 0x13579
    push = Control(1, 1, 0, 1, 0, 1, 1)
    equal(q.clock(1, push, 0x4321, 0), 0xaffff, "old R")
    equal(q.state(), (0xa4321, 0xb0000, 1, (0, 0, 0, 0), 0x13579), "LL/push")
    pop = Control(2, 1, 0, 0, 1, 0, 1)
    q.clock(0, pop, 0, 0)
    equal(q.stack[1], 0x13579, "deferred stack")
    q.clock(1, pop, 0xfff2, 0)
    equal((q.mpc, q.sp, q.r), (0x13579, 0, 0x24321), "HL/pop")
    q.clock(0, pop, 0, 0)
    q.clock(1, pop, 0, 0)
    equal(q.sp, 3, "SP wrap")
    q.clock(0, pop, 0, 0)
    q.clock(1, Control(3, 1, 1, 1, 1, 1, 1), 0, 0xfffff)
    equal(q.mpc, 0, "CI wrap")
    for n in range(32):
        for m in range(32):
            equal(length_edge(n, 1, 1, 0, m), (m, int(n != 0)), "D68 load")
        equal(length_edge(n, 0, 0, 1, 0), ((n+1) % 32, 1), "D68 count")
        equal(length_edge(n, 0, 1, 1, 0), (n, 0), "D68 hold")
    print("R/MPC/stack/CI, 1024 loads and 64 count/hold vectors")


def check_palette(b, samples):
    # Initial D49-only pass on Y210. It is overwritten on Y203/202.
    for t, s in enumerate(samples):
        write = 202 <= s.y <= 210 and s.x % 4 == 1
        equal(s.c.oe, int(not (202 <= s.y <= 210 and s.x % 4 < 2)), "/VRF2CLUT_OE", t)
        equal((s.cwr1, s.cwr0), (int(not (write and s.y % 2)), int(not write)), "/CWR1,0", t)
        if write and s.y <= 209:
            a = pointer(b.ram, 4) + (209-s.y)*256 + s.x//4
            i = (209-s.y)//2*256 + s.x//4
            equal((s.ca, s.vd), (i ^ 0x30f, b.ram[a]), "CA/VD", t, s.mode, a)
    for i in range(1024):
        ca = i ^ 0x30f
        equal((b.high[ca] << 8) | b.low[ca], color(b.ram, i), "CLUT[%d]" % i)
    reads = [(t, a) for t, a in b.fetches if 2027 <= t < 2043+512*16]
    equal(reads[0], (2027, 4), "TAP root")
    equal(len(reads), 513, "palette reads")
    for j, (t, a) in enumerate(reads[1:]):
        equal((t, a), (2043+j*16, pointer(b.ram, 4)+4*j), "TAP", t, address=a)


def check_line(b, line, samples, fetches):
    # Compare p11 pair addresses. The last half-stripe and speculative
    # fetch are tested separately: the bounded walk stops at the line end.
    t = FIELD+1024*line
    for row, table, base, h, start, end in walk(b.ram, line, 0):
        if start == 0:
            equal(fetches[t-37], row, "TAS", t-37, h, row)
        equal(fetches[t+start-21], table, "TAO", t+start-21, h, table)
        vd = (h >> 8) & 3
        last = end if end == 832 and start+32*(32-((h >> 10) & 31)) > end else end-16
        for x in range(start, last, 16):
            phase = (start//32 + (vd == 0)) % 2 if vd < 2 else 0
            offset = ((x-start)*(2, 2, 4, 8)[vd]//32 + 2*phase) & ~3
            a = (base+offset) & MASK
            equal(fetches[t+x-5], a, "video", t+x-5, h, table)
        s = samples[start]
        equal(s.mode, ((h >> 4) & 63) | ((h >> 9) & 64), "D15", t+start, h, table)
        equal(s.count, (1+(h >> 10)) & 31, "D68", t+start, h, table)


def frame(trace, output):
    ram = fixture()
    b = Beam(ram, trace)
    pre = b.advance(FIELD)
    check_palette(b, pre)
    equal([(t, a) for t, a in b.fetches if t >= FIELD-53],
          [(12235, 8), (12251, 0x2000), (12267, 0), (12283, 0)], "startup")
    for i, n in ((1, [236]), (11, [204, 220, 236])):
        pulses = [(s.x, s.c.ll, s.c.hl) for s in pre[i*1024:(i+1)*1024]
                  if not s.c.ll or not s.c.hl]
        period = [(x+j, int(j >= 2), int(j < 2)) for x in n for j in range(4)]
        if i == 11:
            period += [(254, 0, 1), (255, 0, 1)]
        equal(pulses, [(k+x, l, h) for k in range(0, 1024, 256) for x, l, h in period],
              "startup VPTR", i*1024)
    expected = [0, 0x1c18, 0xe0e0, 0x0307]
    equal([rgba(c).hex() for c in expected],
          ["000000ff", "ff0000ff", "00ff00ff", "0000ffff"], "RGB")
    raw, logical = bytearray(), bytearray()
    for line in range(HEIGHT):
        t = b.t
        samples = b.advance(1024)
        fetches = dict(b.fetches[-64:])
        check_line(b, line, samples, fetches)
        for s in samples:
            equal(s.wr, int(not (s.x % 16 in (13, 15) and not 848 <= s.x < 928)),
                  "/VRF_WR delta", t+s.x)
            if 976 <= s.x < 1008:
                equal((s.c.ll, s.c.hl),
                      (int(s.x % 16 not in (12, 13)), int(s.x % 16 < 14)), "VPTR", t+s.x)
        _, _, base, h, _, _ = next(walk(ram, line))
        for x in range(832):
            word = color(ram, index(ram, base, h, x))
            equal(word, expected[x % 4] if x < 16 else 0, "§6.4", t+x)
            logical.extend(rgba(word))
            s = samples[x]
            equal(s.color, expected[(x+2) % 4] if line >= 2 and x < 14 else 0,
                  "pin color", t+x, s.mode, fetches[t-37])
            raw.extend(rgba(s.color))
        if line >= 2:
            equal((fetches[t+795], fetches[t+811], fetches[t+827]),
                  (0x40c8, 0x3004, 0), "26 stripes, final read", t+811)
    if output:
        output.with_suffix(".pins.rgba").write_bytes(raw)
        output.with_suffix(".walk.rgba").write_bytes(logical)
    print("TAP 4 @Y210:1003; 512 pairs Y210:1019..Y202:1003; CWR0 Y210..202 "
          "x=4i+1, CWR1 Y209/207/205/203")
    print("TAS 8 @Y200:971; TAS[0]/TAO/data x=987/1003/1019; LL/HL 988/990, "
          "1004/1006, extra 972/974 on Y200")
    print("§6.4 832x301 RGBA CRC32 walk=%08x pins=%08x; 0000 1c18 e0e0 0307" %
          (crc32(logical), crc32(raw)))


def patterns():
    ram = fixture()
    for i in range(2048):
        ram[0x1000+i] = (i*73 + i//256*37 + 19) & 255
    # All first three rows and the proposed last rows are distinguishable.
    for line in range(HEIGHT+2):
        table = 0x3000+4*line
        put(ram, 0x2000+4*line, table)
        a = 0x10000+256*line
        mode = line % 128
        put(ram, table, a, ((mode & 63) << 4) | ((mode & 64) << 9))
        for j in range(256):
            ram[a+j] = (j*113 + line*17 + 53) & 255
    return ram


def modes():
    ram = patterns()
    b = Beam(ram, direct=0xabcde)
    check_palette(b, b.advance(FIELD))
    for line in range(HEIGHT):
        t = b.t
        samples = b.advance(1024)
        fetches = dict(b.fetches[-64:])
        check_line(b, line, samples, fetches)
        row, table, base, h, _, _ = next(walk(ram, line, 0))
        equal((row, table, base), (0x2000+line*4, 0x3000+line*4, 0x10000+line*256),
              "distinct rows", t-37)
        # Independent comparison at all stable data positions. The shifter
        # loads at x=...14.5; compare the resulting CA with walk position x+2.
        # Only VD=0 on an even stripe can sample a stale first nibble.
        for x in range(14 if not h & 0x300 else 0, 830):
            s = samples[x]
            u = x+2
            # D21.15 has two PB=1,VN=2 products without VD1. With
            # VD=0 and 1 they select H after 4T and 2T of L respectively.
            if (h & 0x80c0) == 0x8080 and (h & 0x300) < 0x200:
                if u % 16 >= (2 if h & 0x100 else 4):
                    u |= 8
            i = index(ram, base, h, u)
            equal(s.ca ^ 0x30f, i, "CA ^ 30f", t+x, s.mode, base)
            equal(s.color, color(ram, i), "Hc:Lc", t+x, s.mode, base)
        alternative = next(walk(ram, line))
        equal(alternative[:3], (row+8, table+8, base+512), "walk +2", t-37)
        if line in (0, 1, 2, 299, 300):
            print("line %d: CAS %06x -> %06x -> %06x; §6.1 +2 %06x -> %06x -> %06x" %
                  ((line, row, table, base) + alternative[:3]))
    print("301 rows; 128 modes including 8 prohibited VM1/VD3 probes; 1024 CLUT pairs")


def joins():
    ram = patterns()
    rows = [
        [(2, 0x340), (32, 0x8000)],
        [(2, 0x350), (3, 0x360), (21, 0x370)],
        [(1, 0x340)]*26,
        [(32, 0x080)],
        [(1, 0x350), (32, 0x080)],
        [(2, 0x350), (32, 0x080)],
        [(32, 0x340)],
    ]
    for i, descriptors in enumerate(rows):
        table = 0x3000+128*i
        put(ram, 0x2000+4*i, table)
        for j, (n, flags) in enumerate(descriptors):
            put(ram, table+4*j, 0x10000+j*256, flags | ((32-n) << 10))
        put(ram, table+4*len(descriptors), 0x20000, 0x380)  # sentinel beyond the walk
    put(ram, 0x2000+4*6, 0x3ffffc)
    put(ram, 0x3ffffc, 0x3ffffc, 0x340)
    b = Beam(ram)
    prev = b.advance(FIELD)[-1024:]
    for line in range(len(rows)):
        t = b.t
        a = b.advance(1024)
        f = dict(b.fetches[-64:])
        check_line(b, line, a, f)
        if line == 0:
            # PB changes at 56. NET00109 gates CA4..7 only.
            equal([s.ca ^ 0x30f for s in a[47:63]], [64]*9 + [256]*7, "7B40/8000", t+47)
            equal([s.mode for s in a[55:57]], [0x34, 0x40], "D15", t+56)
        if line == 1:
            for x, old, new in ((64, 80, 96), (160, 96, 112)):
                border = a[x-17:x-1]
                equal([s.ca ^ 0x30f for s in border], [old]*9+[0]*2+[new]*5, "9/2/5", t+x-17)
                equal(len(set(s.color for s in border)), 3, "border colors", t+x-17)
                equal([s.gate for s in a[x-18:x]], [1]+[0]*16+[1], "D68.13", t+x-18)
        if line == 2:
            for j in range(26):
                equal(f[t+j*32-5], 0x10000+256*j, "one stripe", t+j*32-5)
            equal((f[t+811], f[t+827]), (0x3168, 0x20000), "27th read", t+811)
        if line in (3, 4, 5):
            x = (0, 32, 64)[line-3]
            base = 0x10000 if not x else 0x10100
            seq = (prev+a)[1024+x-2:1024+x+31]
            # VD=0, even stripe: D34 samples the old high word at p14.5,
            # before D31/D32 are written at p15. Odd stripe uses fresh low.
            offset = 0 if x == 32 else 2
            equal(seq[0].vd, 0x46 if x == 32 else 0x80, "VD0 before WR", t+x-2)
            equal([seq[k].vd for k in (1, 16, 32)], list(ram[base+offset:base+offset+3]),
                  "VD0 byte phase", t+x-1)
            equal(seq[2].ca ^ 0x30f, 0x86 if x == 32 else 0x80, "VD0 first L", t+x)
            equal(seq[8].ca ^ 0x30f, 0x80 | (ram[base+offset] >> 4), "VD0 first H", t+x+6)
        if line == 6:
            equal([f[t+k] for k in (-21, -5, 11, 27, 811, 827)],
                  [MASK-3, MASK-3, 0, 4, 200, 204], "20-bit wrap", t-21)
        prev = a
    print("1/2/26/32 stripes, 26 descriptors, 3ffffc -> 0; VD0 even/odd; "
          "9/2/5 at [47,63), [143,159); PB=1 middle index 256")


def edges():
    ram = fixture()
    put(ram, 0x2000, 0x3000)
    put(ram, 0x2004, 0x3000)
    ram[0x4002:0x4004] = bytes.fromhex("bc 9a")
    whole, split = [], []
    a, b = Beam(ram, whole.append), Beam(ram, split.append)
    end = FIELD+64
    ref = a.advance(end)
    for t in (1, 10, 11, 12, 13, 14, 15, 16, 2028, 2044, 12236, 12252, 12268, 12269,
              12270, 12271, 12272, 12273, 12283, 12284, 12286, 12287, 12288, end):
        start = b.t
        for j, sample in enumerate(b.advance(t-start), start):
            equal(sample, ref[j], "split sample", j, sample.mode)
    equal(len(whole), len(split), "CAS count")
    for i, e in enumerate(whole):
        equal(split[i], e, "CAS edge", e["t"], e["mode"], e["pa"])
    slot = [e for e in whole if FIELD-16 <= e["t"] < FIELD]
    equal([(e["phase"], e["sub_t"][0], e["kind"]) for e in slot],
          [(5, 0, "CAS-"), (7, 0, "CAS+"), (11, 0, "CAS-"), (13, 0, "CAS+"),
           (14, 1, "CAS-"), (15, 0, "CAS+")], "CAS", FIELD-16)
    low, high = slot[3]["data"], slot[5]["data"]
    equal((low["after"][0], high["after"][0]), (0x1000, 0x9abc), "incomplete LL", FIELD-3)
    equal((ref[FIELD-2].count, ref[FIELD-1].count), (6, 7), "LL without HL", FIELD-1)
    # Remove only the /CAS-X0 overlap. D40..44 continue to see the same strobes.
    clean = Beam(ram, overlap=False)
    stable = clean.advance(end)
    equal(sum(not s.wr for s in stable), 0, "settled /VRF_WR")
    equal(clean.fetches, a.fetches, "VRF timing independence")
    equal((ref[FIELD].color, stable[FIELD].color), (0xe0e0, 0), "overlap", FIELD)
    print("split including push and half pointer: %d CAS edges; settled-only VRF writes=0" %
          len(whole))


def capture():
    # §6.4: distinguish two reads of the same byte by consecutive rows.
    results = []
    for delta in (-1, 1):
        ram = fixture()
        b = Beam(ram)
        t = FIELD+2*1024
        b.advance(t-5+delta)
        ram[0x4000] = 0
        view = b.advance(t+1040-b.t)
        first = [s.shift & 3 for s in view if (s.y == 510 and s.x >= 1022)
                 or (s.y == 509 and s.x < 2)]
        equal(first, [0, 0, 0, 0] if delta < 0 else [0, 1, 2, 3], "D34 code", t-2)
        results.append([s.color for s in view if s.x < 16])
    equal(results[0][:4], [0, 0, 0, 0x1c18], "early E4", t)
    equal(results[1][:4], [0xe0e0, 0x0307, 0, 0x1c18], "late E4", t)
    equal(results[0][4:], results[1][4:], "following bytes/line", t+4)
    equal(results[1][16:20], results[0][:4], "next acquisition", t+1024)
    print("byte 4000 change either side of T=%d; next row agrees" % (t-5))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--trace", type=Path, help="§6.4 CAS events in JSONL")
    parser.add_argument("--full", action="store_true", help="include all edges in --trace")
    parser.add_argument("--frame", type=Path, help="prefix for two raw 832x301 RGBA files")
    args = parser.parse_args()
    counters()
    registers()
    if args.trace:
        with args.trace.open("w", encoding="utf-8") as out:
            def record(e):
                t = e["t"]
                if args.full or 2016 <= t < 2064 or 12224 <= t < 12288 or 14288 <= t < 14352:
                    out.write(json.dumps(e, separators=(",", ":"))+"\n")
            frame(record, args.frame)
    else:
        frame(None, args.frame)
    modes()
    joins()
    edges()
    capture()
    print("7/7 video checks passed (digital model)")


if __name__ == "__main__":
    main()
