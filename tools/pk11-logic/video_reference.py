#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: PK-11/16 raster, KS1804VU1 and CLUT pin reference (Appendix A).

from functools import lru_cache
from typing import NamedTuple

from check import CHIPS, frame_network, line_edge
from dram_reference import Dram, CAS, MA0, check
from logic import LogicError, event


def bit(n, i):
    return (n >> i) & 1


def pack(pins, order):
    return sum(pins[p] << i for i, p in enumerate(order))


def evaluate(name, pins, outputs):
    # All expressions in a group see the same inputs, including old Q.
    chip = CHIPS[name]
    result = {}
    for pin in outputs:
        out = chip.outputs[pin]
        if pin in chip.enables and not chip.enables[pin].value(pins, name):
            result[pin] = None
        else:
            result[pin] = out.expression.value(pins, name) ^ out.inverted
    return result


@lru_cache(None)
def dram_cycle(refresh):
    """S07 with an idle CPU. Keep both BQ2 levels, including the second CAS."""
    d = Dram(refresh=refresh)
    phases = []
    # Dram starts just before X=16 (~X5=~X4=1, p=15).
    for t in range(112):
        d.advance(t+1, {})
        if t >= 48:
            v = d.net.levels
            x = v["X0-8MHZ"] | sum((1-v[k]) << i for i, k in enumerate(
                ("~X1-4MHZ", "~X2-2MHZ", "~X3-1MHZ", "~X4-500KHZ", "~X5-250KHZ"), 1))
            check(x == t-48, "D55/D54 X0..5")
            phases.append((x, tuple((row[CAS], row[MA0]) for row in d.rows[-4::2]),
                           v["~MA_LO"], v["~MA_HI"]))
    return phases


class Slot(NamedTuple):
    x: int
    y: int
    vsync: int
    csyn: int
    blank: int


@lru_cache(None)
def raster(settle_y_first=False):
    """First line Y=211. Keep D56.19 and D56.12 feedback across lines."""
    network = frame_network()
    for n in range(1024):
        if line_edge(network, n) == 212 and n > 312:
            break
    else:
        raise LogicError("vertical counter did not start")
    # X=0, after the rising edge of /X9. D39.14..17 are /X9,/X7,/X8,/X6.
    q = dict.fromkeys(range(14, 18), 1)
    xnets = ("~X4-500KHZ", "~X5-250KHZ", "~X6-125HZ", "~X7-62500HZ",
             "~X8-31250HZ", "~X9-15625HZ")
    ynets = ("Y0", "~Y1", "~Y2", "~Y3", "~Y4", "~Y5", "V4.14", "V4.15", "~Y8")
    # Release the horizontal feedback during the last blank slot of Y=212.
    network.drive(1024, dict.fromkeys(xnets, 0))
    slots = []
    for t in range(0, 312*1024+1, 16):
        low = dram_cycle(False)[t % 64][0]
        if t and low == 0:
            q = evaluate("V9", q, range(14, 18))
        x = low | ((15-pack(q, (17, 15, 16, 14))) << 6)
        inputs = {name: bit(~x, i) for i, name in enumerate(xnets, 4)}
        if not x and settle_y_first:
            # Alternate ordering only. On the V3 board UEIT reaches TAS[300]:
            # the new X decode enters D56.12 before registered Y settles.
            network.drive(1024+t, {xnets[-1]: 1})
        network.drive(1024+t, inputs)
        v = network.levels
        y = 1 ^ sum(v[k] << i for i, k in enumerate(ynets))
        check((x, y) == (t % 1024, 511-((t//1024+300) % 312)), "raster T=%d" % t)
        slots.append(Slot(x, y, v["VSYNC"], v["NET00062"], v["~DAC_EN"]))
    check(slots[-1] == slots[0], "frame does not close")
    return slots[:-1]


class Control(NamedTuple):
    source: int
    za: int
    fe: int
    ci: int
    ll: int
    hl: int
    oe: int


@lru_cache(None)
def control(x, y, blank, sync, vd, zero, feedback):
    # The D68.12 latch is released by D46.10, itself a function of D68.12.
    pins = {2: bit(y, 2), 3: bit(~y, 0), 4: bit(~x, 7), 5: blank, 6: sync,
            7: bit(y, 3), 8: bit(~x, 5), 9: bit(~x, 4), 20: bit(~x, 2),
            21: bit(~x, 1), 22: bit(~x, 3), 23: bit(vd, 1), 25: bit(~x, 6),
            26: bit(y, 1), 27: bit(vd, 0)}
    for _ in range(3):
        pins[24] = feedback
        o = evaluate("V7", pins, CHIPS["V7"].outputs)
        # Only the all-zero test matters to this product.
        d = {12: feedback, 8: o[10], 18: int(not zero), 17: 0, 16: 0, 15: 0, 14: 0}
        new = evaluate("V8", d, (12,))[12]
        if new == feedback:
            return Control(pack(o, (16, 17)), o[15], o[13], o[12], o[10], o[11], o[18]), new
        feedback = new
    raise LogicError("D46/D68 did not settle")


@lru_cache(None)
def length_edge(count, gate, ll, hl, data):
    d = {2: hl, 8: ll, 13: gate}
    for i, pin in enumerate((4, 3, 7, 5, 6)):
        d[pin] = bit(data, i)
        d[18-i] = bit(count, i)
    q = evaluate("V8", d, range(13, 19))
    return pack(q, (18, 17, 16, 15, 14)), q[13]


@lru_cache(None)
def strobes(p, cas, y0, oe):
    d = {1: bit(~p, 3), 2: cas, 3: bit(~p, 2), 5: p & 1, 7: bit(~p, 1), 8: y0, 9: oe}
    d.update(evaluate("V6", d, (18,)))
    o = evaluate("V6", d, (12, 13, 16, 19))
    return o[12], o[13], o[16], o[19]


class Sequencer:
    """D41, D43, D40, D44, D42 in carry order. Addresses in four-byte units."""

    def __init__(self):
        self.r = self.mpc = self.sp = 0
        self.stack = [0]*4
        self.pending = None

    def state(self):
        return self.r, self.mpc, self.sp, tuple(self.stack), self.pending

    def mux(self, c, direct):
        return (self.mpc, self.r, self.stack[self.sp], direct)[c.source] if c.za else 0

    def clock(self, rising, c, md, direct):
        address = self.mux(c, direct)
        if not rising:
            if self.pending is not None:
                self.stack[self.sp] = self.pending
                self.pending = None
            return address
        check(self.pending is None, "missing stack write")
        if not c.fe:
            if c.ci:
                self.pending = self.mpc
            self.sp = (self.sp + (1 if c.ci else -1)) & 3
        if not c.ll:
            self.r = (self.r & 0xf0000) | md
        if not c.hl:
            self.r = (self.r & 0xffff) | ((md & 15) << 16)
        self.mpc = (address+c.ci) & 0xfffff
        return address


@lru_cache(None)
def select(x, mode, gate, sync):
    # mode = MD4..9, MD15 in bits 0..6, as routed through D14 and D15.
    d = {2: bit(mode, 2), 3: gate, 4: bit(mode, 3), 5: bit(~x, 5), 6: bit(~x, 4),
         20: bit(~x, 1), 21: bit(mode, 4), 22: bit(mode, 5), 23: bit(~x, 3),
         24: bit(~x, 2), 25: bit(mode, 6), 26: bit(x, 0), 27: sync}
    a = evaluate("VA", d, (10, 11, 15, 16, 17, 18))
    check(a[11] != a[18], "D30..33 bus conflict")
    return a[10], a[18], a[15], a[17], a[16]


@lru_cache(32768)
def shift(q, vn0, m0, m1, vd):
    d = {2: vn0, 4: m0, 5: m1}
    for i, pin in enumerate((18, 13, 12, 19, 8, 9, 7, 6)):
        d[pin] = bit(vd, i)
    order = (16, 14, 17, 15)
    for i, pin in enumerate(order):
        d[pin] = bit(q, i)
    return pack(evaluate("VB", d, order), order)


@lru_cache(65536)
def palette(x, y, sync, mode, gate, ll, hl, f2, va, hi):
    pn0, pn1, vn0, vn1, pb = (bit(mode, i) for i in (0, 1, 2, 3, 6))
    net109 = evaluate("V8", {2: hl, 8: ll, 13: gate}, (19,))[19]
    d = {2: pn0, 3: net109, 4: pb, 5: vn1, 6: pn1, 7: vn0, 8: sync, 9: f2,
         17: bit(~x, 0), 15: bit(~x, 1), 16: bit(~x, 2), 14: bit(~x, 3)}
    order = (18, 13, 19, 12)
    mid = evaluate("V9", d, order)
    # V9 high impedance -> VD4..7 through R2/11/1/8. VB OE high ->
    # /X2../X5 through R43/73/36/37 (the internal Q still clocks).
    middle = hi if all(v is None for v in mid.values()) else pack(mid, order)
    d = {1: bit(y, 2), 2: vn0, 3: bit(va, 2), 4: pn0, 5: bit(va, 0),
         6: bit(va, 3), 7: bit(y, 1), 8: bit(va, 1), 9: sync, 11: gate,
         17: vn1, 18: pb}
    order = (19, 16, 15, 14, 13, 12)
    ca = pack(evaluate("VC", d, order), order)
    return ((ca & 48) << 4) | (middle << 4) | (ca & 15)


class Sample(NamedTuple):
    x: int
    y: int
    c: Control
    mode: int
    count: int
    gate: int
    wr: int
    cwr1: int
    cwr0: int
    vd: int
    shift: int
    ca: int
    color: int


def dac_line(beam, tail, row):
    """Sample D34 two T and the D68 border one T before the output.

    The pin trace itself stays in counter time. CLUT is stable throughout
    an active line, including the two leading shifts in horizontal blank.
    """
    samples = tail + row
    for x in range(832):
        data, control = samples[x], samples[x+1]
        if not control.gate:
            ca = control.ca
        elif data.gate and data.y > 210:
            ca = data.ca
        else:
            # The first shift can precede the opening of the gate. Route
            # the saved nibble and VD4..7 through VA, V9 and VC as pixels.
            f2 = select(data.x & 63, data.mode, 1, 0)[4]
            ca = palette(data.x >> 6, data.y & 7, 0, data.mode, 1,
                         data.c.ll, data.c.hl, f2, data.shift, data.vd >> 4)
        yield ca ^ 0x30f, (beam.high[ca] << 8) | beam.low[ca]


class Beam:
    def __init__(self, ram, trace=None, direct=0, overlap=True, dac=False):
        self.ram = ram
        self.trace = trace
        self.direct = direct
        self.overlap = overlap
        self.dac = dac
        self.seq = Sequencer()
        self.t = self.md = self.d14 = self.mode = self.shift = self.count = 0
        self.cas = self.clk = self.hl = self.gate = 1
        self.feedback = 0
        self.vrf = [0, 0]
        self.high = bytearray(1024)
        self.low = bytearray(1024)
        self.page = self.pa = None
        self.slots = raster()
        self.fetches = []

    def edge(self, s, c, sub, ma0, refresh, signals):
        before = self.seq.state() if self.trace else None
        address = self.seq.clock(self.cas, c, self.md, self.direct)
        p = self.t & 15
        if p >= 8 and not refresh and not self.cas:
            if not ma0:
                self.pa = (address & 0xfff00) * 4 + self.row
                self.page = self.ram[self.pa:self.pa+4]
                check(len(self.page) == 4, "unmapped video address %06x" % self.pa)
                self.fetches.append((self.t, self.pa))
            self.md = self.page[2*ma0] | (self.page[2*ma0+1] << 8)
        if self.trace:
            data = dict(mux=address, control=c._asdict(), before=before, after=self.seq.state(),
                        cwr1=signals[0], cwr0=signals[1], wr=signals[2], md=self.md,
                        count=self.count, gate=self.gate, ma0=ma0, x=s.x+p, y=s.y)
            e = event(self.t, source="D40..44", kind="CAS+" if self.cas else "CAS-",
                      mode=self.mode, line=511-s.y, slot=s.x//16, data=data,
                      pa=None if p < 8 or refresh else self.pa + 2*ma0)
            e["sub_t"] = [sub, 2]
            return e

    def tick(self):
        s = self.slots[(self.t//16) % len(self.slots)]
        p = self.t & 15
        x, y = s.x+p, s.y
        # Assume VD13 allows page reads throughout VSYNC, even under long CSYN.
        refresh = not (s.csyn or s.vsync)
        _, levels, lo, hi = dram_cycle(refresh)[x & 63]
        # /X2 rises twice per slot. On the coincident /X3 edge D15
        # takes old D14, while D14 samples MD with the preceding /HL.
        if not (p & 7):
            self.mode = self.d14
            if not p and not self.hl:
                self.d14 = ((self.md >> 4) & 63) | ((self.md >> 9) & 64)

        def settle():
            c, self.feedback = control(x & 254, y & 15, s.blank, s.vsync,
                                       (self.mode >> 4) & 3, self.count == 0, self.feedback)
            return c

        c = settle()
        if p == 10 and not refresh:
            check(not lo and hi, "MA row")
            self.row = (self.seq.mux(c, self.direct) & 255) << 2
        # D36 can see new X0 while /CAS is still low. Keep the delta pulse
        # separate from the settled pin value; both interpretations are tested.
        early = strobes(p, self.cas, bit(~y, 0), c.oe)
        wr = early[2] if self.overlap else 1
        edge = None
        for sub, (cas, ma0) in enumerate(levels):
            signals = strobes(p, cas, bit(~y, 0), c.oe)
            cwr1, cwr0, stable_wr, clk = signals
            wr &= stable_wr
            if cas != self.cas:
                self.cas = cas
                if not cas and not refresh and p >= 8:
                    check(lo and not hi, "MA column")
                edge = self.edge(s, c, sub, ma0, refresh, signals)
            if not self.clk and clk:
                self.count, self.gate = length_edge(self.count, self.gate, c.ll, c.hl,
                                                    (self.md >> 10) & 31)
                c = settle()
            self.clk = clk
        if not wr:
            self.vrf[bit(~p, 1)] = self.md
        self.hl = c.hl
        # For the output projection use VSYNC at the destination pixel
        # for the byte mux. Keep the raw S09 pin experiment independent.
        sync = self.slots[((self.t+2)//16) % len(self.slots)].vsync if self.dac else s.vsync
        rb, upper, m0, m1, f2 = select(x & 63, self.mode, self.gate, sync)
        vd = (self.vrf[rb] >> (8*upper)) & 255
        # NET00063 = BQ2, rises halfway through T.
        self.shift = shift(self.shift, bit(self.mode, 2), m0, m1, vd)
        va = (~x >> 2) & 15 if s.vsync else self.shift
        ca = palette(x >> 6, y & 7, s.vsync, self.mode, self.gate,
                     c.ll, c.hl, f2, va, vd >> 4)
        if not cwr1:
            self.high[ca] = vd
        if not cwr0:
            self.low[ca] = vd
        if edge:
            edge["data"].update(csyn=s.csyn, blank=s.blank, vsync=s.vsync,
                                wr_delta=wr, count_after=self.count, gate_after=self.gate,
                                vd=vd, shift=self.shift, ca=ca)
            self.trace(edge)
        self.t += 1
        return Sample(x, y, c, self.mode, self.count, self.gate, wr, cwr1, cwr0,
                      vd, self.shift, ca, (self.high[ca] << 8) | self.low[ca])

    def advance(self, ticks):
        return [self.tick() for _ in range(ticks)]
