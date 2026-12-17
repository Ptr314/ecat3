#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Check the firmware's physical ID 377 read and partition validation.
"""Cold series 1 probe, stopping before P16BOT submits its first FD request."""

import argparse
import hashlib
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from boot_fd import KeepIni, ROOT
from mfm import create, PAYLOAD

# CB, CN, HB, HN, SB, SZ in the HARD.225 control example (appendix B8.5).
BANDS = [
    (0o140000, 36, 0, 4, 0, 2592), (0o050044, 18, 0, 4, 32, 1296),
    (0o044066, 72, 0, 4, 64, 5184), (0o040176, 18, 0, 4, 96, 1296),
    (0o040220, 200, 0, 2, 128, 7200), (0o040220, 200, 2, 2, 160, 7200),
    (0o040530, 271, 0, 2, 192, 9756), (0o040530, 271, 2, 2, 224, 9756),
]


def sector(signature):
    data = bytearray(512)
    struct.pack_into("<HHHIHH", data, 336, 18, 4, 615, 44280, 100, 16)
    for i, (cb, nc, hb, nh, base, n) in enumerate(BANDS):
        assert n == nc * nh * 18
        struct.pack_into("<6HII", data, 350 + 20*i, cb, nc, hb, nh, base, 18, 0, n)
    struct.pack_into("<H", data, 510, signature)
    return data


def probe(exe, output, name, signature):
    raw = bytearray(PAYLOAD)
    raw[:512] = sector(signature)
    header = Path(__file__).read_text(encoding="utf8").splitlines()[1:5]
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        image = folder / "probe.p11hd"
        create(image, raw)
        before = hashlib.sha256(image.read_bytes()).digest()
        script = folder / "probe.ecat"
        script.write_text("\n".join(header) + """
MACHINE "souz-neon/pk11-16.cfg"
LOGDEFS _16,_8
COMMAND hdd.load("probe.p11hd")
COMMAND hdd.protect(1)
WAITFOR storage.hd_counts == _512, _42000
COMMAND cpu.pause()
COMMAND cpu.until(001324)
LOG cpu.registers
LOG mmu.ur
LOG hdd.attached
LOG mapper.value16(147130)
LOG storage.hd_cmd
LOG storage.hd_err
LOG storage.hd_counts
LOG storage.transfers
LOG storage.sram(0,777)
LOG storage.unsupported
LOG hdd.writes
EXIT
""", encoding="utf8")
        p = subprocess.run([exe, "--no-sound", "--speed", "max", "--script", script],
                           cwd=ROOT/"deploy", capture_output=True, timeout=180)
        assert p.returncode == 0 and not p.stderr, (p.returncode, p.stderr)
        log = next(folder.glob("probe-*.log")).read_text(encoding="utf8")
        assert hashlib.sha256(image.read_bytes()).digest() == before
        if output:
            (output / (name + ".log")).write_text(log, encoding="utf8")

    def values(field):
        row = next(x for x in log.splitlines() if x.startswith("[" + field + "]"))
        return [int(x, 8) for x in re.findall(r"&([0-7]+)(?![0-7:])", row)]

    assert "ERROR" not in log and "PC=001324" in log
    assert values("mmu.ur")[3] == 0o340 and values("hdd.attached") == [1]
    assert values("storage.transfers") == [512, 512, 0, 512]
    assert values("storage.hd_cmd")[:5] == [0o40, 255, 0, 255, 0]
    assert values("storage.hd_counts")[:4] == [512, 1, 0, 0]
    assert values("storage.hd_err") == values("storage.unsupported") == values("hdd.writes") == [0]
    assert bytes(values("storage.sram")) == raw[:512]
    boot = values("mapper.value16")[0]
    print(name, "C0/H0/ID377, 512 bytes, BOOTD", oct(boot), flush=True)
    assert boot == (1 if signature == 0o123456 else 0o10)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    rom = ROOT / "deploy/computers/souz-neon/files/pk11.rom"
    assert hashlib.sha256(rom.read_bytes()).hexdigest() == (
        "9f7b303605c91469144e92b94a663cc95d667f878c34c983e3a91d76025f8a16")
    if args.output:
        args.output.mkdir(parents=True, exist_ok=True)
    with KeepIni():
        for name, sig in (("valid", 0o123456), ("absent", 0), ("wrong", 0o123457)):
            probe(args.exe.resolve(), args.output, name, sig)
