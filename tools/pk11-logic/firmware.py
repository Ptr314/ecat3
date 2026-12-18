# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Assemble raw PK-11 diagnostic images with the project's PDP-11 assembler.

from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
FILES = ROOT / 'tests/files/pk11'
SCRIPTS = ROOT / 'tests/scripts'
sys.path.insert(0, str(ROOT / 'tools/azbk-hwtest'))
from asm11 import Assembler


def assemble(name, base):
    asm = Assembler()
    asm.run((FILES / (name + '.mac')).read_text(encoding='utf-8'))
    if min(asm.mem) != base:
        raise ValueError(f'{name}: wrong start address')
    data = bytes(asm.mem.get(i, 0) for i in range(base, max(asm.mem) + 1))
    return data, asm.symbols


def output(path, data, check):
    if check:
        match = (path.read_text(encoding='utf-8') if isinstance(data, str)
                 else path.read_bytes()) == data
        if not match:
            raise SystemExit(f'Diagnostic differs: {path}')
    else:
        path.write_bytes(data.encode('utf-8') if isinstance(data, str) else data)


def archive(path, members, check):
    import zipfile
    # Compare payloads, independent of the host zlib version.
    if check:
        with zipfile.ZipFile(path) as z:
            if {n: z.read(n) for n in z.namelist()} != members:
                raise SystemExit(f'Diagnostic differs: {path}')
    else:
        with zipfile.ZipFile(path, 'w') as z:
            for name, data in members.items():
                info = zipfile.ZipInfo(name)
                info.create_system = 0
                z.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED)


def media(check):
    """One cylinder with all four WD sector sizes and an 82-cylinder floppy."""
    import struct
    config = """// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Synthetic errors, interleaved IDs and extended FD geometry.
@extends ../../tests/files/pk11-start.ext
@version Media tests
fdd0:image = extended.dsk
fdd1:image = short.dsk
hdd:image = errors.p11hd
hdd:volatile = 1
"""
    payload, metadata = bytearray(), bytearray()
    for code, size in enumerate((256, 512, 1024, 128)):
        # IDs 1 and 2 are out of physical order. Each field has its own tag.
        ids = (2, 1, 3, 4, 5, 6, 7, 8)
        track = b''.join(bytes([n + 16*code])*size for n in ids)
        payload.extend(track.ljust(9216, b'\0'))
        meta = bytearray(512)
        meta[:3] = bytes((len(ids), code, 16))
        for i, n in enumerate(ids):
            meta[4+2*i:6+2*i] = bytes((int(n == 8), n))
        # ID 5 has a data CRC error, 6 has no DAM, 7 has a bad ID CRC.
        meta[260:263] = bytes((0o100, 1, 0o20))
        metadata.extend(meta)
    footer = struct.pack('<8sHB501x', b'ECATMF01', 1, 4)
    archive(FILES.parent / 'pk11-media.ext.zip', {
        'pk11-media.ext': config.encode(),
        'errors.p11hd': payload + metadata + footer,
        'extended.dsk': (bytes([0x5a])*5120 + bytes([0xa5])*5120)*82,
        'short.dsk': bytes([0x33])*80*2*10*512,
    }, check)


def disks(check):
    """A local blank floppy, a single empty MFM track and our diagnostic ROM."""
    import struct
    path = FILES.parent / 'pk11-disks.ext.zip'
    rom, symbols = assemble('disks', 0)
    config = """// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Synthetic writable disks for the PK-11 diagnostic ROM.
@extends souz-neon/pk11-16.cfg
@version Disk diagnostic
rom:image = disks.bin
cpu:stopped = 1
fdd0:image = blank.dsk
hdd:image = blank.p11hd
hdd:volatile = 1
"""
    members = {'pk11-disks.ext': config.encode(), 'disks.bin': rom.ljust(16384, b'\0'),
               'blank.dsk': bytes([29])*819200,
               'blank.p11hd': bytes(9728) + struct.pack('<8sHB501x', b'ECATMF01', 1, 1)}
    archive(path, members, check)
    # A changed loop address would leave cpu.until spinning in the guest.
    stops = ('WRITTEN', 'READ', 'FDEND', 'FORMAT', 'WRITE', 'READH', 'HDEND')
    script = (SCRIPTS / 'pk11-disks.ecat').read_text(encoding='utf-8')
    lines = [line for line in script.splitlines() if line.startswith('COMMAND cpu.until(')]
    targets = [f'COMMAND cpu.until({symbols[label]:06o})' for label in stops]
    if lines != targets:
        raise SystemExit(f'Update pk11-disks.ecat stop addresses: {targets}')


def mixes(check):
    """Eight reproducible instruction streams in both ROM and DRAM."""
    from struct import pack
    # op, DATI (including prefetch), DATO. The second SOB falls through.
    ops = [
        (0o10001,1,0), (0o11100,2,0), (0o10011,1,1), (0o11112,2,1),
        (0o110012,2,1), (0o5212,2,1), (0o60012,2,1), (0o20012,2,0),
        (0o400,2,0), (0o240,1,0), (0o11304,2,0), (0o5712,2,0),
        (0o111204,2,0), (0o241,1,0), (0o5704,1,0), (0o77500,2,0),
    ]
    program = bytearray()
    script = """# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: PK-11 mixed bus cycles in ROM and RAM. Generated by firmware.py.
MACHINE "../tests/files/pk11-start.ext"
LOGDEFS _16,_10
COMMAND cpu.pause()
COMMAND rom.set16(0,001000,000600)
COMMAND rom.set16(001000,000777)
COMMAND rom.load("../tests/files/pk11/mixes.bin",002000)
COMMAND ram.load("../tests/files/pk11/mixes.bin",002000)
COMMAND power.set(0,1)
COMMAND power.set(0,0)
COMMAND cpu.until(001000)
"""
    counts = []
    for i in range(8):
        seed = 0x11a60000 + i
        address = 0o2000 + len(program)
        code = []
        for _ in range(320):
            seed = (1664525 * seed + 1013904223) & 0xffffffff
            code.append(ops[seed >> 28])
        words, reads, writes = zip(*code)
        assert words.count(0o77500) >= 2
        program.extend(pack('<322H', 0o240, *words, 0o777))
        for pc in (address, address + 0o40000):
            counts.append((sum(reads) - 1, sum(writes)))
            script += f"""# Seed {i}, expect {counts[-1][0]} reads and {counts[-1][1]} writes.
COMMAND ram.set16(2,040002,2)
COMMAND cpu.setreg(R0,040002)
COMMAND cpu.setreg(R1,040002)
COMMAND cpu.setreg(R2,040005)
COMMAND cpu.setreg(R3,161601)
COMMAND cpu.setreg(R4,0)
COMMAND cpu.setreg(R5,2)
COMMAND cpu.setreg(PC,{pc:06o})
COMMAND cpu.tstep(1)
LOG cpu.bus_accesses
LOG cpu.bus_clocks
COMMAND cpu.tstep(_320)
LOG cpu.bus_accesses
LOG cpu.bus_clocks
LOG cpu.registers
LOG ram.value16(2,5)
LOG cpu.timeouts
"""
    output(FILES / 'mixes.bin', program, check)
    output(SCRIPTS / 'pk11-mixes.ecat', script + 'EXIT\n', check)
    if check:
        log = (ROOT / 'tests/expected/pk11-mixes.txt').read_text(encoding='utf8')
        pairs = [list(map(int, line.split()[1:])) for line in log.splitlines()
                 if line.startswith('[cpu.bus_accesses]')]
        actual = [tuple(b-a for a, b in zip(start, end)) for start, end in zip(pairs[::2], pairs[1::2])]
        if actual != counts:
            raise SystemExit(f'Unexpected DATI/DATO counts: {actual}')


if __name__ == '__main__':
    import argparse
    parser = argparse.ArgumentParser()
    parser.add_argument('--check', action='store_true')
    check = parser.parse_args().check
    disks(check)
    media(check)
    mixes(check)
