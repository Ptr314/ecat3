#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Reproducible PK-11/16 synthetic logic and optional VM2 guest checks.

import argparse
import copy
import json
from pathlib import Path
import random
import subprocess
import sys
import unittest

from logic import (Chip, Expression, LogicError, Network, Output, compare_events,
                   event, parse_document)

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
DOCUMENT = (ROOT / "docs/dev/souz-neon-logic.md").read_text(encoding="utf-8")
VECTORS = json.loads((HERE / "vectors.json").read_text(encoding="utf-8"))
CHIPS = parse_document(DOCUMENT)


def manifest(chips):
    return {name: {"sha256": chip.fingerprint(),
                   "products": sum(len(o.expression.products) for o in chip.outputs.values()) +
                               sum(len(e.products) for e in chip.enables.values())}
            for name, chip in sorted(chips.items())}


def address_network(base, va):
    inputs = {"~SYNC": 0, "~DIN": 1, "~SEL": 1, "MMRA3": 0}
    inputs.update({"MMBA%d" % bit: (base >> (bit - 12)) & 1 for bit in range(12, 22)})
    inputs.update({"A%02d" % bit: (va >> bit) & 1 for bit in range(6, 16)})
    return Network([CHIPS["P1"], CHIPS["P3"]], inputs)


def address_block(network):
    # D42.D0 is pin 13 (PHA19); D42.D1 is pin 11 (PHA18).
    # Historical net names are NOT physical bit numbers; see README.
    names = ["A12M_~A12PG7", "A13M_~A12PG7", "PHA14/&O1612XX",
             "PHA15/&O1614XX", "PHA16/&O1611XX", "PHA17/&O1610XX",
             "PHA19/&O1613XX", "PHA18/&O1615XX", "PHA20/&O161XXX", "PHA21_IOHWH"]
    return sum(network.levels[name] << bit for bit, name in enumerate(names))


class Phases:
    def __init__(self, initial=0):
        pins = VECTORS["v1_pins"]
        initial_pins = VECTORS["v1_phases"][initial]
        inputs = {"NET00060": 0, "NET00059": 0, "NET00061": 0,
                  "~RAM_SEL": 1, "~DIN": 1, "~DOUT": 1,
                  "VU1-Y1": 0, "VU1-Y2": 0, "MMPDIS": 0}
        self.network = Network([CHIPS["V1"]], inputs,
                               dict(zip((("V1", p) for p in pins), initial_pins)),
                               pulls={"~RPLY": 1})
        self.time = initial
        self.network.drive(initial, {})
        self.trace = []

    def values(self):
        return [self.network.levels[self.network.net(CHIPS["V1"], p)] for p in VECTORS["v1_pins"]]

    def advance_to(self, end):
        if end < self.time:
            raise LogicError("backwards phase time")
        while self.time < end:
            self.time += 1
            self.network.drive(self.time, {"NET00060": 0})
            self.network.drive(self.time, {"NET00060": 1})
            self.trace.append(event(self.time, source="V1", kind="phase", data=self.values()))


def frame_network():
    return Network([CHIPS["V3"], CHIPS["V4"]],
                   {"~X9-15625HZ": 0, "~X7-62500HZ": 1, "~X8-31250HZ": 1,
                    "~X4-500KHZ": 1, "~X5-250KHZ": 1, "~X6-125HZ": 1,
                    **{"AD%02d" % bit: 0 for bit in range(8)}},
                   {(c, p): 0 for c in ("V3", "V4") for p, o in CHIPS[c].outputs.items() if o.registered})


def line_edge(network, time):
    network.drive(time, {"~X9-15625HZ": 0})
    network.drive(time, {"~X9-15625HZ": 1})
    # Y0 is inverted on its pin; all other counter pins are the bits of Y.
    pins = [("V3", 13), ("V3", 16), ("V3", 14), ("V3", 15), ("V3", 18),
            ("V4", 17), ("V4", 14), ("V4", 15), ("V4", 16)]
    return sum((network.registers[key] ^ (bit == 0)) << bit for bit, key in enumerate(pins))


class Checks(unittest.TestCase):
    def test_all_22_sets_and_term_inventory(self):
        expected = json.loads((HERE / "manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(len(CHIPS), 22)
        self.assertEqual(manifest(CHIPS), expected)
        # A syntactically valid missing product must still be detected.
        missing = DOCUMENT.replace("!18 = !1 !9 | 1 9 | 5 6 8 9", "!18 = !1 !9 | 5 6 8 9", 1)
        self.assertNotEqual(manifest(parse_document(missing)), expected)
        with self.assertRaisesRegex(LogicError, "missing output"):
            parse_document(DOCUMENT.replace("!17+ = 17\n", "", 1))
        with self.assertRaisesRegex(LogicError, "missing product"):
            parse_document(DOCUMENT.replace("!17+ = 17\n", "!17+ = 17 |\n", 1))

    def test_connections_match_every_published_pin(self):
        nets = DOCUMENT.split("## Соединения", 1)[1]
        connections = {}
        for line in nets.splitlines():
            words = line.split()
            if words and len(words) > 1:
                for contact in words[1:]:
                    if contact.startswith("D") and "." in contact:
                        self.assertNotIn(contact, connections)
                        connections[contact] = words[0]
        for chip in CHIPS.values():
            for pin, net in chip.pins.items():
                if net not in ("GND", "+5V", "-"):
                    self.assertEqual(connections[chip.device + "." + str(pin)], net)

    def test_constants_polarity_continuations(self):
        self.assertEqual(Expression.parse("T | F", {}).value({}, "test"), 1)
        self.assertEqual(Expression.parse("F", {}).value({}, "test"), 0)
        self.assertEqual(Expression.parse("!2 3 | 2 !3", {2: "a", 3: "b"}).value({2: 0, 3: 1}, "test"), 1)
        # P3.15 spans two source lines and its final term selects 1610xx.
        for va, pin in [(0o161000, 15), (0o161100, 16), (0o161200, 18),
                        (0o161300, 12), (0o161400, 17), (0o161500, 13)]:
            net = address_network(0, va)
            self.assertEqual(net.pins(CHIPS["P3"])[pin], int(pin == 17), oct(va))

    def test_address_1024_times_two(self):
        for base in range(VECTORS["address_exhaustive"]["bases"]):
            for half in VECTORS["address_exhaustive"]["halves"]:
                with self.subTest(base=base, half=half):
                    actual = address_block(address_network(base, 0x8000 | (half << 12)))
                    # Independent arithmetic oracle: retain high bank on overflow.
                    expected = base + half
                    if expected == 1024:
                        expected = 512
                    self.assertEqual(actual, expected)
        for base, half, expected in VECTORS["address_manual"]:
            self.assertEqual(address_block(address_network(base, 0x8000 | (half << 12))), expected)

    def test_one_bit_mutation_is_caught_without_manifest(self):
        # A separate in-memory source copy, never a modified checked-in equation.
        damaged = parse_document(DOCUMENT.replace("10 = 9 27 |", "!10 = 9 27 |", 1))["P3"]
        network = address_network(1023, 0x9000)
        network.chips = [CHIPS["P1"], damaged]
        network.settle()
        actual = address_block(network)
        self.assertEqual(actual, 0)
        self.assertNotEqual(actual, 512)
        print("mutation: P3/D12.10, base=0x3ff half=1: expected 0x200, damaged 0x000 (one bit)")

    def test_v1_all_16_initial_phases(self):
        for initial in range(16):
            phases = Phases(initial)
            self.assertEqual(phases.values(), VECTORS["v1_phases"][initial])
            for step in range(1, 33):
                phases.advance_to(initial + step)
                self.assertEqual(phases.values(), VECTORS["v1_phases"][(initial + step) % 16])

    def test_v3_v4_312_lines_after_settling(self):
        network = frame_network()
        time = 0
        warm_returns = 0
        for warmup in range(1024):
            time += 1024
            if line_edge(network, time) == 511:
                warm_returns += 1
                if warm_returns == 2:
                    break
        else:
            self.fail("Y never reached 511")
        returns = []
        for line in range(1, 3 * VECTORS["frame"]["lines"] + 1):
            time += 1024
            actual = line_edge(network, time)
            expected = 511 - (line % 312)
            self.assertEqual(actual, expected, "line %d" % line)
            self.assertEqual(network.registers[("V3", 17)], int(200 <= expected <= 210))
            if actual == 511:
                returns.append(line)
        self.assertEqual(returns, [312, 624, 936])
        print("counters: 16 V1 phases; V3/V4 returns at lines 312,624,936; VSYNC Y=210..200")

    def test_unknown_input_is_an_error(self):
        with self.assertRaisesRegex(LogicError, "undefined input"):
            Network([CHIPS["P5"]], {})
        with self.assertRaisesRegex(LogicError, "undefined pin"):
            Expression.parse("29", {1: "clock"})

    def test_simultaneous_registers_ignore_equation_order(self):
        for order in [(14, 15), (15, 14)]:
            pins = {1: "clk", 11: "GND", 14: "a", 15: "b"}
            chip = Chip("test", "D0", "hp4", pins,
                        {p: Output(Expression.parse(str(29 - p), pins), registered=True) for p in order}, {})
            network = Network([chip], {"clk": 0}, {("test", 14): 0, ("test", 15): 1})
            network.drive(1, {"clk": 1})
            self.assertEqual(network.registers, {("test", 14): 1, ("test", 15): 0})

    def test_weak_pull_and_explicit_oe(self):
        pins = {2: "enable", 12: "bus"}
        chip = Chip("test", "D0", "hl8", pins,
                    {12: Output(Expression.parse("F", pins))}, {12: Expression.parse("2", pins)})
        network = Network([chip], {"enable": 0}, pulls={"bus": 1})
        self.assertEqual(network.levels["bus"], 1)
        network.drive(1, {"enable": 1})
        self.assertEqual(network.levels["bus"], 0)
        network.drive(2, {"enable": 0})
        self.assertEqual(network.levels["bus"], 1)

    def test_feedback_and_unstable_loop(self):
        # HL8 P1.14 is held during SYNC; releasing SYNC loads the SEL level.
        network = address_network(0, 0x8000)
        network.drive(1, {"~SYNC": 1, "~SEL": 0})
        self.assertEqual(network.levels["MMBANK"], 0)
        network.drive(2, {"~SYNC": 0, "~SEL": 1})
        self.assertEqual(network.levels["MMBANK"], 0)
        network.drive(3, {"~SYNC": 1})
        self.assertEqual(network.levels["MMBANK"], 1)
        oscillator = Chip("test", "D0", "hl8", {12: "loop"},
                          {12: Output(Expression.parse("!12", {12: "loop"}))}, {})
        with self.assertRaisesRegex(LogicError, "unstable loop"):
            Network([oscillator], {})

    def test_oe_z_external_feedback_and_conflict(self):
        # VB.18 is permanently Z: register equation 16 reads the external VD0.
        external = {"NET00063": 0, "PF_VN0": 0, "SHIFT_M0": 1, "SHIFT_M1": 0,
                    "VSYNC": 0, **{"VD%d" % bit: int(bit == 0) for bit in range(8)}}
        registers = {("VB", p): 0 for p in range(14, 18)}
        network = Network([CHIPS["VB"]], external, registers)
        network.drive(1, {"NET00063": 1})
        self.assertEqual(network.registers[("VB", 16)], 1)
        # Common active-low OE on 11 releases all registered drivers.
        network.drive(2, {"NET00063": 0, "VSYNC": 1, "VA0": 0})
        self.assertEqual(network.levels["VA0"], 0)
        with self.assertRaisesRegex(LogicError, "driver conflict"):
            network.drive(3, {"VSYNC": 0})
        # P1.13 is Z outside page 7; a weak pull supplies the input level.
        network = address_network(0, 0x8000)
        self.assertEqual(network.levels["MMRA3"], 0)
        with self.assertRaisesRegex(LogicError, "driver conflict"):
            network.drive(1, {"MMRA3": 1, "A15": 1, "A14": 1, "A13": 1, "A12": 1})

    def test_large_step_and_seeded_splits_and_trace(self):
        rng = random.Random(VECTORS["seed"])
        whole, split = Phases(), Phases()
        whole.advance_to(257)
        while split.time < 257:
            split.advance_to(min(257, split.time + rng.randint(1, 31)))
        compare_events(whole.trace, split.trace)
        self.assertEqual(whole.network.registers, split.network.registers)
        changed = copy.deepcopy(split.trace)
        changed[15]["data"][0] ^= 1
        with self.assertRaisesRegex(LogicError, "first mismatch event 15"):
            compare_events(whole.trace, changed)
        self.assertEqual(json.loads(json.dumps(whole.trace)), whole.trace)
        with self.assertRaisesRegex(LogicError, "backwards"):
            split.advance_to(0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, help="also run the synthetic VM2 guest through the regression runner")
    parser.add_argument("--trace", type=Path, help="write a small V1 JSONL trace (seed 180616)")
    args = parser.parse_args()
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(Checks)
    result = unittest.TextTestRunner(stream=sys.stdout, verbosity=2).run(suite)
    if not result.wasSuccessful():
        return 1
    if args.trace:
        phases = Phases()
        phases.advance_to(32)
        args.trace.write_text("".join(json.dumps(e, separators=(",", ":")) + "\n" for e in phases.trace), encoding="utf-8")
    if args.exe:
        command = [sys.executable, str(ROOT / "tests/run_tests.py"), "--exe", str(args.exe.resolve()),
                   "-k", "pk11-synthetic", "-j", "1"]
        return subprocess.run(command, cwd=ROOT, timeout=120).returncode
    print("logic only; use --exe for the VM2 guest check")
    return 0


if __name__ == "__main__":
    sys.exit(main())
