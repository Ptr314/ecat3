# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Cold FD0 boot and negative controls with no OS or HD image.

"""Exercise the series 1 firmware with the two-block test from appendix В3."""

import argparse
import hashlib
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests"))
from run_tests import KeepIni


def medium():
    disk = bytearray(819200)
    for line in (
        "000000 000240 000576",
        "000400 000240 012737 000500 177130 000240 105737 177130 100375",
        "000420 013700 177130 032700 177400 001010 022737 123456 001000",
        "000440 001004 012737 000001 000510 000777 012737 177777 000510",
        "000460 000777",
        "000500 000001 004000 001000 000400",
    ):
        offset, *words = (int(x, 8) for x in line.split())
        struct.pack_into("<" + "H" * len(words), disk, offset, *words)
    for j in range(256):
        struct.pack_into("<H", disk, 512 + 2 * j, 0o123456 ^ j)
    assert [zlib.crc32(x) for x in (disk[:512], disk[512:1024], disk[:1024])] == [
        0x01416962, 0x73E90983, 0x319B0604]
    return disk


def script(case):
    # WAITFOR samples once per millisecond. Break at PC=0 after the first
    # TC, before the process runs, then at the marker loop in its own map.
    lines = Path(__file__).read_text(encoding="utf8").splitlines()[:4]
    lines += ['MACHINE "souz-neon/pk11-16.cfg"', 'LOGDEFS _16,_8']
    if case == "empty":
        lines += ["WAIT _42000", "COMMAND cpu.pause()"]
        for _ in range(4):
            lines += ["COMMAND cpu.until(001324)", "LOG cpu.registers", "LOG mmu.ur",
                      "LOG mapper.value(1411)", "COMMAND cpu.tstep(1)"]
        lines += ["LOG storage.tc", "LOG storage.fd_counts", "EXIT"]
        return "\n".join(lines) + "\n"
    lines += ['COMMAND fdd0.load("probe.dsk")', 'COMMAND fdd0.protect(1)', 'LOG fdd0.protected']
    for n in (1, 2):
        lines += [f"WAITFOR storage.tc == {n}, _48000", "COMMAND cpu.pause()",
                  "LOG storage.tc", "LOG storage.fd_cnt", "LOG storage.fd_cmd",
                  "LOG storage.fd_result", "LOG storage.transfers", "LOG storage.irq_fd",
                  "LOG storage.sram(3000,3777)", "LOG storage.fd_unsupported",
                  "LOG storage.unsupported", "LOG storage.unsupported_last"]
        pc = "0" if n == 1 else "460" if case == "first" else "450"
        if n == 1:
            lines += ["COMMAND cpu.until(001356)", "LOG mmu.ur", "LOG mapper.value16(1444)",
                      "LOG mapper.crc32(60000,60777)"]
        lines += [f"COMMAND cpu.until({pc})", "LOG cpu.registers", "LOG cpu.halt_mode",
                  "LOG mmu.ur", "LOG storage.transfers"]
        if n == 1:
            lines += ["LOG mapper.crc32(0,777)", "COMMAND cpu.go()"]
        else:
            lines += ["LOG mapper.value16(510)", "LOG mapper.crc32(1000,1777)", "EXIT"]
    return "\n".join(lines) + "\n"


def check(case, exe, output):
    disk = medium()
    if case in ("first", "last"):
        disk[512 if case == "first" else 1023] ^= 1
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        if case != "empty":
            with (folder / "probe.dsk").open("xb") as f:
                f.write(disk)
        path = folder / "boot.ecat"
        path.write_text(script(case), encoding="utf8")
        p = subprocess.run([exe, "--no-sound", "--speed", "max", "--script", path],
                           cwd=ROOT/"deploy", capture_output=True, timeout=180)
        assert not p.returncode and not p.stderr, (p.returncode, p.stderr)
        log = next(folder.glob("boot-*.log")).read_text(encoding="utf8")
        if output:
            (output / (case + ".log")).write_text(log, encoding="utf8")
        if case != "empty":
            assert (folder / "probe.dsk").read_bytes() == disk

    def values(field):
        return [[int(x, 8) for x in re.findall(r"&([0-7]+)(?![0-7:])", line)]
                for line in log.splitlines() if line.startswith("[" + field + "]")]

    if case == "empty":
        assert values("storage.tc") == [[0]] and values("storage.fd_counts") == [[0]*4]
        units = [v[0] for v in values("mapper.value")]
        assert sorted(units[:3]) == [0, 8, 9] and units[0] == units[3], units
        print(case, "P16BOT units", units, "no DMA", flush=True)
        return
    assert values("fdd0.protected") == [[1]]
    assert values("storage.tc") == [[1], [2]]
    assert values("storage.fd_unsupported") == values("storage.unsupported") == [[0], [0]]
    assert values("storage.irq_fd") == [[1], [1]]
    assert [row[:2] for row in values("storage.transfers")] == [
        [0, 512], [512, 512], [512, 1024], [1024, 1024]]
    assert [x[2] for x in values("storage.transfers")] == [512, 512, 1024, 1024]
    assert values("storage.fd_cnt") == [[3], [3]]
    assert values("storage.fd_cmd") == [[0o106, 0, 0, 0, i, 2, 0o37, 5, 255] for i in (1, 2)]
    assert values("storage.fd_result") == [[0, 0, 0, 0, 0, i, 2] for i in (2, 3)]
    assert len(values("storage.sram")) == 2
    for i, data in enumerate(values("storage.sram")):
        assert bytes(data) == disk[i*512:(i+1)*512]
    assert values("cpu.halt_mode") == [[0], [0]]
    loader, entry, final = values("mmu.ur")
    assert loader[3] == entry[0] == values("mapper.value16")[0][0] and entry == final
    assert "SP=010000 PC=000000" in log
    assert ("PC=000460" if case == "first" else "PC=000450") in log
    assert values("mapper.value16")[1] == [65535 if case == "first" else 1]
    expected = zlib.crc32(disk[512:1024])
    assert values("mapper.crc32") == [[0x01416962], [0x01416962], [expected]]
    print(case, "USER 0, two DACK x 512, TC x 2, CRC 01416962 %08X" % expected, flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    parser.add_argument("cases", nargs="*", default=["normal", "first", "last", "empty"])
    args = parser.parse_args()
    rom = ROOT / "deploy/computers/souz-neon/files/pk11.rom"
    assert hashlib.sha256(rom.read_bytes()).hexdigest() == (
        "9f7b303605c91469144e92b94a663cc95d667f878c34c983e3a91d76025f8a16")
    if args.output:
        args.output.mkdir(parents=True, exist_ok=True)
    with KeepIni():
        for item in args.cases:
            check(item, args.exe.resolve(), args.output)
