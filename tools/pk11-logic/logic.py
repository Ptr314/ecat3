#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Test-only evaluator of the published PK-11/16 PLM equations.
"""Pin levels, not asserted-signal booleans. No implicit clock or RC delay."""

from dataclasses import dataclass
import hashlib
import json
import re


class LogicError(ValueError):
    pass


@dataclass(frozen=True)
class Expression:
    # Each product is a tuple of (pin, inverted); pin 0 denotes constant one.
    products: tuple
    z: bool = False

    @classmethod
    def parse(cls, text, pins):
        if text.strip() == "Z":
            return cls((), True)
        products = []
        for term in text.split("|"):
            if not term.strip():
                raise LogicError("missing product")
            literals = []
            for token in term.split():
                if token in ("T", "F"):
                    literals.append((0, token == "F"))
                    continue
                if not re.fullmatch(r"!?[1-9][0-9]*", token):
                    raise LogicError("invalid literal: " + token)
                pin = int(token.lstrip("!"))
                if pin not in pins:
                    raise LogicError("undefined pin: " + token)
                literals.append((pin, token.startswith("!")))
            products.append(tuple(literals))
        return cls(tuple(products))

    def value(self, levels, context):
        if self.z:
            return None
        result = 0
        # Deliberately inspect every literal, including masked-off products.
        for product in self.products:
            value = 1
            for pin, inverted in product:
                level = levels[pin] if pin else 1
                if level is None:
                    raise LogicError("undefined input: %s.%s" % (context, pin))
                value &= level ^ inverted
            result |= value
        return result


@dataclass(frozen=True)
class Output:
    expression: Expression
    inverted: bool = False
    registered: bool = False


@dataclass
class Chip:
    name: str
    device: str
    family: str
    pins: dict
    outputs: dict
    enables: dict

    def fingerprint(self):
        data = [self.name, self.device, self.family, sorted(self.pins.items()),
                [(p, o.inverted, o.registered, o.expression.products, o.expression.z)
                 for p, o in sorted(self.outputs.items())],
                [(p, e.products, e.z) for p, e in sorted(self.enables.items())]]
        return hashlib.sha256(json.dumps(data, separators=(",", ":")).encode()).hexdigest()


def parse_document(text):
    """Consume all equation blocks; reject an omitted output or a broken line."""
    sections = re.findall(r"^### ([PV][0-9ABC]+) · (D[0-9]+) ·.*?\n(.*?)(?=^### |^## |\Z)",
                          text, re.M | re.S)
    chips = {}
    for name, device, section in sections:
        family = re.search(r"`(?:km1556|kr556)(hl8|hp4|hp6|rt2)-[^`]+\.jed`", section)
        block = re.search(r"~~~text\n(.*?)\n~~~", section, re.S)
        if not family or not block or name in chips:
            raise LogicError("missing/duplicate block: " + name)
        pins, equations = {}, []
        for line in block[1].splitlines():
            line = line.strip()
            if not line:
                continue
            if re.match(r"[0-9]+=", line):
                entries = re.findall(r"([0-9]+)=([^\s]+)", line)
                if "  ".join(p + "=" + n for p, n in entries).split() != line.split():
                    raise LogicError("invalid pin line: " + line)
                for pin, net in entries:
                    pin = int(pin)
                    if pin in pins:
                        raise LogicError("duplicate pin: " + name)
                    pins[pin] = net
            elif re.match(r"!?[0-9]+(?:\+|\.oe)?\s*=", line):
                equations.append(line)
            elif line.startswith("|") and equations:
                equations[-1] += " " + line
            else:
                raise LogicError("unconsumed line: " + line)
        family = family[1]
        if set(pins) != set(range(1, (29 if family == "rt2" else 21))):
            raise LogicError("incomplete pin map: " + name)
        outputs, enables = {}, {}
        for equation in equations:
            match = re.fullmatch(r"(!?)([0-9]+)(\+|\.oe)?\s*=\s*(.+)", equation)
            if not match:
                raise LogicError("invalid equation: " + equation)
            invert, pin, suffix, rhs = match.groups()
            pin = int(pin)
            expression = Expression.parse(rhs, pins)
            target = enables if suffix == ".oe" else outputs
            if pin in target or (suffix == ".oe" and (invert or expression.z)):
                raise LogicError("invalid/duplicate output: " + equation)
            if expression.z and (invert or suffix):
                raise LogicError("invalid Z output: " + equation)
            target[pin] = expression if suffix == ".oe" else Output(expression, bool(invert), suffix == "+")
        expected = {10, 11, 12, 13, 15, 16, 17, 18} if family == "rt2" else set(range(12, 20))
        registered = set(range(14, 18)) if family == "hp4" else set(range(13, 19)) if family == "hp6" else set()
        if set(outputs) != expected or {p for p, o in outputs.items() if o.registered} != registered:
            raise LogicError("missing output/register: " + name)
        if not set(enables) <= expected:
            raise LogicError("OE without output: " + name)
        chips[name] = Chip(name, device, family, pins, outputs, enables)
    expected_names = {"P1", "P2", "P3", "P4", "P5", "P10", "P11", "P12", "P13", "P14",
                      "V1", "V2", "V3", "V4", "V5", "V6", "V7", "V8", "V9", "VA", "VB", "VC"}
    if set(chips) != expected_names:
        raise LogicError("missing equation sets: " + str(expected_names - set(chips)))
    return chips


class Network:
    """Small connected subsystem. Strong drivers, optional weak pulls, explicit seeds.

    drive() has no default delay. Its integer timestamp and clock levels are
    supplied by the caller. Cascaded rising edges (e.g. V3 -> V4) are delta
    events; all registers on the SAME edge sample the SAME old pin levels.
    """

    def __init__(self, chips, external, registers=None, seeds=None, pulls=None):
        self.chips = list(chips)
        self.external = dict(external)
        self.pulls = dict(pulls or {})
        self.registers = dict(registers or {})
        self.seeds = dict(seeds or {})
        self.levels = {}
        self.time = 0
        for chip in self.chips:
            for pin, output in chip.outputs.items():
                key = (chip.name, pin)
                if output.registered and key not in self.registers:
                    raise LogicError("register needs initial state: " + str(key))
                net = self.net(chip, pin)
                value = self.registers[key] if output.registered else self.seeds.get(key, 1)
                self.levels.setdefault(net, None if output.expression.z else value)
        self.levels.update({"GND": 0, "+5V": 1})
        self.levels.update(self.external)
        self.settle()
        self.clocks = self.clock_levels()
        if any(value is None for value in self.clocks.values()):
            raise LogicError("undefined clock")

    @staticmethod
    def net(chip, pin):
        name = chip.pins[pin]
        return chip.name + "." + str(pin) if name == "-" else name

    def pins(self, chip):
        return {p: self.levels.get(self.net(chip, p)) for p in chip.pins}

    def clock_levels(self):
        return {c.name: self.levels.get(self.net(c, 1)) for c in self.chips
                if any(o.registered for o in c.outputs.values())}

    def settle(self):
        seen = set()
        for _ in range(128):
            signature = tuple(sorted(self.levels.items()))
            if signature in seen:
                raise LogicError("unstable loop at T=%d" % self.time)
            seen.add(signature)
            drivers = {}

            def add(net, value):
                if value not in (0, 1, None):
                    raise LogicError("non-binary driver: " + net)
                if value is not None:
                    drivers.setdefault(net, []).append(value)

            for net, value in self.external.items():
                add(net, value)
            add("GND", 0)
            add("+5V", 1)
            for chip in self.chips:
                pins = self.pins(chip)
                for pin, output in chip.outputs.items():
                    enabled = 1
                    if output.registered or chip.family == "rt2":
                        oe_pin = 19 if chip.family == "rt2" else 11
                        if pins[oe_pin] is None:
                            raise LogicError("undefined OE: " + chip.name)
                        enabled &= 1 - pins[oe_pin]
                    if pin in chip.enables:
                        enabled &= chip.enables[pin].value(pins, chip.name)
                    if not enabled or output.expression.z:
                        continue
                    value = self.registers[(chip.name, pin)] if output.registered else (
                        output.expression.value(pins, chip.name) ^ output.inverted)
                    add(self.net(chip, pin), value)
            new = {net: None for c in self.chips for net in (self.net(c, p) for p in c.pins)}
            new.update(self.pulls)
            for net, values in drivers.items():
                if len(set(values)) != 1:
                    raise LogicError("driver conflict: %s at T=%d" % (net, self.time))
                new[net] = values[0]
            if new == self.levels:
                return
            self.levels = new
        raise LogicError("settling limit at T=%d" % self.time)

    def drive(self, time, changes):
        if not isinstance(time, int) or time < self.time:
            raise LogicError("time must be monotonic integer T")
        self.time = time
        self.external.update(changes)
        self.levels.update(self.external)
        self.settle()
        for _ in range(32):
            clocks = self.clock_levels()
            if any(value is None for value in clocks.values()):
                raise LogicError("undefined clock")
            rising = {name for name in clocks if self.clocks[name] == 0 and clocks[name] == 1}
            self.clocks = clocks
            if not rising:
                return
            pending = {}
            for chip in self.chips:
                if chip.name in rising:
                    pins = self.pins(chip)
                    for pin, output in chip.outputs.items():
                        if output.registered:
                            pending[(chip.name, pin)] = output.expression.value(pins, chip.name) ^ output.inverted
            self.registers.update(pending)
            self.settle()
        raise LogicError("clock cascade limit at T=%d" % self.time)


# Null means unobserved/not applicable, never an invented zero bus signal.
EVENT_FIELDS = ("source kind pc mode va pa responder width data sync din dout wtbt datio "
                "rply timeout hr ef init irq iako ir line slot").split()


def event(time, **fields):
    if not isinstance(time, int) or time < 0 or set(fields) - set(EVENT_FIELDS):
        raise LogicError("invalid trace event")
    return dict(schema=1, t=time, sub_t=[0, 1], phase=time % 16,
                **{name: fields.get(name) for name in EVENT_FIELDS})


def compare_events(expected, actual):
    for index in range(max(len(expected), len(actual))):
        left = expected[index] if index < len(expected) else None
        right = actual[index] if index < len(actual) else None
        if left != right:
            raise LogicError("first mismatch event %d: expected=%s actual=%s" %
                             (index, json.dumps(left, sort_keys=True), json.dumps(right, sort_keys=True)))
