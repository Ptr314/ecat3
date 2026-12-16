#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: PK-11/16 disk buffer controls from the published P10-P14 terms.
"""Use pin levels, including /BCS. Feedback steps are events, not measured T."""

from pathlib import Path
from logic import Network, parse_document


def output(chip, pin, levels):
    term = chip.outputs[pin]
    return term.expression.value(levels, chip.name) ^ term.inverted


def strobes(p10):
    # Use the whole combinational loop including the D67.16 direction latch.
    for direction in range(2):
        for addr in range(0o40, 0o100):
            inputs = {"~HD-BCS": 1, "NET00019": 0, "~IOW": 1, "~IOR": 1,
                      "PHA17/&O1610XX": 0}
            inputs.update({f"A0{i}": (addr >> i) & 1 for i in range(1, 6)})
            for wr in range(2):
                bus = Network([p10], inputs, seeds={("P10", 16): direction})
                bus.drive(1, {"~IOW" if wr else "~IOR": 0})
                pins = bus.pins(p10)
                port = addr & ~1
                expected = {0o54: 0, 0o56: 1}.get(port, direction)
                assert pins[16] == expected, (oct(addr), wr, direction, pins)
                assert pins[12] == (wr and port in (0o54, 0o76))
                assert pins[17] == (port != 0o40 or wr == direction)
                assert pins[19] == (port not in (0o70, 0o72))
                bus.drive(2, {"~IOW": 1, "~IOR": 1})
                assert bus.pins(p10)[16] == expected
        bus = Network([p10], inputs, seeds={("P10", 16): direction})
        bus.drive(1, {"NET00019": 1})
        pins = bus.pins(p10)
        assert (pins[18], pins[17], pins[13], pins[14]) == (0, 0, direction, 1-direction)
        bus.drive(2, {"NET00019": 0})
        assert bus.pins(p10)[18] == bus.pins(p10)[17] == 1
        # Under /BCS D62 owns both strobes. D67 sees their external levels.
        bus.drive(3, {"~HD-BCS": 0, "~FL-RD": 1, "~FL-WR": 1})
        assert bus.pins(p10)[17] == 1
        bus.drive(4, {"~FL-WR" if not direction else "~FL-RD": 0})
        assert bus.pins(p10)[17] == 0
        assert all(not term.value(bus.pins(p10), "P10") for term in p10.enables.values())


def select(p11, p12):
    for v in range(256):
        db = [(v >> i) & 1 for i in range(5)]
        pins = dict.fromkeys(p11.pins, 0)
        pins.update({2: db[4], 5: db[1], 6: 1, 8: db[0]})
        assert [output(p11, i, pins) for i in (12, 13, 18)] == [1-db[i] for i in (0, 1, 4)]
        pins = dict.fromkeys(p12.pins, 0)
        pins.update({5: db[3], 6: 1, 7: db[2]})
        for pin in (13, 18, 14, 19):
            pins[pin] = output(p12, pin, pins)
        assert (pins[14], pins[19], pins[18]) == [(0, 1, 1), (1, 0, 1), (1, 1, 0)][
            2 if v & 8 else db[2]]


def clocks(p11):
    # One propagation delay per D65.19 -> D65.1 feedback event.
    def settle(pins):
        rises = 0
        for _ in range(8):
            clk = output(p11, 19, pins)
            if clk == pins[1]:
                return rises
            pins[1] = pins[19] = clk
            if clk:
                rises += 1
                pins.update({i: output(p11, i, pins) for i in range(14, 18)})
        raise AssertionError(("oscillation", pins))

    def upper(pins):
        return pins[17] + 2*pins[16] + 4*pins[14]

    for high in range(8):
        start = dict.fromkeys(p11.pins, 0)
        start.update({3: 1, 4: 1, 17: high & 1, 16: (high >> 1) & 1, 14: high >> 2})
        for bcs in (0, 1):
            pins = start.copy()
            pins[4] = bcs
            pins[3] = 0
            assert settle(pins) == 1
            assert upper(pins) == ((high+1) % 8 if bcs else high ^ 1)
        pins = start.copy()
        pins[3], pins[6] = 0, 1  # SDH, A1=0, D60 reset takes A7 low
        assert settle(pins) == 1 and upper(pins) == ((high+1) & 6)
        # With FD.CNT selected, a single edge can still carry old A8.
        # C15 is outside the terms. Compare one and two clock pulses.
        for page in range(4):
            pins = start.copy()
            pins.update({3: 0, 5: page >> 1, 6: 1, 8: page & 1, 9: 1})
            assert settle(pins) == 1
            if high == 7 and page == 1:
                assert upper(pins) == 0
                print("FD.CNT=1 from 1023: one rise -> 1024, two -> 512")
            pins[3] = 1
            assert settle(pins) == 0
            pins[3] = 0
            # Physical A10 = !DB1, A9 = DB0. B8.1 numbers pages
            # logically from zero; swap the two halves of the RAM.
            assert settle(pins) == 1 and upper(pins) == ((page ^ 2) * 2)
        pins = start.copy()
        pins[7] = 1
        assert settle(pins) == 0  # no clock while A7 high
        pins[7] = 0
        assert settle(pins) == 0 and upper(pins) == high
        # Independent starting condition, A7 low and CLK already high.
        pins = start.copy()
        pins[3], pins[19], pins[1] = 0, 1, 1
        pins[7] = 1
        assert settle(pins) == 1-(high & 1) and upper(pins) == (high | 1)
        pins[7] = 0
        assert settle(pins) == 1 and upper(pins) == ((high | 1)+1) % 8
        print(f"A10..8={high:03b} BDRQ pulse -> {upper(pins):03b}")


def hd_clock(p12, p13, p14):
    # USEL=0, P12 passes HD-STEP, P13 selects HD-DIR, WRG and RDY.
    for level in (0, 1):
        pins = dict.fromkeys(p12.pins, 0)
        pins[8] = level
        assert output(p12, 15, pins) == 1-level
        pins = dict.fromkeys(p13.pins, 0)
        pins[4] = pins[7] = pins[11] = level
        assert all(output(p13, pin, pins) == 1-level for pin in (12, 15, 17))
        assert p13.enables[15].value(pins, "P13") == 1

    # NET00002 is external to the equations. For the nominal 10 MHz
    # hypothesis, 16 input edges must give 8 WRCLK rises per byte.
    for wg in (0, 1):
        for seed in (0, 1):
            pins = dict.fromkeys(p14.pins, 0)
            pins.update({4: wg, 16: seed})
            rises = []
            for edge in range(1, 97):
                pins[9] = (edge >> 1) & 1
                before = pins[16]
                pins.update({i: output(p14, i, pins) for i in range(13, 19)})
                if pins[16] and not before:
                    rises.append(edge)
                assert pins[16] != before
            assert rises == list(range(1+seed, 97, 2))
    print("P12/13 HD select OK, P14.16: 48 rises / 96 edges, 16 edges/byte")


if __name__ == "__main__":
    doc = Path(__file__).resolve().parents[2] / "docs/dev/souz-neon-logic.md"
    chips = parse_document(doc.read_text(encoding="utf-8"))
    strobes(chips["P10"])
    select(chips["P11"], chips["P12"])
    clocks(chips["P11"])
    hd_clock(chips["P12"], chips["P13"], chips["P14"])
    print("P10: 128 CPU strobes, FD and HD both ways. SDH: 256. D65: 8 upper states OK.")
