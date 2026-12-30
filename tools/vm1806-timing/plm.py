# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Check and decode the external VM1806 main microprogram matrix.

"""Compare the VM1806 main matrix with generated RTL and decode an optional input."""

import argparse
from pathlib import Path
import re


# The TXT columns run from 36 to 0. Polarity is the sp interface convention,
# before vm2_wb latches na and mc. It is not encoded in the TXT crosspoints.
DIRECT = {21, 22, 23, 30}
INVERT = sum(1 << i for i in range(37) if i not in DIRECT)


def read_table(path):
    """Return term number -> (must be zero, must be one, output links)."""
    terms = {}
    for line in path.read_text(encoding="ascii").splitlines()[2:]:
        row = re.fullmatch(
            r"(\d{3}):([01x]{16})\s+([01x]{3})\s+([01x]{3})\s+([01x]{6})"
            r"\s+([.1]{6})\s+([.1]{31})\s*", line.partition(";")[0])
        if not row:
            raise ValueError(f"invalid matrix row: {line}")
        number, ir, ix, ri, ia, high, low = row.groups()
        index = int(number)
        if index in terms:
            raise ValueError(f"duplicate term {index}")
        pattern = ir + ix + ri + ia
        zeros, ones = (sum(1 << bit for bit, c in enumerate(reversed(pattern)) if c == value)
                       for value in "01")
        terms[index] = zeros, ones, int((high + low).replace(".", "0"), 2)
    if set(terms) != set(range(10, 190)):
        raise ValueError("expected terms 010..189")
    return terms


def decode(terms, ir, ix, ri, ia):
    if not (0 <= ir < 65536 and 0 <= ix < 8 and 0 <= ri < 8 and 0 <= ia < 64):
        raise ValueError("IR/IX/RI/IA out of range")
    word = ir << 12 | ix << 9 | ri << 6 | ia
    active = []
    links = 0
    for index, (zeros, ones, outputs) in terms.items():
        if word & (zeros | ones) == ones:
            active.append(index)
            links |= outputs
    return links ^ INVERT, active


def check_rtl(path, terms):
    """Check the archive's generated Verilog subset, ignoring mask comments."""
    source = re.sub(r"//[^\n]*", "", path.read_text(encoding="utf-8"))
    module, end, _ = source.partition("endmodule")
    header, inputs, products, *body = module.split(";")
    if not end or "".join(header.split()) != (
            "modulevm1806_plm(input[15:0]ir,input[2:0]ix,input[2:0]ri,"
            "input[5:0]ia,output[36:0]sp)"):
        raise ValueError("unexpected vm1806_plm interface")
    if "".join(inputs.split()) != "wire[27:0]a={ir,ix,ri,ia}" or "".join(products.split()) != "wire[189:0]p":
        raise ValueError("unexpected input order or term width")

    assignments = {}
    for statement in body:
        if not statement.strip():
            continue
        match = re.fullmatch(r"assign(sp|p)\[(\d+)\]=(.+)", "".join(statement.split()))
        if not match:
            raise ValueError(f"unexpected statement: {statement}")
        key = match[1], int(match[2])
        if key in assignments:
            raise ValueError(f"duplicate assignment {key}")
        assignments[key] = match[3]

    for i in range(190):
        expr = assignments.pop(("p", i), "")
        if i < 10:
            if expr != "1'b0":
                raise ValueError(f"term {i:03} must be disabled")
            continue
        pair = re.fullmatch(r"~\|\(a&28'h([\da-fA-F]+)\)&~\|\(~a&28'h([\da-fA-F]+)\)", expr)
        if not pair or tuple(int(s, 16) for s in pair.groups()) != terms[i][:2]:
            raise ValueError(f"term {i:03} input mismatch: {expr}")

    for bit in range(37):
        expr = assignments.pop(("sp", bit), "")
        union = re.fullmatch(r"(~?)\((p\[\d+\](?:\|p\[\d+\])*)\)", expr)
        if not union or bool(union[1]) != (bit not in DIRECT):
            raise ValueError(f"sp[{bit}] expression or polarity mismatch")
        actual = set(map(int, re.findall(r"\d+", union[2])))
        expected = {i for i, (_, _, links) in terms.items() if links & (1 << bit)}
        if actual != expected:
            i = min(actual ^ expected)
            raise ValueError(f"term {i:03} output mismatch at sp[{bit}]")
    if assignments:
        raise ValueError(f"extra assignments: {list(assignments)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cpu", type=Path, help="path to the external model's CPU directory")
    parser.add_argument("--decode", nargs=4, type=lambda s: int(s, 8),
                        metavar=("IR", "IX", "RI", "IA"), help="octal inputs")
    args = parser.parse_args()
    try:
        terms = read_table(args.cpu / "1806/1806VM2PLM.TXT")
        check_rtl(args.cpu / "out/vm1806_plm.v", terms)
        print("vm1806_plm: 180/180 terms, 10 disabled, 37/37 outputs")
        if args.decode:
            sp, active = decode(terms, *args.decode)
            print(f"terms={active} sp=0x{sp:010x} na={(sp >> 31) ^ 7:02o}")
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
