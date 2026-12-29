# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: PK-11 cold HD1 and explicit HD2 boots after a guest installation.

"""Test only a temporary copy of a verified installation, without floppies."""

import argparse
from pathlib import Path
import re
import subprocess
import tempfile

from boot_fd import ROOT, KeepIni
from rt11 import check, verify_install, verify_media


def command(line):
    keys = {" ": "space", ":": "colon", "\n": "ret"}
    return "".join(f"KEY _55,_55,{keys.get(c, c)}\n" for c in line + "\n")


def script():
    header = Path(__file__).read_text(encoding="utf8").splitlines()[:4]
    units = """COMMAND cpu.until(1324)
LOG cpu.registers
LOG mapper.value(1411)
LOG mapper.value16(177130)
COMMAND cpu.tstep(1)
"""
    return "\n".join(header) + f'''
MACHINE "souz-neon/pk11-16.cfg"
LOGDEFS _16,_8
COMMAND hdd.load("test.p11hd")
WAITFOR storage.hd_counts == _512, _48000
COMMAND cpu.pause()
{units * 3}COMMAND cpu.until(1356)
LOG storage.hd_cmd
LOG mapper.crc32(60000,60777)
COMMAND cpu.until(0)
LOG cpu.registers
LOG mapper.crc32(0,777)
COMMAND cpu.go()
# START1.COM ends with "bo hd2:". Allow START2.COM to finish as well.
WAIT _39000
{command("DIR")}WAIT _12000
COMMAND cpu.pause()
SCREEN "dir.png"
COMMAND cpu.go()
{command("BOOT HD2:")}''' + "WAIT _1\nLOG storage.hd_cmd\n" * 3000 + f'''WAIT _14000
{command("SHOW ALL")}WAIT _22000
COMMAND cpu.pause()
SCREEN "show.png"
LOG storage.tc
LOG storage.unsupported
LOG hdc.unsupported
EXIT
'''


def boot(exe, image, output):
    source = image.read_bytes()
    verify_install(source, verify_media())
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp, KeepIni():
        folder = Path(tmp)
        scratch = folder / "test.p11hd"
        with scratch.open("xb") as f:
            f.write(source)
        path = folder / "boot-pk11-hd1.ecat"
        path.write_text(script(), encoding="utf8")
        p = subprocess.run([exe, "--script", path, "--no-sound", "--speed", "max"],
                           cwd=ROOT / "deploy", timeout=300, capture_output=True)
        check(not p.returncode and not p.stderr, (p.returncode, p.stderr))
        log = next(folder.glob("boot-pk11-hd1-*.log")).read_text(encoding="utf8")
        (output / "boot.log").write_text(log, encoding="utf8")
        for name in ("dir.png", "show.png"):
            (output / name).write_bytes((folder / name).read_bytes())
    check(image.read_bytes() == source, "installation changed")

    def rows(field):
        return [[int(x, 8) for x in re.findall(r"&([0-7]+)(?![0-7:])", line)]
                for line in log.splitlines() if line.startswith("[" + field + "]")]

    check("ERROR" not in log, "script error")
    check(rows("mapper.value") == [[8], [9], [1]], "P16BOT units")
    # Before each request HFBUF holds the previous result. Both empty
    # drives passed discovery, so the high byte is ST1.MA (missing ID).
    check(rows("mapper.value16") == [[1], [0o630], [0o631]], "HFBUF")
    check("SP=010000 PC=000000" in log, "entry point")
    check(rows("mapper.crc32") == [[0x8315F06C]] * 2, "HD1 block 0")
    commands = rows("storage.hd_cmd")
    check(commands[0][3:5] == [32, 36] and not commands[0][5] & 7, "cold HD1")
    check(any(row[0] == 0o44 and row[3:5] == [64, 54] and not row[5] & 7
              for row in commands[1:]), "explicit BOOT HD2:")
    for field in ("storage.tc", "storage.unsupported", "hdc.unsupported"):
        check(rows(field) == [[0]], field)
    print("HD1 C36/H0/ID32, BOOT HD2: C54/H0/ID64, no FD DMA")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--installed", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    boot(args.exe.resolve(), args.installed, args.output)
