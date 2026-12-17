#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Check the generated 1801 bus timing tables and debugger table entries.

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def timing(chip):
    path = ROOT / "src" / "emulator" / "devices" / "cpu" / f"{chip}_timing_table.inc"
    source = path.read_text(encoding="utf-8")
    forms, missing = map(int, re.search(r"(\d+) forms, (\d+) without a template", source).groups())

    def array(name):
        pattern = rf"\b{chip.upper()}_{name}\[[^\]]*\]\s*=\s*\{{(.*?)\}};"
        match = re.search(pattern, source, re.S)
        if not match:
            raise ValueError(f"{path}: missing {name}")
        return match[1].strip()

    steps = []
    for row in array("STEPS").splitlines():
        entry = re.fullmatch(r"\s*\{ Vm1BusTiming::(K_\w+), Vm1BusTiming::(R_\w+),"
                             r" \d+, \d+, \d+ \},?", row)
        if not entry:
            raise ValueError(f"{path}: invalid step {row}")
        steps.append(entry.groups())

    def numeric(name):
        values = [int(v) for v in array(name).rstrip(",").split(",")]
        if len(values) != forms:
            raise ValueError(f"{path}: {len(values)} entries in {name}, expected {forms}")
        return values

    first, count = numeric("FIRST"), numeric("COUNT")
    numeric("TAIL")
    if count.count(0) != missing:
        raise ValueError(f"{path}: unexpected number of empty templates")
    for form, (start, size) in enumerate(zip(first, count)):
        if not size:
            continue
        if start < 0 or size < 0 or start + size > len(steps):
            raise ValueError(f"{path}: form {form} outside STEPS")
        if chip == "vm1" and steps[start + size - 1] != ("K_READ", "R_STREAM"):
            raise ValueError(f"{path}: form {form} does not end with the prefetch")
    return forms


def check():
    for chip, entries in (("i8080", (("CD n n", "C"), ("C3 n n", "J"))),
                          ("65c02", (("0F n e", "JC"),))):
        path = ROOT / "deploy" / "data" / (chip + ".dis")
        rows = [line.split("\t") for line in path.read_text(encoding="utf-8").splitlines()]
        for opcode, flow in entries:
            if [r[2:] for r in rows if r[0] == opcode] != [["3", flow]]:
                raise ValueError(f"{path}: expected one three-byte {opcode} with flow {flow}")
    print(f"Timing forms: VM1 {timing('vm1')}, VM2 {timing('vm2')}. Disassembly tables OK")


if __name__ == "__main__":
    check()
