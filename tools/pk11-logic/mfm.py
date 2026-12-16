#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Create a new PK-11 ST-225 image with separate physical track records.
"""Make an unformatted drive, or import a linear HARD.225 dump in standard order."""

import argparse
from pathlib import Path
import struct

TRACKS = 615 * 4
PAYLOAD = TRACKS * 18 * 512


def standard(c, h):
    # Explicit physical layout of a standard dump. Never infer IDs from
    # the guest's partition sector, which may be absent or damaged.
    base = (0 if c < 36 else 32 if c < 54 else 64 if c < 126 else 96 if c < 144
            else (128 if c < 344 else 192) + 32 * (h // 2))
    meta = bytearray(512)
    meta[:3] = bytes((18, 1, 16))
    meta[5:40:2] = bytes(range(base, base + 18))
    if c == h == 0:
        meta[5] = 255
    return meta


def create(path, raw=None):
    if raw is not None and len(raw) != PAYLOAD:
        raise ValueError(f"expected {PAYLOAD} bytes")
    with path.open("xb") as out:
        if raw is None:
            out.seek(PAYLOAD + TRACKS * 512)
        else:
            out.write(raw)
            for track in range(TRACKS):
                out.write(standard(*divmod(track, 4)))
        out.write(struct.pack("<8sHB501x", b"ECATMF01", 615, 4))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("new", type=Path)
    parser.add_argument("--hard225", type=Path, help="raw input, standard physical ID order only")
    args = parser.parse_args()
    create(args.new, args.hard225.read_bytes() if args.hard225 else None)
