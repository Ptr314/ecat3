#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Check a D62 write in progress and live physical IDs in a machine snapshot.
"""ROM-free VM2 FORMAT, write, snapshot, read back and compare physical bytes."""

import argparse
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import zipfile

from boot_fd import KeepIni, ROOT
from mfm import create, PAYLOAD


def guest():
    rom = bytearray(16384)
    struct.pack_into("<HH", rom, 0, 0o1000, 0o600)

    def code(address, ops, tail=()):
        words = []
        for port, value in ops:
            words.extend((0o12737, value, 0o161000 + port))
        words.extend(tail)
        struct.pack_into("<" + "H"*len(words), rom, address, *words)
        return address + 2*len(words)

    # The second slot, not the first one, will have ID 377.
    end = code(0o1000, [(0o54, 0o50), (0o76, 3), (0o40, 0), (0o40, 37),
                        (0o40, 0), (0o40, 255), (0o44, 2), (0o46, 16),
                        (0o76, 2), (0o56, 0o120)])
    code(end, [], [0o777])
    # Fill page 3 using MOV R1,@#BUF and SOB. Write from preset 2.
    nxt = code(0o1200, [(0o54, 0o50), (0o76, 3)],
               [0o12701, 512, 0o10137, 0o161040, 0o77103])
    busy = code(nxt, [(0o46, 255), (0o76, 2), (0o56, 0o60)],
                [0o32737, 0o10, 0o161056, 0o1774])
    code(busy, [], [0o777])
    code(0o1400, [(0o76, 3), (0o56, 0o40)], [0o777])
    return rom, end, busy


def check(exe, output):
    header = "\n".join(Path(__file__).read_text(encoding="utf8").splitlines()[1:5])+"\n"
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        disk = root / "scratch.p11hd"
        create(disk)
        rom, end, busy = guest()
        (root/"guest.bin").write_bytes(rom)
        ext = root/"test.ext"
        ext.write_text(header.replace("# ", "// ") + """@extends souz-neon/pk11-16.cfg
@version D62 test
rom:image = guest.bin
cpu:stopped = 1
""", encoding="utf8")

        def run(name, machine, commands):
            script = root/(name+".ecat")
            script.write_text(header + f'MACHINE "{machine.as_posix()}"\nLOGDEFS _16,_8\n'
                              'COMMAND cpu.pause()\n' + commands + "EXIT\n", encoding="utf8")
            p = subprocess.run([exe, "--no-sound", "--speed", "max", "--script", script],
                               cwd=ROOT/"deploy", capture_output=True, timeout=60)
            assert not p.returncode and not p.stderr, (p.returncode, p.stderr)
            log = next(root.glob(name+"-*.log")).read_text(encoding="utf8")
            if output:
                (output/(name+".log")).write_text(log, encoding="utf8")
            assert "ERROR" not in log
            return log

        (root/"a.dsk").write_bytes(bytes([29])*819200)
        prefix = f"""COMMAND fdd0.load("a.dsk")
COMMAND hdd.load("scratch.p11hd")
COMMAND power.set(0,1)
COMMAND power.set(0,0)
COMMAND cpu.until({end:o})
COMMAND cpu.tstep(_30000)
COMMAND cpu.setreg(PC,001200)
COMMAND cpu.until({busy:o})
COMMAND cpu.tstep(_75)
SAVESTATE "live.ecats.zip"
"""
        tail = """LOG fdc.busy
LOG fdc.drive
LOG fdc.fd_msr
LOG hdc.hd_phase
LOG hdc.value(7)
LOG storage.hd_phase
LOG storage.hd_motion
LOG storage.buffer_pos
LOG storage.hd_counts
COMMAND cpu.tstep(1)
LOG storage.hd_phase
LOG storage.buffer_pos
COMMAND cpu.tstep(_1000)
LOG storage.hd_csr
LOG storage.hd_counts
COMMAND cpu.setreg(PC,001400)
COMMAND cpu.tstep(_20000)
LOG storage.hd_phase
LOG storage.hd_counts
LOG storage.sram(3000,3777)
LOG storage.unsupported
"""
        plain = run("plain", ext, prefix+tail)
        live = root/"live.ecats.zip"
        disk.rename(root/"unmounted.p11hd")
        # Same names and sizes by the script must not shadow the bundle.
        with zipfile.ZipFile(live) as z:
            floppy = z.read("media/a.dsk")
            for name in ("media/a.dsk", "media/scratch.p11hd", "rom/guest.bin"):
                shadow = root/name
                shadow.parent.mkdir(exist_ok=True)
                with shadow.open("xb") as f:
                    f.truncate(z.getinfo(name).file_size)
        restored = run("restored", live, tail+'SAVESTATE "after.ecats.zip"\n')
        assert plain == restored, (plain[:500], restored[:500])

        def rows(key):
            return [[int(x, 8) for x in re.findall(r"&([0-7]+)(?![0-7:])", line)]
                    for line in plain.splitlines() if line.startswith("[storage."+key+"]")]

        phases = rows("hd_phase")
        assert re.search(r"^\[fdc\.busy\] &0+$", plain, re.M)
        assert re.search(r"^\[fdc\.drive\] &0*2$", plain, re.M)
        assert re.search(r"^\[fdc\.fd_msr\] &0*200$", plain, re.M)
        assert re.search(r"^\[hdc\.value\] &0*7: &0*332$", plain, re.M)
        assert re.search(r"^\[hdc\.hd_phase\] (.+)\n", plain, re.M)[1] == re.search(
            r"^\[storage\.hd_phase\] (.+)\n", plain, re.M)[1]
        assert phases[0][0] == 6 and 0 < phases[0][3] < phases[1][3] < 512, phases
        assert rows("hd_counts")[-1][:5] == [512, 1, 1024, 1, 1]
        assert rows("unsupported") == [[0]]
        data = bytes(i & 255 for i in range(512, 0, -1))
        assert bytes(rows("sram")[0]) == data
        for archive, expected in ((live, bytes(512)), (root/"after.ecats.zip", data)):
            with zipfile.ZipFile(archive) as z:
                text = z.read(next(n for n in z.namelist() if n.endswith(".ecats"))).decode("utf8")
                config, state = text.split("@state 1", 1)
                for device in ("fdc : upd765", "hdc : wd1010", "storage : pk11-storage",
                               "hdd : hdd-unit", "d25 : i8279", "keyboard : ms7007", "ppi : pk11-ppi",
                               "mmu : pk11-mmu", "display : pk11-display", "mouse : msx-mouse",
                               "pitclk : i8253-clock"):
                    assert config.count(device+" {") == state.count(device+" {") == 1, device
                assert not re.search(r"^\s*(fd|hd)\.", state, re.M)
                assert z.read("media/a.dsk") == floppy
                assert z.read("rom/guest.bin") == rom
                image = z.read(next(n for n in z.namelist() if n.endswith(".p11hd")))
                assert image[PAYLOAD:PAYLOAD+8] == bytes((2, 1, 16, 0, 0, 37, 0, 255))
                assert image[:1024] == bytes(512) + expected
        print("D62 snapshot, first step", phases[:2], "ID 377 in slot 1, 512 bytes OK")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=True)
    with KeepIni():
        check(args.exe.resolve(), args.output)
