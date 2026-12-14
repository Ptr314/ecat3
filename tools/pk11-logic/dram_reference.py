#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: PK-11/16 DRAM and local RPLY bench, Appendix A pin equations.

import argparse
import json
from pathlib import Path
from check import CHIPS, VECTORS, address_network
from logic import Network, event, LogicError


class Dram:
    """Quarter-T scheduler. The drive order at a coincident boundary is explicit."""

    def __init__(self, bank=0, disabled=False, refresh=False, byte=False):
        signals = {"NET00059": 1, "NET00061": 1, "NET00064": int(not refresh),
                   "~RAM_SEL": 0, "MMPDIS": int(disabled), "~DIN": 1, "~DOUT": 1,
                   "VU1-Y3": bank, "VU1-Y2": 0, "VU1-Y1": 0, "VU1-Y0": 0,
                   "A01": 1, "Y0": 0, "~VRF2CLUT_OE": 1, "~Y4": 0,
                   "V8-13": 0, "PF_VN0": 0, "PF_VN1": 0, "PF_VD0": 0,
                   "PF_VD1": 0, "PF_PB": 0, "VSYNC": 0, "MMWM4B": 0, "MMWM2B": 1,
                   "~WTBT": int(not byte), "A00": int(byte)}
        signals.update({"AD%02d" % b: (0x8412 >> b) & 1 for b in range(16)})
        regs = {("V1", p): v for p, v in zip(VECTORS["v1_pins"], VECTORS["v1_phases"][15])}
        regs.update({("V2", p): 1 for p in range(14, 18)})
        regs.update({("V4", p): 0 for p in range(14, 18)})
        self.net = Network([CHIPS[k] for k in ("V1", "V2", "V6", "VA", "V4", "V5")],
                           signals, regs, pulls={"~RPLY": 1})
        self.rows = []

    def advance(self, end, changes, delay=0):
        # NET00059 falling clocks both chips through D54.19. R25 follows
        # after the counters have settled. delay=0 means same T, next delta.
        for q in range(len(self.rows), end * 4):
            t, sub = divmod(q, 4)
            if sub in (0, 2):
                self.net.drive(q, {"NET00059": sub // 2})
            if q in changes:
                self.net.drive(q, changes[q])
            if (sub - delay) % 2 == 0:
                self.net.drive(q, {"NET00061": ((q - delay) // 2) & 1})
            v = self.net.levels
            pins = self.net.pins(CHIPS["V1"])
            if [pins[p] for p in VECTORS["v1_pins"]] != VECTORS["v1_phases"][t % 16]:
                raise LogicError("D55 phase at T=%d" % t)
            we = sum(3 << b for b in range(0, 16, 2) if not v["~WE_%02d_%02d" % (b, b+1)])
            self.rows.append(tuple(v[k] for k in ("~RAS0", "~RAS1", "~RAS2", "~CAS",
                                                  "MA0", "~RPLY", "~RAM-RD", "NET00061",
                                                  "~RAS3")) + (we,))


RAS, BANK0, BANK1, CAS, MA0, RPLY, READ, R25, RAS3, WE = range(10)
BASE = 16  # run a whole slot before testing, including the previous page cycle
TARGET = Path(__file__).resolve().parents[2] / "src/headless/pk11_dram_vectors.h"


def check(ok, where):
    if not ok:
        raise LogicError(where)


def falling(rows, pin):
    return [q for q in range(1, len(rows)) if rows[q-1][pin] and not rows[q][pin]]


def transaction(d, start, write, delay=0, trace=None, din_phase=None):
    line = "~DOUT" if write else "~DIN"
    d.advance(start, {}, delay)
    changes = {4*start: {line: 0}}
    for t in range(start, start+32):
        d.advance(t+1, changes, delay)
        if not d.rows[-1][RPLY]:
            break
    else:
        raise LogicError("no RPLY for %s at T=%d" % (line, start))
    q = next(q for q in range(4*t, 4*t+4) if not d.rows[q][RPLY])
    # Sample on the strobe's own f1 edges. Release in 4/3 CLC.
    poll = start
    while 4*poll < q:
        poll += 4
    release = poll + (6 if write else 8)
    d.advance(release+1, {4*release: {line: 1}}, delay)
    for i in range(4*start, 4*(release+1)):
        row = d.rows[i]
        active = q <= i < 4*release
        check(row[RPLY] == int(not active) and row[READ] == int(write or not active),
              "%s hold T=%d/4 strobe=%d row=%s" % (line, i, start, row))
        if trace is not None and (i == 4*start or row != d.rows[i-1]):
            e = event(i//4, source="V1/V2/V6/VA/V5", kind=line, mode="USER",
                      va=0o40002, pa=2, responder="dram", sync=0, datio=True,
                      din=int(write or i >= 4*release), dout=int(not write or i >= 4*release),
                      wtbt=1, rply=row[RPLY], data=row)
            e["sub_t"] = [i % 4, 4]
            e["din_phase"] = din_phase
            trace.write(json.dumps(e) + "\n")
    check(d.rows[q][RAS:CAS+1] in ((0, 0, 1, 0), (0, 1, 0, 0)), "RAS/CAS at RPLY")
    return q, poll, release


def table(trace):
    vectors = []
    for p in range(16):
        start = BASE + p
        d = Dram()
        qr, pr, rr = transaction(d, start, False, trace=trace, din_phase=p)
        # One SYNC, DIN released, r2w=6 CLC (VM2 K_RMW), then DOUT.
        w = rr + 12
        qw, pw, rw = transaction(d, w, True, trace=trace, din_phase=p)
        other = Dram(bank=1, byte=True)
        single = transaction(other, start, True)
        check(single == (qr, pr, rr-2), "DATO vs DATI p=%d" % p)
        check(d.rows[qr][BANK0] == other.rows[qr][BANK1] == 0, "bank")
        # With Y1=Y2=0, D55.13 is low at row and column strobes,
        # then rises on p6. It is not the selected bank's RAS.
        check([d.rows[qr+i][RAS3] for i in (-12, -4, 0)] == [0, 0, 1]
              and d.rows[qr][R25] == 0, "RAS3/R25")
        check(d.rows[qr][WE] == 0 and d.rows[qw][WE] == 0xcc33 and
              other.rows[qr][WE] == 0xcc00, "selective WE p=%d" % p)
        check(falling(d.rows, RPLY) == [qr, qw], "two strobes")
        check(qr % 4 == qw % 4 == 0, "fractional RPLY")
        for q in (qr, qw):
            check(q-12 in falling(d.rows, RAS) and q-4 in falling(d.rows, CAS),
                  "RAS/CAS leading edges at q=%d" % q)
        vectors.append([t-start for t in (qr//4, pr, rr, w, qw//4, pw, rw)])
    check([v[0] for v in vectors] == [6,5,4,3,18,17,16,15,14,13,12,11,10,9,8,7], "§5.2 delta")
    check([v[1]//2 for v in vectors] == [4,4,2,2,10,10,8,8,8,8,6,6,6,6,4,4], "§5.2 poll")
    return vectors


def boundaries():
    # D55.12 is combinational. Even a strobe part-way into p3 can still
    # open RAS in zero propagation time. At p4 the gate is closed.
    for edge, ack in ((3, 6), (6, 22), (16, 22)):
        for offset in (-1, 0, 1):
            d = Dram()
            q = 4*(BASE+edge) + offset
            d.advance(BASE+ack+1, {q: {"~DIN": 0}})
            check(falling(d.rows, RPLY) == [4*(BASE+ack)], "edge q=%d" % q)
    # Same write on either side of the acceptance gate. Video latches a
    # page image at the first CAS, then reads both halves using D54.12.
    for strobe in (2, 4):
        d = Dram()
        transaction(d, BASE+strobe, True)
        d.advance(BASE+32, {})
        ram = [0x1234, 0]
        words = []
        for q in range(BASE*4, len(d.rows)):
            row, prev = d.rows[q], d.rows[q-1]
            if prev[RPLY] and not row[RPLY]:
                ram[row[MA0]] = 0x8412 & row[WE]
            if q % 64 >= 32 and prev[CAS] and not row[CAS] and not row[RAS]:
                if not row[MA0]:
                    page = ram.copy()
                words.append(page[row[MA0]])
        check(words == [0x1234, 0x8412 if strobe == 2 else 0, 0x1234, 0x8412],
              "one-slot shift, DOUT p=%d video=%s" % (strobe, words))


def video():
    # Normal line, NET00064 follows NET00062 through R24 outside VSYNC.
    changes = {4*848: {"NET00064": 0}, 4*928: {"NET00064": 1}}
    d = Dram()
    d.advance(1024, changes)
    split = Dram()
    for t in (3, 6, 15, 16, 847, 848, 849, 927, 928, 929, 1024):
        split.advance(t, changes)
    check(d.rows == split.rows, "split clock")
    cas, ras = falling(d.rows, CAS), falling(d.rows, RAS)
    for x in range(0, 1024, 16):
        q = 4*x
        check(q+40 in ras and d.rows[q+39][RAS] and d.rows[q+60][RAS], "video RAS")
        edges = [i-q for i in cas if q <= i < q+64]
        if 848 <= x < 928:
            check(edges == [20, 36] and d.rows[q+40][:4] == (0,0,0,0), "CBR x=%d" % x)
        else:
            check(edges == [20, 44, 58] and [d.rows[q+i][MA0] for i in edges[1:]] == [0,1],
                  "page CAS x=%d %s" % (x, edges))
        check(all(row[WE] == 0 and row[RPLY] == 1 for row in d.rows[q:q+64]), "idle bus")
    refresh = Dram(refresh=True)
    check(transaction(refresh, 18, False) == (88,22,30), "refresh competes with CPU")


def local():
    for a in (0o160776, 0o161000, 0o161200, 0o161777, 0o162000):
        address = address_network(0, a).levels
        inputs = {k: address[k] for k in ("PHA20/&O161XXX", "PHA17/&O1610XX")}
        inputs.update({"A0%d" % i: (a >> i) & 1 for i in range(3,6)})
        inputs.update({"NET00027": 1, "NET00028": 1, "RXD_INV": 1, "~IOR": 1, "~IOW": 1})
        n = Network([CHIPS["P4"]], inputs, pulls={"NET00031": 0, "~RPLY": 1})
        for i, line in enumerate(("~IOR", "~IOW")):
            n.drive(10*i, {line: 0})
            check(n.levels["~RPLY"] == 1, "early D35")
            n.pulls["NET00031"] = 1  # assumed R27/C3 threshold, 3 CLC
            n.drive(10*i+6, {})
            check(n.levels["~RPLY"] == int(not 0o161000 <= a <= 0o161777), "D35 %o" % a)
            n.pulls["NET00031"] = 0
            n.drive(10*i+9, {line: 1})
            check(n.levels["~RPLY"] == 1, "D35 release")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--trace", type=Path)
    parser.add_argument("--generate", action="store_true", help="rewrite the headless vectors")
    args = parser.parse_args()
    trace = args.trace.open("w", encoding="utf-8") if args.trace else None
    try:
        vectors = table(trace)
    finally:
        if trace:
            trace.close()
    boundaries()
    video()
    local()
    for line in ("~DIN", "~DOUT"):
        off = Dram(disabled=True)
        off.advance(48, {72: {line: 0}})
        check(not falling(off.rows, RPLY) and off.rows[76][RAS] == 1, "MMPDIS")
    check(transaction(Dram(), 18, False, 1) == (89,26,34), "R25 read")
    check(transaction(Dram(), 18, True, 1) == (88,22,28), "R25 write")
    text = """// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Generated by tools/pk11-logic/dram_reference.py, offsets in T.

#pragma once

// Index = absolute DIN phase. DATO at the same phase releases 2T earlier.
struct PK11DramVector {
    unsigned data, poll, release, dout, write_data, write_poll, write_release;
};
static const PK11DramVector pk11_dram[16] = {
"""
    text += "".join("    {" + ", ".join(map(str, v)) + "},\n" for v in vectors) + "};\n"
    if args.generate:
        TARGET.write_text(text, encoding="utf-8")
    check(TARGET.read_text(encoding="utf-8") == text, "headless vectors differ")
    print("16 phases DATI/DATO/DATIO, R25, D35, DIS, 59 page pairs + 5 CBR, split line OK")
    print("delta T:", [v[0] for v in vectors])


if __name__ == "__main__":
    main()
