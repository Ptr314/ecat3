# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Resume synthetic PK-11 bus, raster, sound and disk operations in a fresh process.

import argparse
import hashlib
import re
import struct
import subprocess
import tempfile
import zipfile
from pathlib import Path

from boot_fd import KeepIni, ROOT
from state_hd import guest as hd_guest

HEADER = "\n".join(Path(__file__).read_text(encoding="utf8").splitlines()[:4]) + "\n"
VIDEO = """COMMAND ram.set16($4,$400,0,$800,0)
COMMAND ram.set($104C,0,$1C,$E0,3)
COMMAND ram.set($114C,0,$18,$E0,7)
COMMAND ram.set16($3000,$1000,$1B40)
COMMAND ram.set16($4000,$E4E4,$E4E4,$E4E4,$E4E4)
"""
POWER = "COMMAND power.set(0,1)\nCOMMAND power.set(0,0)\n"


def words(rom, addr, *data):
    struct.pack_into("<" + "H"*len(data), rom, addr, *data)
    return addr + 2*len(data)


def writes(rom, addr, pairs):
    for port, data in pairs:
        addr = words(rom, addr, 0o12737, data, 0o161000 + port)
    return addr


def until(addr):
    return f"COMMAND cpu.until({addr:o})\n"


def steps(n):
    return f"COMMAND cpu.tstep(_{n})\n"


def setup(root, case):
    rom = bytearray(16384)
    words(rom, 0, 0o1000, 0o600)
    prefix = VIDEO
    if case == "fd":
        (root/"a.dsk").write_bytes(bytes([29])*819200)
        end = writes(rom, 0o1000, [(0o54, 0o22), (0o76, 3), (0o40, 0o123), (0o76, 3)])
        end = words(rom, end, 0o13700, 0o161056)
        end = writes(rom, end, [(0o72, x) for x in [0o105, 0, 0, 0, 1, 2, 0o37, 5, 255]])
        words(rom, end, 0o777)
        prefix += 'COMMAND fdd0.load("a.dsk")\n' + POWER + until(end)
    elif case == "hd":
        # One cylinder, one head, live MFM data and metadata.
        (root/"a.p11hd").write_bytes(bytes(9728) + struct.pack("<8sHB501x", b"ECATMF01", 1, 1))
        rom, end, busy = hd_guest()
        prefix += ('COMMAND hdd.load("a.p11hd")\n' + POWER + until(end) + steps(30000)
                   + "COMMAND cpu.setreg(PC,001200)\n" + until(busy) + steps(75))
    elif case == "irq":
        words(rom, 0o274, 0o1446, 0o600)
        words(rom, 0o1446, 0o777)
        end = words(rom, 0o1000, 0o12706, 0o10000)
        end = writes(rom, end, [(0o36, 0o212), (0o34, 0o15)])
        words(rom, end, 0o12700, 0o2000, 0o32, 0o5000, 0o34, 0o10)
        prefix += "COMMAND ram.set16(002000,012737,6,161036,000240,000240,000777)\n"
        prefix += POWER + until(0o2000)
    else:
        # Populate TAS, turn on the clock, scan and two audible channels.
        end = words(rom, 0o1000, 0o12737, 0o40, 0o161204, 0o12700, 300, 0o12701, 0o40010,
                    0o12721, 0o6000, 0o5021, 0o77004)
        end = writes(rom, end, [
            (0o36, 0o212), (0o30, 0o340), (0o34, 0o14), (0o412, 0o52), (0o413, 0o16),
            (0o34, 0o15), (0o16, 0o126), (0o12, 0o15), (0o62, 0o316), (0o62, 5),
            (0o66, 0o14), (0o66, 0o50), (0o66, 0o360), (0, 0o22), (2, 0), (2, 0o337),
            (0o26, 0o64), (0o20, 53), (0o20, 0), (0o26, 0o264), (0o24, 101), (0o24, 0)])
        words(rom, end, 0o777)
        prefix += POWER + until(end)
        if case in ("pair", "pixels"):
            # Reach p14 by instruction timing alone, after L and before H.
            addr = words(rom, end, 0o12700, 1, 0o5001, 0o5201, 0o10301, 0o13702, 0o161000)
            words(rom, addr, 0o777)
            prefix += steps(5)
        if case == "io":
            stop = writes(rom, 0o2000, [(0o60, 0o123), (0o32, 0o101), (0o30, 0o340),
                                        (0o30, 0o142), (0o20, 0o71), (0, 0o14)])
            words(rom, stop, 0o13704, 0o161000, 0o12737, 1, 0o161020,
                  0o12737, 0o340, 0o161030, 0o12737, 0o140, 0o161030, 0o777)
            prefix += ('COMMAND keyboard.host("a",1)\n' + steps(3000)
                       + 'COMMAND keyboard.host("a",0)\n' + steps(4000)
                       + "MOUSE _2,-_3,0\nCOMMAND cpu.setreg(PC,002000)\n" + until(stop))
    (root/"guest.bin").write_bytes(rom)
    (root/"test.ext").write_text(HEADER.replace("# ", "// ") + """@extends souz-neon/pk11-16.cfg
@version Synthetic S19
rom:image = guest.bin
cpu:stopped = 1
""", encoding="utf8")
    return prefix


def run(exe, root, tag, machine, commands, expected_error=0, audio=False):
    script = root/(tag+".ecat")
    script.write_text(HEADER + f'MACHINE "{(root/machine).as_posix()}"\nLOGDEFS _16,_10\n'
                      'COMMAND cpu.pause()\n' + commands + "EXIT\n", encoding="utf8")
    p = subprocess.run([exe, *([] if audio else ["--no-sound"]), "--speed", "max", "--script", script],
                       cwd=ROOT/"deploy", capture_output=True, timeout=60)
    if expected_error:
        assert p.returncode == expected_error and not (root/"unexpected.ecats.zip").exists(), (
            tag, p.returncode, p.stderr)
        return
    assert not p.returncode and not p.stderr, (tag, p.returncode, p.stderr)
    log = next(root.glob(tag+"-*.log")).read_text(encoding="utf8")
    assert "ERROR" not in log, log[-500:]
    return log


# All loop bodies end in BR . (16 CLC, 32 T). The IO and IRQ cases
# execute a short nonuniform prefix on the first frame.
FRAME = 312 * 1024
CASES = {
    "line": (10000, 370194), "last": (8432, 320018), "clut": (8485, 321714), "pair": (8769, 330958),
    "pixels": (9979, 369678),
    "io": (0, 274762), "irq": (2, 542), "ack": (3, 994),
    "fd": (505000, 16161266), "hd": (0, 1083462),
}
FIELDS = """cpu.registers cpu.bus_clocks cpu.bus_accesses cpu.bus_poll cpu.iako_count
cpu.iako_timeouts cpu.traps cpu.trap_vector cpu.trap_pc cpu.timeouts cpu.cpc cpu.cpsw
display.time display.x display.y display.frame display.pipeline display.clut_crc display.frame_crc
mmu.hr mmu.ur mmu.ef_pins pic.poll pic.poll_reads pic.irr pic.isr pic.int
snd.counters snl.counters snl.start pitclk.phase sound.area serial.shift serial.status rtc.sqw_edges
d25.sensor d25.rows mouse.packet mouse.phase printer.busy printer.printed storage.ir1
storage.buffer_pos storage.fd_phase storage.hd_phase storage.fd_counts storage.hd_counts"""
PEEK = """LOG mapper.value(161000,161077)
LOG mapper.value16(040002,040003)
LOG mmu.value16(040004,040005)
LOG mapper.value16(161204,161205)
LOG mapper.value(161400,161477)
LOG mapper.value(174000,174017)
LOG cpu.disasm(161000,161014)
LOG pic.value(0)
LOG storage.value(0,037)
LOG d25.value(0,1)
LOG ppi.pins
"""


def logs(fields):
    return "".join(f"LOG {f}\n" for f in fields.split())


def start(root, case):
    n, _ = CASES[case]
    prefix = setup(root, "irq" if case == "ack" else case)
    if case == "pair":
        # The pending H changes TAS. Re-reading RAM would give a different H.
        prefix += steps(n-1) + "COMMAND ram.set16($8,$800,1)\n" + steps(1)
        prefix += "COMMAND ram.set16($8,$800,0)\n"
    elif n:
        prefix += steps(n)
    if case in ("line", "last", "pixels"):
        prefix += "COMMAND ram.set16($4000,0,0,0,0)\n"
    if case == "clut":
        prefix += "COMMAND ram.set16($1030,$1234,$5678)\n"
    return ('COMMAND sound.volume(_37)\nCOMMAND sound.record("warm.wav")\n' +
            prefix + 'COMMAND sound.record()\n')


def tail(tag, case):
    # Repeat at the identical sub-frame position where possible.
    cmd = f'COMMAND sound.record("{tag}.wav")\n'
    previous = 0
    for point, n in boundaries(case):
        if n:
            cmd += steps(n-previous)
        previous = n
        if point == "next":
            cmd += logs("mmu.trace display.trace")
        cmd += logs(FIELDS)
        cmd += f'SAVESTATE "{tag}-{point}.ecats.zip"\n'
        if point in ("now", "one", "two", "hundred"):
            cmd += f'SCREEN "{tag}-{point}.png"\n'
        if point == "now":
            cmd += "COMMAND mmu.trace(_32)\nCOMMAND display.trace(_2)\n"
    return cmd + "COMMAND sound.record()\n"


def unpack(path):
    with zipfile.ZipFile(path) as z:
        parts = {n: z.read(n) for n in z.namelist()}
    name = next(k for k in parts if k.endswith(".ecats"))
    state = parts.pop(name).decode().split("@state 1", 1)[1]
    return state, parts


def equal(what, a, b):
    if a != b:
        i = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
        raise AssertionError((what, i, a[i:i+100], b[i:i+100]))


def boundaries(case):
    yield "now", 0
    yield "next", 1
    # A write becomes visible at the last byte. Bracket that event with
    # consecutive instruction boundaries, also for the PIT's high byte.
    if case == "io":
        yield "pit", 2
    if case in ("fd", "hd"):
        # FD: 41 CLC + 299 byte periods. HD: 179 + 439*192 ticks of 1/15 CLC.
        last = 4787 if case == "fd" else 352
        yield "before", last-1
        yield "after", last
    # First BR boundary at or beyond the requested duration.
    skip = {"io": 6, "irq": 13}.get(case, 0)
    for point, frames in (("one", 1), ("two", 2), ("hundred", 100)):
        yield point, frames * (FRAME // 32) - skip


def verify(case, plain, root):
    def rows(field):
        return [[int(x) for x in line.split()] for line in
                re.findall(r"^\[" + re.escape(field) + r"\] (.+)", plain, re.M)]

    times = [v[0] for v in rows("display.time")]
    assert times[0] == CASES[case][1], times
    for n, t in zip((1, 2, 100), times[-3:]):
        assert 0 <= t - times[0] - n*FRAME < 32, times
    assert rows("mmu.trace")[0][0] == 1
    assert rows("display.trace")[0][0] >= times[0]
    state, media = unpack(root/"a-now.ecats.zip")
    nxt, later = unpack(root/"a-next.ecats.zip")
    assert f"clock = _{times[0]//2}\n" in state
    if case == "io":
        assert rows("pic.poll_reads")[:2] == [[0], [1]]
        assert rows("pic.isr")[:2] == [[0], [32]]
        assert rows("mouse.packet")[0] == [15, 14, 0, 3]
        assert rows("mouse.phase")[0][:3] == [1, 105, 1]
        assert rows("serial.shift")[0] == [1, 83, 4, 176]
        assert rows("printer.busy")[0] == [1]
        assert "row = _7\n" in state and "pending = 1\n" in state
        assert "write_high[0-2] = &001" in nxt
        assert rows("snl.start")[2][0] == 0o471
    elif case in ("line", "last"):
        y = 211 if case == "last" else 474
        assert rows("display.x")[0] == [530] and rows("display.y")[0] == [y]
        assert media["media/displayline.rgba"][:530*4].count(255) > 530
        assert rows("display.frame_crc")[0] != rows("display.frame_crc")[-1]
    elif case == "pixels":
        # At p14 the second visible pair is latched. Both pairs in RAM
        # have already been erased. Only the following scan sees zeros.
        assert rows("display.x")[0] == [14] and rows("display.y")[0] == [474]
        assert rows("display.pipeline")[0][1:3] == [0x1001, 0xe4e4e4e4]

        def visible(parts):
            return parts["media/displayimage.rgba"][37*3328:38*3328]

        first = visible(unpack(root/"a-one.ecats.zip")[1])
        equal("latched pixels", first, visible(media))
        assert first != visible(unpack(root/"a-two.ecats.zip")[1])
    elif case == "pair":
        assert times[0] % 1024 == 206 and rows("display.y")[0] == [200]
        assert "pair = _67584\n" in state and "r = _2048\n" in state
        assert "tas = _270336\n" in nxt
    elif case == "clut":
        assert rows("display.y")[0] == [209] and rows("display.x")[0] == [178]
        assert media["media/displayhigh.bin"] != later["media/displayhigh.bin"]
    elif case in ("irq", "ack"):
        assert rows("cpu.bus_poll")[0] == [20]
        assert rows("cpu.iako_timeouts")[:2] == [[int(case == "ack")], [1]]
        assert rows("cpu.trap_vector")[1] == [0o274] and times[1 if case == "irq" else 0] == 994
    elif case in ("fd", "hd"):
        assert rows("storage.ir1")[2:4] == [[0], [1]]
        key = "media/a.dsk" if case == "fd" else "media/a.p11hd"
        before = unpack(root/"a-before.ecats.zip")[1][key]
        after = unpack(root/"a-after.ecats.zip")[1][key]
        assert before == media[key] and before != after
        if case == "fd":
            assert rows("storage.fd_counts")[0][2:] == [212, 0]
            assert rows("storage.fd_counts")[3][2:] == [512, 1]
            assert before[98:102] == b"\xa1\xa1\xa1\xfb"
            assert after[102:614] == b"S" + bytes(511)
            assert after[:102] == before[:102] and after[616:] == before[616:]
        else:
            assert rows("storage.hd_phase")[0][3] == 72
            assert after[512:1024] == bytes(i & 255 for i in range(512, 0, -1))
            assert after[:512] == before[:512] and after[1024:] == before[1024:]
    return times


def negatives(exe, root, case):
    edits = {
        "io": [("cpu", "fetch_address", "_65536"), ("cpu", "timing_flags", "_32"),
               ("cpu", "R[0-7]", "0,0"), ("system", "clock", "_18446744073709551616"),
               ("display", "image_height", "_300"), ("display", "sp", "_4"), ("display", "index", "_1024"),
               ("mmu", "ef", "_4"), ("pic", "icw_step", "_256"), ("pic", "poll", "2"),
               ("snd", "orders[0-2]", "0,_256,0"), ("pitclk", "phase", "_4"),
               ("serial", "control_state", "1"), ("mouse", "phase", "4"),
               ("d25", "row", "_8"), ("d25", "clock_stored", "4"),
               ("rtc", "second_ticks", "_32768"), ("sound", "counter", "_999999"),
               ("printer", "left", "_9000"), ("storage", "pos", "_2048")],
        "fd": [("fdc", "offset", "_6250"), ("fdc", "index", "_513"),
               ("fdc", "active", "_2"),
               ("fdc", "sector", "{hex:\n0000: 01\n}"), ("fdd0", "disk_size", "_0"),
               ("fdd0", "marks[0]", "_21"), ("fdd0", "marks[0]", "_4294967296")],
        # The buffer is already partly filled. The remaining bytes must fit too.
        "hd": [("hdc", "index", "_513"), ("hdc", "data", "{hex:\n0000: 00\n}"),
               ("hdc", "used", "_2049"), ("hdc", "used", "_2048")],
    }
    blobs = {"io": ["media/displayline.rgba", "media/displayimage.rgba",
                    "media/displayhigh.bin", "media/storage.sram", "rom/guest.bin"],
             "hd": ["media/a.p11hd"], "fd": ["media/a.dsk"]}
    if case not in edits:
        return
    with zipfile.ZipFile(root/"a-now.ecats.zip") as z:
        files = {k: z.read(k) for k in z.namelist()}
    name = next(k for k in files if k.endswith(".ecats"))
    prefix, state = files[name].decode().split("@state 1")
    cases = []
    if case == "io":
        # Drop the last row and the height key as in a pre-4.6.1 snapshot.
        image = "media/displayimage.rgba"
        with zipfile.ZipFile(root/"legacy.ecats.zip", "w", zipfile.ZIP_DEFLATED) as z:
            for key, data in files.items():
                if key == name:
                    data = data.replace(b"\timage_height = _301\n", b"")
                if key == image:
                    data = data[:-3328]
                z.writestr(key, data)
        run(exe, root, "upgrade", "legacy.ecats.zip",
            'LOG display.frame_crc\nSAVESTATE "upgraded.ecats.zip"\n')
        equal("legacy image", unpack(root/"upgraded.ecats.zip")[1][image],
              files[image][:-3328] + bytes((0, 0, 0, 255))*832)
    if case in ("fd", "hd"):
        # At 1:1 there is no fractional tick, so the writer omits clock_stored.
        dev = case + "c"
        changed, count = re.subn(r"^" + dev + r" : [^\n]+ \{\n", lambda m: m[0] + "\tclock_stored = _1\n",
                                 state, flags=re.M)
        assert count == 1
        cases.append((name, (prefix+"@state 1"+changed).encode(), dev+".clock_stored"))
    for dev, key, value in edits[case]:
        pattern = (r"(^" + dev + r"(?: : [^\n]+)? \{\n(?:(?!^\}).)*?^\t" +
                   re.escape(key) + r" = )(\{hex:.*?\}|[^\n]+)")
        changed, count = re.subn(pattern, lambda m: m[1]+value, state, flags=re.M | re.S)
        assert count == 1 and changed != state, (dev, key)
        cases.append((name, (prefix+"@state 1"+changed).encode(), dev+"."+key))
    for key in blobs[case]:
        cases.append((key, files[key][:-1], key))
    for i, (key, data, label) in enumerate(cases):
        tag = "bad"+str(i)
        with zipfile.ZipFile(root/(tag+".ecats.zip"), "x", zipfile.ZIP_DEFLATED) as z:
            for path, content in files.items():
                z.writestr(path, data if path == key else content)
        # A short ROM fails in construction, other errors during apply_state.
        run(exe, root, tag, tag+".ecats.zip", 'SAVESTATE "unexpected.ecats.zip"\n',
            expected_error=2 if key == "rom/guest.bin" else 3)
        print(case, "rejected", label, flush=True)


def check(exe, root, case):
    prefix = start(root, case)
    plain = run(exe, root, "plain", "test.ext", prefix + tail("a", case))
    for name in ("guest.bin", "a.dsk", "a.p11hd"):
        if (root/name).exists():
            (root/name).rename(root/(name+".old"))
    snapshot = "a-now.ecats.zip"
    if case == "io":
        # A stopped CPU has not consumed these host events. Nothing here
        # may enter either the state document or the resumed execution.
        run(exe, root, "pending", snapshot, 'LOG cpu.pc\nCOMMAND keyboard.host("b",1)\n'
            'MOUSE _5,_6,1\nCOMMAND cpu.breakpoint(002050)\nSAVESTATE "pending.ecats.zip"\n')
        assert unpack(root/snapshot) == unpack(root/"pending.ecats.zip")
        snapshot = "pending.ecats.zip"
    restored = run(exe, root, "restored", snapshot, PEEK + tail("b", case))
    restored = restored[restored.index("[cpu.registers]"):]
    equal(case, plain, restored)
    for point, _ in boundaries(case):
        state, a = unpack(root/f"a-{point}.ecats.zip")
        after, b = unpack(root/f"b-{point}.ecats.zip")
        equal((case, point), state, after)
        assert a.keys() == b.keys()
        for key in a:
            equal((case, point, key), a[key], b[key])
        if point in ("now", "one", "two", "hundred"):
            equal(point, (root/f"a-{point}.png").read_bytes(), (root/f"b-{point}.png").read_bytes())
    wav = (root/"a.wav").read_bytes()
    equal(case, wav, (root/"b.wav").read_bytes())
    times = verify(case, plain, root)
    print(case, times, len(wav), hashlib.sha256(wav).hexdigest(), flush=True)
    negatives(exe, root, case)


def check_slice(exe, root):
    from PIL import Image
    from zlib import crc32

    # Erase data behind the beam, then change the palette for the next field.
    # On the next visit to row 37 the instruction boundaries straddle x=832.
    prefix = start(root, "line") + "COMMAND ram.set($104D,3)\nCOMMAND ram.set($114D,7)\n"
    prefix += steps(FRAME // 32 + 9)
    fields = logs("display.x display.y display.pipeline display.line_crc(_37,_37) "
                  "display.line_crc(_36,_38) display.frame_crc")

    def probes(label):
        def point(tag):
            name = label + tag
            return (fields * 2 + f'SCREEN "{name}.png"\nSCREEN "{name}-again.png"\n'
                    f'SAVESTATE "{name}.ecats.zip"\n')

        return point("before") + steps(1) + point("after")

    log = run(exe, root, "observe", "test.ext", prefix + probes(""))
    run(exe, root, "quiet", "test.ext", prefix + steps(1) + 'SAVESTATE "quiet.ecats.zip"\nLOG display.x\n')
    resumed = run(exe, root, "resume", "before.ecats.zip", probes("load-"))
    equal("slice after restore", log, resumed)
    entries = log.split("[display.x] ")[1:]
    assert len(entries) == 4
    images = []
    for i, tag in enumerate(("before", "after")):
        equal(tag, entries[2*i], entries[2*i+1])
        lines = entries[2*i].splitlines()
        assert int(lines[0]) == 818 + 32*i and lines[1] == "[display.y] 474"
        state, parts = unpack(root/f"{tag}.ecats.zip")
        assert (state, parts) == unpack(root/f"load-{tag}.ecats.zip")
        if i:
            assert (state, parts) == unpack(root/"quiet.ecats.zip")
        image = parts["media/displayimage.rgba"]
        images.append(image)
        crcs = [crc32(image[j*3328:(j+1)*3328]) for j in range(36, 39)]
        assert lines[3] == f"[display.line_crc] {crcs[1]}"
        assert lines[4] == "[display.line_crc] " + " ".join(map(str, crcs))
        assert lines[5] == f"[display.frame_crc] {crc32(image)}"
        for name in (tag, "load-"+tag):
            for suffix in ("", "-again"):
                with Image.open(root/(name+suffix+".png")) as png:
                    equal(name, image, png.convert("RGBA").tobytes())
    a, b = images
    assert a[:37*3328] == b[:37*3328] and a[38*3328:] == b[38*3328:] and a != b
    print("slice: x=818/850, repeated reads, quiet run, restore and SCREEN OK")


def check_rate(exe, root):
    # A partial sample of 256 CLC at 22050 Hz exceeds a whole sample
    # at 48000 Hz. Save immediately after switching, before another CLC.
    # The reference integral includes the guest's bus-timed PIT writes.
    prefix = ("COMMAND display.precise(1)\nCOMMAND sound.sample_rate(_22050)\n"
              + setup(root, "line") + steps(10012))
    switch = "COMMAND sound.sample_rate(_48000)\n"

    def record(name):
        return f'COMMAND sound.record("{name}.wav")\n' + steps(512) + "COMMAND sound.record()\n"

    log = run(exe, root, "switch", "test.ext", prefix + logs("display.time sound.active sound.area") +
              'SAVESTATE "old.ecats.zip"\n' + switch + logs("sound.sample_rate sound.area") +
              'SAVESTATE "new.ecats.zip"\n' + record("switch"), audio=True)
    assert "[display.time] 370578 " in log and "[sound.active] 1" in log and "[sound.sample_rate] 48000" in log
    assert re.findall(r"\[sound.area\] (.*)", log) == ["551259 0"] * 2
    for name, rate, count in (("old", 22050, 256), ("new", 48000, 0)):
        filename = name + ".ecats.zip"
        state = unpack(root/filename)[0].split("sound : speaker {")[1].split("\n}")[0]
        assert f"sample_hz = _{rate}\n" in state and f"acc_counter = _{count}\n" in state
        if not count:
            assert "\tcounter = _0\n" in state and "\taccumulator = _0\n" in state
        for audio in (False, True):
            run(exe, root, name + str(audio), filename, "LOG sound.area\n", audio=audio)
    # No playback and no recording until the switch: a clean PCM pipeline.
    run(exe, root, "clean", "test.ext", prefix + switch + logs("sound.area") + record("clean"))
    clean = (root/"clean.wav").read_bytes()
    assert len(clean) > 44 and struct.unpack_from("<I", clean, 24)[0] == 48000
    equal("first PCM after rate change", clean, (root/"switch.wav").read_bytes())
    print("22050 -> 48000 Hz: area, 4 reloads and clean PCM OK")


def fixture(exe, root, dest):
    # Compare the runner's exact script with the uninterrupted machine.
    script = (ROOT/"tests/scripts/state-pk11.ecat").read_text(encoding="utf8")
    commands = script.split("LOGDEFS _16,_10\n", 1)[1].split("EXIT")[0]
    commands = commands.replace("../results/state-pk11.png", "control.png")
    # Recreate the original timer phase before saving the IO fixture.
    control = run(exe, root, "control", "test.ext", "COMMAND display.precise(1)\n" +
                  start(root, "io") +
                  'SAVESTATE "state-pk11.ecats.zip"\n' + commands)
    expected = ROOT/"tests/expected"
    equal("fixture log", control, (expected/"state-pk11.txt").read_text(encoding="utf8"))
    from PIL import Image
    with Image.open(root/"control.png") as image, Image.open(expected/"state-pk11.png") as ref:
        equal("fixture screen", image.convert("RGBA").tobytes(), ref.convert("RGBA").tobytes())
    sample = root/"state-pk11.ecats.zip"
    if dest:
        with dest.open("xb") as out:
            out.write(sample.read_bytes())
    else:
        assert unpack(sample) == unpack(ROOT/"tests/files/state-pk11.ecats.zip")
    print("state-pk11: uninterrupted log, first SCREEN and fixture OK")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--audio-rate", action="store_true", help="also test rate change with a playback device")
    parser.add_argument("--make-fixture", type=Path, help="write the synthetic IO snapshot to a new file")
    parser.add_argument("cases", nargs="*", help=", ".join(CASES) + ", slice")
    args = parser.parse_args()
    with KeepIni(), tempfile.TemporaryDirectory() as tmp:
        if args.audio_rate:
            with tempfile.TemporaryDirectory() as audio_dir:
                check_rate(args.exe.resolve(), Path(audio_dir))
        if args.make_fixture or not args.cases or "io" in args.cases:
            fixture(args.exe.resolve(), Path(tmp), args.make_fixture)
        for case in args.cases or ([] if args.make_fixture else [*CASES, "slice"]):
            if case != "slice" and case not in CASES:
                parser.error("unknown case " + case)
            folder = (args.output or Path(tmp)).resolve()/case
            folder.mkdir(parents=True)
            if case == "slice":
                check_slice(args.exe.resolve(), folder)
            else:
                check(args.exe.resolve(), folder, case)
