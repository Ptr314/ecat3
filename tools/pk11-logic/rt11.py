# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Independent read-only checks of PK-11 RT-11 disks and ST-225 installation.

"""Verify appendix B9 media before and after running the RT-11 tests."""

import argparse
import hashlib
from pathlib import Path
import struct
import zlib

ROOT = Path(__file__).resolve().parents[2]
LIBRARY = ROOT / "library/souz-neon"
DEMO = ROOT / "deploy/software/souz-neon/SOUZ-NEON_DEMO_.dsk"
DISKS = (
    ("sf001.dsk", 839680,
     "27d4c174057005eb7c922c6a5a3c73c53b1475d827efefdc942e21bdfecabb7e"),
    ("SOUZ-NEON_ASPEKT_GAMES_.dsk", 819200,
     "3fc5ad2404cfe5a79f3f0bf64c3f517622b9fbf092342e70f3114cfd998f0417"),
    ("SOUZ-NEON_DEMO_.dsk", 819200,
     "0d93dc08d71fb1f60d53fa8dc756e2726cbcccd608404066c8115f8669272523"),
    ("Work.dsk", 819200,
     "6d756dcef268a5ce40eb8a11e16449f8b2286ca5921852f64d174e89f6b1f50a"),
    ("SOUZ-NEON_SYSTEM_0B_IMG.DSK", 819200,
     "0860998310afb34c4645006122ea0081e58898e2a52dc6c329a15ae55d2d8c9a"),
    ("System-ioscan.dsk", 839680,
     "0dacc267fa634764427610cfbcf41e9e722cc3a4497e590e7bfd7c10850b3dc6"),
)
PROGRAMS = {
    "SOUZ-NEON_ASPEKT_GAMES_.dsk": ("MEMSUP.SAV", 546, 7, 0x48B4E588),
    "System-ioscan.dsk": ("IOSCAN.SAV", 986, 3, 0x70CE7969),
    "sf001.dsk": ("KEY100.SAV", 407, 2, 0x98814471),
    "SOUZ-NEON_DEMO_.dsk": ("ELIZY.SND", 376, 6, 0xBF84BBFF),
}

# CB (octal), cylinders, first head, heads, first physical ID
PARTITIONS = (
    (0o140000, 36, 0, 4, 0), (0o050044, 18, 0, 4, 32),
    (0o044066, 72, 0, 4, 64), (0o040176, 18, 0, 4, 96),
    (0o040220, 200, 0, 2, 128), (0o040220, 200, 2, 2, 160),
    (0o040530, 271, 0, 2, 192), (0o040530, 271, 2, 2, 224),
)


def check(ok, where):
    if not ok:
        raise ValueError(where)


def rad50(word):
    alphabet = " ABCDEFGHIJKLMNOPQRSTUVWXYZ$.?0123456789"
    check(word < 64000, "invalid RAD50")
    return "".join(alphabet[word // weight % 40] for weight in (1600, 40, 1))


def catalog(volume):
    files = {}
    seen = set()
    segment = 1
    while segment:
        offset = (6 + 2 * (segment - 1)) * 512
        end = offset + 1024
        check(segment not in seen and end <= len(volume), f"segment {segment}")
        seen.add(segment)
        count, nxt, _, extra, block = struct.unpack_from("<5H", volume, offset)
        check(segment <= count and nxt <= count, "bad directory link")
        for pos in range(offset + 10, end - 1, 14 + extra):
            status, = struct.unpack_from("<H", volume, pos)
            if status & 0o4000:  # Only the status word need fit at the end.
                break
            check(pos + 14 + extra <= end, "short directory entry")
            a, b, ext, size = struct.unpack_from("<4H", volume, pos + 2)
            if status & 0o2000:
                name = (rad50(a) + rad50(b)).rstrip() + "." + rad50(ext).rstrip()
                check(name not in files and (block + size) * 512 <= len(volume), name)
                files[name] = (block, volume[block * 512:(block + size) * 512])
            block += size
        else:
            raise ValueError("missing end of directory")
        segment = nxt
    return files


def verify_media():
    system = None
    for path, length, digest in DISKS:
        data = (DEMO if path == DEMO.name else LIBRARY / path).read_bytes()
        check(len(data) == length and hashlib.sha256(data).hexdigest() == digest, path)
        blocks = [0, 1, 9, 10, 19, 20, length // 512 - 1]
        crc = [zlib.crc32(data[n * 512:(n + 1) * 512]) for n in blocks]
        check(crc[0] == 0xF18EE809, path)
        print(path, length, *(f"{v:08X}" for v in crc))
        files = catalog(data)
        if path in PROGRAMS:
            name, first, size, expected = PROGRAMS[path]
            start, file = files[name]
            check((start, len(file), zlib.crc32(file)) == (first, size * 512, expected), name)
            print(f"  {name} {start}+{size} {expected:08X}")
        if path == "SOUZ-NEON_SYSTEM_0B_IMG.DSK":
            system = files
    return system


def verify_install(image, source):
    payload = 44280 * 512
    check(len(image) == payload + 2461 * 512 and
          struct.unpack_from("<8sHB", image, -512) == (b"ECATMF01", 615, 4), "container")
    check(image[510:512] == b"\x2e\xa7", "HARD.225 signature")
    check(struct.unpack_from("<HHHIHH", image, 336) == (18, 4, 615, 44280, 100, 16), "geometry")
    for i, (cb, count, head, heads, base) in enumerate(PARTITIONS):
        size = count * heads * 18
        entry = struct.unpack_from("<6HII", image, 350 + 20 * i)
        check(entry == (cb, count, head, heads, base, 18, 0, size), f"HD{i} parameters")
        start = cb & 2047
        volume = bytearray()
        for cyl in range(start, start + count):
            for h in range(head, head + heads):
                track = 4 * cyl + h
                meta = payload + 512 * track
                ids = bytes(range(base, base + 18))
                if track == 0:
                    ids = b"\xff" + ids[1:]
                check(image[meta] == 18 and image[meta+5:meta+40:2] == ids, (cyl, h))
                offset = track * 18 * 512
                volume.extend(image[offset + (512 if track == 0 else 0):offset + 18 * 512])
        files = catalog(volume)
        print(f"HD{i} {len(files)} files, {len(volume)//512} blocks, "
              f"{zlib.crc32(volume[:512]):08X} .. {zlib.crc32(volume[-512:]):08X}")
        if i not in (1, 2):
            check(not files, f"HD{i} not empty")
            continue
        check(zlib.crc32(volume[:512]) == 0x8315F06C, f"HD{i} boot block")
        kinds = ("SYS PRC FON SAV MNU" if i == 1 else "SYS SAV MNU KEY MEN MAC SML OBJ DAT").split()
        names = {name for name in source if name.split(".")[-1] in kinds}
        names.update(["STAMEM.COM"] if i == 1 else ["MOUSE.COM", "MSCR.PRC", "READ1.ME"])
        names.add("STARTS.COM")
        check(names == files.keys(), (i, names ^ files.keys()))
        for name in names:
            origin = f"START{i}.COM" if name == "STARTS.COM" else name
            check(files[name][1] == source[origin][1], (i, name))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--installed", type=Path, help="fresh @HD1 + @HD2 installation before first boot")
    args = parser.parse_args()
    system_files = verify_media()
    if args.installed:
        verify_install(args.installed.read_bytes(), system_files)
