#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Build AK's prefetch probe and two controls on an RT-11 data disk.

from pathlib import Path
import struct
import sys

from rt11 import catalog

HERE = Path(__file__).resolve().parent
OUT = HERE.parents[1] / "build-pk11-local/vm1806/N09"
sys.path.insert(0, str(HERE.parent / "azbk-hwtest"))
from asm11 import Assembler


def probes():
    asm = Assembler()
    asm.run((HERE / "ak.mac").read_text(encoding="utf-8"))
    sav = bytes(asm.mem.get(i, 0) for i in range(max(asm.mem) + 1))
    words = (0o14700, 0o5200, 0o5201, 0o5202, 0o5203, 0o11111, 0o5204, 0o5205, 0)
    if (len(sav) != 1024 or asm.symbols["MEMOP"] != 0o1012 or
            struct.unpack_from("<9H", sav, 0o1000) != words):
        raise ValueError("AK layout differs from the UKNC console dump")
    files = {"AK.SAV": sav}
    for name, opcode in (("AKNOP.SAV", 0o240), ("AKINC.SAV", 0o5202)):
        control = bytearray(sav)
        struct.pack_into("<H", control, asm.symbols["MEMOP"], opcode)
        files[name] = bytes(control)
    return files


def rad50(triple):
    word = 0
    for char in triple:
        word = word * 40 + " ABCDEFGHIJKLMNOPQRSTUVWXYZ$.?0123456789".index(char)
    return word


def data_disk(files):
    disk = bytearray(1600 * 512)
    # Home block, one directory segment at blocks 6-7, files from block 8.
    struct.pack_into("<H", disk, 512 + 0o724, 6)
    disk[512 + 0o760:512 + 0o774] = b"DECRT11A    "
    block = 8
    struct.pack_into("<5H", disk, 6 * 512, 1, 0, 1, 0, block)
    pos = 6 * 512 + 10
    for filename, sav in files.items():
        name, ext = filename.split(".")
        name = name.ljust(6)
        struct.pack_into("<7H", disk, pos, 0o2000, rad50(name[:3]), rad50(name[3:]),
                         rad50(ext), 2, 0, 0)
        disk[block * 512:(block + 2) * 512] = sav
        block += 2
        pos += 14
    # Free space and end of segment.
    struct.pack_into("<8H", disk, pos, 0o1000, 0, 0, 0, 1600 - block, 0, 0, 0o4000)
    if {name: data for name, (_, data) in catalog(disk).items()} != files:
        raise ValueError("RT-11 disk verification failed")
    return disk


if __name__ == "__main__":
    programs = probes()
    image = data_disk(programs)
    OUT.mkdir(parents=True, exist_ok=True)
    for filename, data in programs.items():
        (OUT / filename).write_bytes(data)
    (OUT / "AK.dsk").write_bytes(image)
    print(OUT)
