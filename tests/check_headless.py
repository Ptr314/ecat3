#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Integration checks using the public headless CLI and ordinary .ecat scripts.

import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import zipfile
from pathlib import Path

from check_deploy import blocks, text

TESTS = Path(__file__).resolve().parent
DEPLOY = TESTS.parent / "deploy"


class Headless(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.machines = self.root / "computers"
        self.launch = self.root / "launch"
        for folder in (self.machines, self.launch, self.root / "data"):
            folder.mkdir()
        shutil.copyfile(DEPLOY / ".ecat.ini", self.root / "ecat.ini")
        shutil.copy(DEPLOY / "data" / "rk.kbd", self.root / "data")
        self.config = text(TESTS / "files" / "cpu-static.cfg")

    def put(self, name, data):
        path = (self.root / name).resolve()
        self.assertIn(self.root, path.parents)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data.encode() if isinstance(data, str) else data)

    def cli(self, *args, error=None):
        # A private home, ini and extraction cache, including on POSIX.
        env = dict(os.environ, HOME=str(self.root), TMP=str(self.root),
                   TEMP=str(self.root), TMPDIR=str(self.root))
        result = subprocess.run([str(EXE), "--no-sound", "--speed", "max", *args],
                                cwd=self.root, env=env, timeout=30,
                                capture_output=True, encoding="utf-8")
        self.assertEqual(result.returncode, 2 if error else 0, (args, result.stderr, result.stdout))
        if error:
            self.assertIn(error, result.stderr, args)
        else:
            self.assertFalse(result.stderr, args)
        return result.stdout

    def script(self, body, machine="test.cfg"):
        if machine == "test.cfg":
            self.put("computers/test.cfg", self.config)
        self.put("test.ecat", f'MACHINE "{machine}"\nCOMMAND cpu.pause()\n'
                 'LOGDEFS _16,_10\n' + body + '\nEXIT\n')
        for log in self.root.glob("test-*.log"):
            log.unlink()
        self.cli("--script", "test.ecat")
        output = "".join(text(log) for log in self.root.glob("test-*.log"))
        self.assertNotIn("ERROR:", output)
        return output

    def state_counter(self, filename, key):
        state = text(self.root / filename).split("@state ")[1]
        values = re.findall(rf"(?m)^\s*{key} = _(\d+)$", state)
        self.assertEqual(len(values), 1, (filename, key))
        return int(values[0])

    def test_rtc_startup(self):
        # Hold the oscillator stopped so even a late embedded script sees
        # the exact calendar sampled while the machine was being built.
        self.config += """rtc : mc146818 {
    battery = 1
    host_time = 1
    register_step = 1
    ~osc_enable = 0
}
"""
        log = self.script("""LOG rtc.time
LOG rtc.control
COMMAND rtc.set(0,_55,0,_59,0,_23,0,2,_28,_12,_26)
RESET cold
LOG rtc.time
SAVESTATE "clock.ecats" """)
        self.assertIn("[rtc.time] 0 0 0 0 0 0 6 1 1 88", log)
        self.assertIn("[rtc.control] 32 6 0 128", log)
        written = "[rtc.time] 55 0 59 0 23 0 2 28 12 26"
        self.assertIn(written, log)
        self.assertIn(written, self.script("LOG rtc.time", "clock.ecats"))

        # An ordinary configuration load takes local time. The embedded
        # script starts afterwards and only observes it.
        self.put("computers/clock.ext", """@extends test.cfg
@version RTC
@script
LOGDEFS _16,_10
LOG rtc.time
EXIT
""")
        start = int(time.time())
        self.cli("--config", "clock.ext")
        end = int(time.time())
        log = text(next(self.machines.glob("clock-*.log"))).strip()
        expected = set()
        for stamp in range(start, end + 1):
            t = time.localtime(stamp)
            expected.add(f"[rtc.time] {t.tm_sec} 0 {t.tm_min} 0 {t.tm_hour} 0 "
                         f"{(t.tm_wday + 1) % 7 + 1} {t.tm_mday} {t.tm_mon} {t.tm_year % 100}")
        self.assertIn(log, expected)

    def test_rtc_force_year(self):
        base = self.config + """rtc : mc146818 {
    battery = 1
    ~osc_enable = 0
    force_year = YEAR
}
"""
        for year, binary, bcd in (("-1", 26, 0x26), ("00", 0, 0),
                                  ("78", 78, 0x78), ("_99", 99, 0x99)):
            with self.subTest(year=year):
                self.config = base.replace("YEAR", year)
                log = self.script("""COMMAND rtc.set(_18,_26)
LOG rtc.time
LOG rtc.value(_18)
COMMAND rtc.set(_22,2)
COMMAND rtc.set(_18,$26)
LOG rtc.time
SAVESTATE "year.ecats" """)
                self.assertIn(f"[rtc.time] 0 0 0 0 0 0 6 1 1 {binary}\n", log)
                self.assertIn(f"[rtc.value] 18: {binary}\n", log)
                expected = f"[rtc.time] 0 0 0 0 0 0 6 1 1 {bcd}\n"
                self.assertIn(expected, log)
                self.assertIn(expected, self.script("LOG rtc.time", "year.ecats"))
        for year in ("-2", "100"):
            self.put("computers/bad.cfg", base.replace("YEAR", year))
            self.cli("--config", "bad.cfg", error="force_year")

    def test_vm1_static(self):
        self.config = self.config.replace("vm2", "vm1").replace("_7700000", "_3000000")
        for opcode, clocks in (("020102", 8), ("021102", 18), ("010112", 26)):
            with self.subTest(opcode=opcode):
                # Execute 48 identical instructions in RAM without a loop branch.
                code = struct.pack("<H", int(opcode, 8)) * 48
                self.put("program.bin", code)
                log = self.script("""COMMAND ram.load("program.bin",001000)
COMMAND cpu.setreg(PC,001000)
COMMAND cpu.setreg(R1,004000)
COMMAND cpu.setreg(R2,006000)
COMMAND cpu.tstep(_24)
SAVESTATE "before.ecats"
COMMAND cpu.tstep(_24)
SAVESTATE "after.ecats"
LOG cpu.registers
LOG cpu.timeouts""")
                self.assertIn("PC=001140", log)
                self.assertIn("[cpu.timeouts] 0", log)
                before = self.state_counter("before.ecats", "timing_now")
                after = self.state_counter("after.ecats", "timing_now")
                self.assertEqual(after - before, 24 * clocks * 12)

    def test_platforms(self):
        self.put("computers/test.cfg", self.config)
        self.put("launch/platforms.cfg", """program : platform {
    names = бк0010 (11м) | bk11m | ёж | бк0011м + смк512 | БК0010
    bin = load.ecat
}
disk : platform {
    prefer = ANDOS | MKDOS
    img = load.ecat
}
""")
        # Give each archive member a different signature, then read the one
        # that actually reached RAM via the launch script's ${file}.
        choice = self.root / "choice.bin"
        self.put("launch/load.ecat", 'MACHINE "test.cfg"\nCOMMAND ram.load("${file}")\n'
                 f'COMMAND ram.save("{choice.as_posix()}",0,0)\nEXIT\n')

        def launch(platform, name, expected):
            if choice.exists():
                choice.unlink()
            error = expected if isinstance(expected, str) else None
            self.cli("--platform", platform, name, error=error)
            if error:
                self.assertFalse(choice.exists())
            else:
                self.assertEqual(choice.read_bytes(), bytes([expected]))

        self.put("one.bin", b"A")
        for name in ("  БК0010   (11М) ", "BK11M", "ЁЖ", "БК0011М\u00a0+ СМК512"):
            with self.subTest(alias=name):
                launch(name, "one.bin", 65)
        launch("БК0011", "one.bin", "Unknown platform")
        ambiguous = "The archive holds several programs"
        cases = (
            ("program", "1373-terra1.zip", ["readme.txt", "other.bin", "TERRA1.BIN"], 2),
            ("program", "3-BABY207_bin.zip", ["BABY207.bin", "BABY207.txt"], 0),
            ("program", "2048.zip", ["1.bin", "2048.bin"], 1),
            ("program", "5-game.zip", ["dir/", "../game.bin", "dir/game.bin"], 2),
            ("program", "9-krakout4661.zip", ["krakout.img"], "The archive holds no file"),
            ("program", "7-two.zip", ["a.bin", "b.bin"], ambiguous),
            ("disk", "10-sight4_by_CSI.zip",
             ["bins/a.bin", "disks/s4_CSIDOS.IMG", "disks/s4_andos.img", "disks/s4_MKDOS.IMG"], 2),
            ("disk", "11-eCSIt_demo_2022_by_CSI.zip", ["disk_CSIDOS/ECSIT.IMG", "disk_MKDOS/ECSIT.IMG"], 1),
            ("disk", "12-x.zip", ["a_ANDOS.img", "b_ANDOS.img", "c_MKDOS.img"], ambiguous),
            ("disk", "13-s4_mkdos.zip", ["s4_andos.img", "s4_mkdos.img"], 1),
        )
        for platform, name, members, expected in cases:
            with self.subTest(archive=name):
                with zipfile.ZipFile(self.root / name, "w") as archive:
                    for i, member in enumerate(members):
                        archive.writestr(member, bytes([i]))
                launch(platform, name, expected)

    def test_launch_scripts(self):
        # PLATFORM parses the entire file before running the first command.
        # Stop after MACHINE, so no third-party software or ROM is required.
        table = DEPLOY / "launch" / "platforms.cfg"
        shutil.copy(table, self.launch)
        self.put("computers/test.cfg", self.config)
        count = 0
        for platform, fields in blocks(table):
            for kind, name in fields:
                if kind in ("names", "prefer"):
                    continue
                with self.subTest(platform=platform, file=name, kind=kind):
                    count += 1
                    script = text(table.parent / name)
                    command = re.search(r'(?im)^[ \t]*MACHINE\s+(?:"([^"]+)"|(\S+)).*$', script)
                    self.assertIsNotNone(command)
                    machine = self.machines / (command[1] or command[2])
                    if machine.suffix.lower() == ".ext":
                        self.put(machine, "@extends test.cfg\n@version launch\n")
                    else:
                        self.put(machine, self.config)
                    self.put(self.launch / name, script[:command.end()] + "\nEXIT\n" + script[command.end():])
                    self.put("probe." + kind, b"x")
                    self.cli("--platform", platform, "probe." + kind)
        self.assertGreater(count, 0)

    def test_config_output(self):
        # Exercise the CLI resolver with the same relative paths as the
        # installation. Only descriptions are needed to apply the chains.
        source = DEPLOY / "computers"
        files = []
        for path in sorted(source.rglob("*")):
            if path.suffix.lower() in (".cfg", ".ext"):
                relative = path.relative_to(source)
                files.append(relative)
                target = self.machines / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(path, target)
        self.assertTrue(files)
        for name in files:
            with self.subTest(machine=name):
                printed = self.cli("--print-config", name.as_posix())
                self.assertIn("system {", printed)
                self.put("printed.cfg", printed)
                self.assertEqual(self.cli("--print-config", "printed.cfg"), printed)

    def test_extensions(self):
        self.put("computers/base.cfg", """system {
    version = base
}
cpu : i8080 {
    clock = 1000000
}
ram : ram {
    size = 64k
}
mapper : memory-mapper {
    @memory[$0000-$7FFF] = ram
    @memory[$8000-$FFFF] = ram
}
""")
        header = "@extends base.cfg\n@version variant\n"
        self.put("computers/edit.ext", header + """rom : rom {
    data = {$C3, $00, $00}
    size = 3 // a comment
}
@before ram
port : port { default = $12 }

port2 : port { default = 1 }
@before mapper:@memory[$8000-$FFFF] = ram
mapper:@memory[$8000-$8002] = rom {mode = r}
mapper:@memory[$8003-$8003] = port2 {mode = r}
mapper:@memory[$8003-$8003] = port2 {mode = w}
rom:size = 4
mapper:@memory[$F000-$F000] = port
""")
        printed = self.cli("--print-config", "edit.ext")
        self.assertEqual(re.findall(r"(?m)^(\w+).*\{$", printed),
                         "system cpu port port2 ram mapper rom".split())
        self.assertEqual([s.strip() for s in printed.splitlines() if "@memory" in s], [
            "@memory[$0000-$7FFF] = ram", "@memory[$8000-$8002] = rom {mode = r}",
            "@memory[$8003-$8003] = port2 {mode = r}", "@memory[$8003-$8003] = port2 {mode = w}",
            "@memory[$8000-$FFFF] = ram", "@memory[$F000-$F000] = port"])
        self.assertRegex(printed, r"rom : rom \{\s*data = \{\$C3, \$00, \$00\}\s*size = 4\s*\}")
        self.put("computers/printed.cfg", printed)
        self.assertEqual(self.cli("--print-config", "printed.cfg"), printed)
        misplaced = "@before must be followed by a device block or a mapper range"
        for edit, error in (
            ("ram : ram { size = 1k }", "The device already exists"),
            ("@before nothing\nx : port { default = 0 }", "No such device"),
            ("@before mapper:@memory[$1000-$1FFF]\nmapper:@memory[$1000-$1000] = ram", "No such property"),
            ("@before ram:size\nram:size = 1k", misplaced),
            ("@before cpu:clock\nmapper:@memory[$1000-$1000] = ram", misplaced),
            ("@before ram\n-cpu:clock", misplaced),
            ("@before ram", misplaced),
            ("@before ram\n@before cpu\nx : port { default = 0 }", misplaced),
            ("@before mapper:@memory[$0000-$7FFF]\nmapper:@memory[$8000-$FFFF] = ram",
             "This line is already in the base configuration"),
        ):
            with self.subTest(edit=edit):
                self.put("computers/bad.ext", header + edit + "\n")
                self.cli("--print-config", "bad.ext", error=error)

    def test_page_mapper_errors(self):
        self.put("bad.ecat", 'MACHINE "bad.cfg"\nEXIT\n')
        for params, error in (
            ("@page[-1] = ram", "Page index must be between 0 and 31"),
            ("@page[_32] = ram", "Page index must be between 0 and 31"),
            ("@page = ram", "Expected a page index"),
            ("pages = 0\n@page[0] = ram", "Page count must be between 1 and 32"),
            ("pages = _33\n@page[0] = ram", "Page count must be between 1 and 32"),
            ("@page[0] = cpu", "Expected a memory device"),
            ("@page[0] = missing", "Expected a memory device"),
            ("frame = 0\n@page[0] = ram", "Window size must be a positive power of two"),
            ("frame = _3k\n@page[0] = ram", "Window size must be a positive power of two"),
            ("frame = _128\n@page[0] = ram", "Page must hold a power of two windows"),
            ("frame = _128k\n@page[0] = ram", "Page must hold a power of two windows"),
            ("frame = _16k\n@page[0] = ram\n@page[1] = small", "Segmented pages must have the same size"),
            ("pages = 4", "No memory pages configured"),
        ):
            with self.subTest(params=params):
                self.put("computers/bad.cfg", self.config + "probe : page-mapper {\n"
                         + params + "\n}\nsmall : ram { size = _32k }\n")
                self.cli("--script", "bad.ecat", error=error)

    def test_cache_lifetime(self):
        cache = self.root / "ecat3-cache"
        self.put("computers/test.cfg", self.config)
        with zipfile.ZipFile(self.machines / "probe.ext.zip", "w") as archive:
            archive.writestr("probe.ext", """@extends test.cfg
@version cache
probe : rom {
    size = 1
    image = byte.bin {base64: Wg==}
}
""")

        def load():
            log = self.script("LOG probe.value(0)", "probe.ext.zip")
            self.assertIn("[probe.value] 90", log)

        load()
        # Reusing identical data must refresh both the directory and the file.
        unpacked, = (cache / "ext").iterdir()
        inline, = (cache / "inline").iterdir()
        now = time.time()
        for path in (unpacked, inline):
            os.utime(path, (now, now - 29 * 86400))
        load()
        for path in (unpacked, inline):
            self.assertGreater(path.stat().st_mtime, now - 86400)

        self.put(cache / "launch/старое/sub/file", b"old")
        self.put(cache / "launch/new/file", b"keep")
        expired = (unpacked, inline, cache / "launch/старое")
        for path in expired:
            os.utime(path, (now, now - 31 * 86400))
        self.script("LOG cpu.pc")
        for path in expired:
            self.assertFalse(path.exists(), path)
        self.assertEqual((cache / "launch/new/file").read_bytes(), b"keep")

    def test_cache_directory_link(self):
        old = self.root / "ecat3-cache/ext/old"
        old.mkdir(parents=True)
        self.put("outside/file", b"keep")
        try:
            (old / "link").symlink_to(self.root / "outside", target_is_directory=True)
        except (OSError, NotImplementedError) as exc:
            # Windows often allows junctions without the symlink privilege.
            if os.name != "nt" or subprocess.run(
                    ["cmd", "/d", "/c", "mklink", "/j", r"ecat3-cache\ext\old\link", "outside"],
                    cwd=self.root, capture_output=True).returncode:
                self.skipTest(f"Cannot create a directory link: {exc}")
        self.assertEqual((old / "link/file").read_bytes(), b"keep")
        os.utime(old, (1_000_000_000, 1_000_000_000))
        self.script("LOG cpu.pc")
        self.assertFalse(old.exists())
        self.assertEqual((self.root / "outside/file").read_bytes(), b"keep")

    def test_host_serial_unavailable(self):
        self.config += "line : dl11 {\n    port = ecat_missing_port\n}\n"
        log = self.script("LOG line.port\nLOG line.connected\nCOMMAND line.disconnect()")
        self.assertIn("[line.port] ecat_missing_port", log)
        self.assertIn("[line.connected] 0", log)

    def test_shift_restore(self):
        # The RK map forces the active-low Shift line for '='.
        before = self.script('KEYDOWN =\nLOG keyboard.shift\nSAVESTATE "shift.ecats"')
        self.assertIn("[keyboard.shift] 0", before)
        after = self.script("""LOG keyboard.shift
LOG keyboard.count
KEYDOWN shift
KEYDOWN @
LOG keyboard.shift
KEYUP @
LOG keyboard.shift
KEYUP shift
LOG keyboard.shift""", "shift.ecats")
        self.assertIn("[keyboard.count] 0", after)
        self.assertEqual(re.findall(r"\[keyboard.shift\] (\d+)", after), ["1", "1", "0", "1"])

    def test_state_archive(self):
        # A RAM device starts at 5A after reset. Missing bytes after a '*'
        # cannot silently pass by happening to be zero already.
        mixed = bytearray(4096)
        mixed[:64] = bytes(range(64))
        mixed[3000:3100] = bytes(i & 255 for i in range(3000, 3100))
        samples = {
            "zero": bytes(4096), "ones": b"\xff" * 4096, "gap": mixed,
            "odd": bytes((i * 7) & 255 for i in range(1000)),
            "digits": bytes(range(256)), "fold": bytes(65536),
        }
        save, restore = [], []
        for device, data in samples.items():
            self.config += f"{device} : ram {{\n    size = _{len(data)}\n    fill = $5A\n}}\n"
            self.put(device + ".bin", data)
            save.append(f'COMMAND {device}.load("{device}.bin")')
            restore.append(f'COMMAND {device}.save("{device}.out")')

        # StateBundle collects the files named by a configuration. Check the
        # writer independently with zipfile, then open the same zip in eCat3.
        files = {"files/empty.txt": b"", "files/a.txt": b"x", "rom/monitor.rom": bytes(4096),
                 "files/disk.raw": bytes(((i * 1103515245 + 12345) >> 16) & 255 for i in range(8192))}
        props = ""
        for i, (member, data) in enumerate(files.items()):
            filename = Path(member).name
            self.put(self.machines / filename, data)
            props += f"    dependency{i} = {filename}\n"
        self.config = self.config.replace("system {\n", "system {\n" + props)
        save.append('SAVESTATE "state.ecats.zip"')
        self.script("\n".join(save))
        with zipfile.ZipFile(self.root / "state.ecats.zip") as archive:
            self.assertIsNone(archive.testzip())
            self.assertCountEqual(archive.namelist(), ["state.ecats", "files/rk.kbd", *files])
            for member, data in files.items():
                self.assertEqual(archive.read(member), data, member)
            state = archive.read("state.ecats").decode().split("@state ")[1]
            dump = re.search(r"fold : ram \{.*?\bdata = \{hex:\n([^}]+)", state, re.S)
            self.assertIsNotNone(dump)
            lines = dump[1].strip().splitlines()
            self.assertIn("*", [line.strip() for line in lines])
            self.assertLessEqual(len(lines), 4)

        for member in files:
            (self.machines / Path(member).name).unlink()
        self.script("\n".join(restore), "state.ecats.zip")
        for device, data in samples.items():
            self.assertEqual((self.root / (device + ".out")).read_bytes(), data, device)
        # No source files remain. Compare what the emulator extracted with
        # the original samples, including the empty member.
        for member, data in files.items():
            extracted = list(self.root.rglob(member))
            self.assertEqual(len(extracted), 1, member)
            self.assertEqual(extracted[0].read_bytes(), data, member)

    def test_word_dump(self):
        # KCGD VRAM uses the 16-bit form of the state codec. Read all 256
        # words back through its public device interface.
        self.config += """kcgd : kcgd {
    image_d61 = kcgd_d61.bin
    image_d62 = kcgd_d62.bin
    image_d63 = kcgd_d63.bin
}
"""
        for n in (61, 62, 63):
            shutil.copy(DEPLOY / "computers" / "dvk" / "files" / f"kcgd_d{n}.bin", self.machines)
        words = struct.unpack("<256H", bytes(range(256)) * 2)
        commands = []
        for start in range(0, len(words), 16):
            values = ",".join(f"_{w}" for w in words[start:start + 16])
            commands.append(f"COMMAND kcgd.set16(_{2 * start},{values})")
        commands.append('SAVESTATE "words.ecats.zip"')
        self.script("\n".join(commands))
        with zipfile.ZipFile(self.root / "words.ecats.zip") as archive:
            self.assertRegex(archive.read("words.ecats").decode(), r"vram = \{hex:\s+0+: 0100 0302 0504")
        log = self.script("LOG kcgd.value16(0,_511)", "words.ecats.zip")
        self.assertEqual(tuple(map(int, log.split(":")[1].split())), words)

    def test_bk_ay_state(self):
        shutil.copytree(DEPLOY / "computers" / "bk", self.machines / "bk")
        shutil.copy(DEPLOY / "data" / "koi8.chr", self.root / "data")
        # Save between the address and data cycles of the second chip.
        self.script("""COMMAND sound-card.plug(ts-ay1)
COMMAND mapper.set16(177714,177775)
COMMAND mapper.set(177714,376)
COMMAND mapper.set16(177714,1)
COMMAND mapper.set16(177714,177773)
SAVESTATE "ay.ecats.zip"
""", "bk/BK-0011M.cfg")
        # An odd byte must not bring the second chip into the mix.
        log = self.script("""LOG sound-card.device
LOG ts-ay1.selected
LOG ts-ay2.selected
LOG ts-ay1.register
LOG ts-ay2.register
LOG sound.mixed
COMMAND mapper.set(177715,0)
LOG sound.mixed
COMMAND mapper.set(177714,252)
LOG ts-ay1.regs(2,4)
LOG ts-ay2.regs(2,4)
LOG sound.mixed
RESET
LOG ts-ay1.selected
LOG ts-ay2.selected
LOG sound.mixed""", "ay.ecats.zip")
        self.assertEqual(log.strip(), """[sound-card.device] ts-ay1
[ts-ay1.selected] 0
[ts-ay2.selected] 1
[ts-ay1.register] 2
[ts-ay2.register] 4
[sound.mixed] ts-ay1
[sound.mixed] ts-ay1
[ts-ay1.regs] 2: 1 0 0
[ts-ay2.regs] 2: 0 0 85
[sound.mixed] ts-ay1 ts-ay2
[ts-ay1.selected] 1
[ts-ay2.selected] 0
[sound.mixed] ts-ay1""")

    def prepare_dvk1(self):
        shutil.copytree(DEPLOY / "computers" / "dvk", self.machines / "dvk")
        for name in ("15vvv.keys", "15vvv.map", "koi8.chr"):
            shutil.copy(DEPLOY / "data" / name, self.root / "data")

    def test_ie15_snow_state(self):
        self.prepare_dvk1()
        self.put("computers/line.ext", """@extends dvk/DVK-1.cfg
@version line
ie15-rom:image = line.rom
""")
        finish = """LOG ie15-io.snow
COMMAND ie15-cpu.tstep(_200)
LOG ie15-io.snow"""
        expected = "[ie15-io.snow] 0\n[ie15-io.snow] 1"
        # Loop with video enabled or disabled, then switch to the other
        # loop partway through a glyph line. Save just after the switch.
        for first, second in ((0xC8, 0xC0), (0xC0, 0xC8)):
            with self.subTest(first=first):
                rom = bytes((first, 0x10, 0, second, 0x10, 3))
                self.put("computers/line.rom", rom.ljust(4096, b"\0"))
                live = self.script("""COMMAND ie15-cpu.pause()
COMMAND ie15-cpu.tstep(_4441)
COMMAND ie15-cpu.setreg(PC,3)
COMMAND ie15-cpu.tstep(1)
SAVESTATE "line.ecats.zip"
""" + finish, "line.ext")
                self.assertEqual(live.strip(), expected)
                restored = self.script("COMMAND ie15-cpu.pause()\n" + finish, "line.ecats.zip")
                self.assertEqual(restored.strip(), expected)

    def test_ie15_vram_errors(self):
        self.prepare_dvk1()
        self.put("bad.ecat", 'MACHINE "bad.ext"\nEXIT\n')
        # The extra display registers its write callback after ie15-io loads.
        for edits in (
            "@before ie15-io\nalt : rom { size = _4k }\nie15-io:vram = alt",
            "ie15-vram:size = _4095",
            "ie15-io:vram = cpu",
            """watch : orion-128-display {
    mode = sel1
    screen = sel2
    rmain = ie15-vram
    color = ram
}""",
        ):
            with self.subTest(edits=edits):
                self.put("computers/bad.ext", "@extends dvk/DVK-1.cfg\n@version bad\n"
                         + edits + "\n")
                self.cli("--script", "bad.ecat",
                         error="Expected at least 4 KiB of video RAM without access callbacks")

    def test_argo_tape_state(self):
        shutil.copytree(DEPLOY / "computers" / "unior", self.machines / "unior")
        shutil.copy(DEPLOY / "software" / "unior" / "argo.a.bt", self.machines / "unior")
        self.put("blank.tap", b"")
        tap = (TESTS / "expected" / "work-argo-zx-save.tap").read_bytes()
        tzx = (TESTS / "files" / "zx-test.tzx").read_bytes()
        self.put("source.tzx", tzx)

        # Reuse the guest SAVE routine and its timing from work-argo-zx.
        zx = text(TESTS / "scripts" / "work-argo-zx.ecat")
        start = zx.index("\n", zx.index("zx-blank.tap")) + 1
        stop = zx.index("\n", zx.index("COMMAND tape.record(0)", start))
        record = zx[start:stop]
        self.put("record.ecat", f"""MACHINE "unior/Argo.cfg"
WAIT 1500
COMMAND memcfg.set($00,$D8)
COMMAND tape.load("blank.tap")
{record}
LOG tape.records
SAVESTATE "before.ecats.zip"
COMMAND tape.save("export.tap")
LOG tape.records
SAVESTATE "after.ecats.zip"
COMMAND tape.load("source.tzx")
COMMAND tape.save("converted.tap")
SAVESTATE "original.ecats.zip"
{record}
COMMAND tape.save("overwrite.tap")
SAVESTATE "overwrite.ecats.zip"
EXIT
""")
        self.cli("--script", "record.ecat")
        log = text(next(self.root.glob("record-*.log")))
        self.assertNotIn("ERROR line", log)
        self.assertIn("[tape.records] $0001\n[tape.records] $0001", log)
        self.assertEqual((self.root / "export.tap").read_bytes(), tap)
        self.assertEqual((self.root / "overwrite.tap").read_bytes(), tap)
        self.assertEqual((self.root / "converted.tap").read_bytes(),
                         (TESTS / "files" / "zx-test.tap").read_bytes())

        for name, image, count, pending in (
            ("before", tap, 1, len(tap)), ("after", tap, 1, 0),
            ("original", tzx, 2, 0), ("overwrite", tap, 1, 0),
        ):
            with self.subTest(snapshot=name):
                state = name + ".ecats.zip"
                with zipfile.ZipFile(self.root / state) as archive:
                    self.assertEqual(archive.read("media/tape.tap"), image)
                log = self.script(f"""LOG tape.records
LOG tape.recorded
SAVESTATE "{name}-copy.ecats.zip" """, state)
                self.assertEqual(log.splitlines(), [f"[tape.records] {count}", f"[tape.recorded] {pending}"])
                with zipfile.ZipFile(self.root / (name + "-copy.ecats.zip")) as archive:
                    self.assertEqual(archive.read("media/tape.tap"), image)

        self.script('COMMAND tape.save("again.tap")', "after-copy.ecats.zip")
        self.assertEqual((self.root / "again.tap").read_bytes(), tap)

        # An open failure must keep the recording available for another attempt.
        log = self.script("""COMMAND tape.save("missing/out.tap")
LOG tape.recorded
COMMAND tape.save("retry.tap")
LOG tape.recorded""", "before.ecats.zip")
        self.assertIn("Unable to save file!", log)
        self.assertEqual(log.splitlines()[1:], [f"[tape.recorded] {len(tap)}", "[tape.recorded] 0"])
        self.assertEqual((self.root / "retry.tap").read_bytes(), tap)

    def test_zx_tape(self):
        self.config = (self.config.replace("1801vm2", "i8080").replace("_7700000", "_3500000")
                       .replace("    @memory", "    @port[$10] = pin\n    @memory"))
        self.config += """pin : port {
    size = _8
    default = 0
}
tape : taperecorder {
    encoding = unior
    baudrate = _2400
    ~input = pin.value[0]
}
"""
        self.put("blank.tap", b"")
        for block in (b"\0" + bytes(range(0x20, 0x31)), b"\xff" + bytes(range(256)),
                      b"\xff" + bytes(31) + b"\xff" * 32):
            tap = struct.pack("<H", len(block)) + block
            self.put("source.tap", tap)
            pilot = 8063 if block[0] < 128 else 3223
            # Ask for one extra pulse to catch a waveform that never ends.
            count = pilot + 2 + len(block) * 16
            log = self.script('COMMAND tape.load("source.tap","zx:tap;data")\n'
                              f'LOG tape.pulses(0,_{count})')
            pulses = list(map(int, log.split()[1:]))
            self.assertEqual(len(pulses), count)
            self.assertEqual(pulses[:pilot], [2168] * pilot)
            self.assertEqual(pulses[pilot:pilot + 2], [667, 735])
            for stretch in (False, True):
                with self.subTest(size=len(block), stretch=stretch):
                    lengths = [v + v // 3 if stretch and i % 3 == 0 else v
                               for i, v in enumerate(pulses, 1)]
                    self.record_zx(lengths)
                    self.assertEqual((self.root / "got.tap").read_bytes(), tap)

    def record_zx(self, lengths):
        # 8080 guest. OUT 10h starts the first interval. Each RET dispatches
        # to the delay for the next half-period via a table of stack words.
        # OUT (10), RET (10), padding, CMA (4) add up to the exact length.
        code = bytearray([0xD3, 0x10, 0xC9])
        delays = {}
        for ticks in sorted(set(lengths)):
            delays[ticks] = len(code)
            remaining = ticks - 24
            inx = remaining % 4               # INX D = 5 clocks, NOP = 4
            code.extend(b"\x13" * inx + b"\0" * ((remaining - 5 * inx) // 4))
            code.extend(b"\x2f\xd3\x10\xc9")  # CMA / OUT 10h / RET
        self.assertLess(len(code), 0x3000)
        self.put("code.bin", code)
        self.put("chain.bin", b"".join(struct.pack("<H", delays[n]) for n in lengths) + b"\x00\x30")
        recorded = self.root / "got.tap"
        if recorded.exists():
            recorded.unlink()
        log = self.script("""COMMAND tape.load("blank.tap","zx:tap;data")
COMMAND ram.load("code.bin")
COMMAND ram.load("chain.bin",$4000)
COMMAND cpu.setreg(PC,0)
COMMAND cpu.setreg(SP,$4000)
COMMAND cpu.setreg(A,1)
COMMAND tape.record(1)
COMMAND cpu.until($3000)
COMMAND tape.record(0)
LOG tape.writes
COMMAND tape.save("got.tap")
SAVESTATE "end.ecats" """)
        self.assertIn("[tape.writes] 1", log)
        self.assertEqual(self.state_counter("end.ecats", "clock"), sum(lengths) + 20)

    def test_vm1806_invalid_config(self):
        self.put("bad.ecat", 'MACHINE "bad.cfg"\nEXIT\n')
        requires = "timing = vm1806 requires 1801vm2 with bus_sync = 1"
        for cpu, timing, sync, error in (
                ("1801vm2", "vm1806", None, requires),
                ("1801vm2", "vm1806", 0, requires),
                ("1801vm1", "vm1806", 1, requires),
                ("1801vm3", "vm1806", 1, requires),
                ("km1811vm1", "vm1806", 1, requires),
                ("1801vm2", "legacy", 1, "bus_sync requires"),
                ("1801vm1", "vm2", 1, "bus_sync requires"),
                ("1801vm2", "vm1806x", 1, "Unknown timing")):
            with self.subTest(cpu=cpu, timing=timing, sync=sync):
                cfg = self.config.replace("1801vm2", cpu)
                options = f"timing = {timing}"
                if sync is not None:
                    options += f"\n    bus_sync = {sync}"
                self.put("computers/bad.cfg", cfg.replace("timing = vm2", options))
                self.cli("--script", "bad.ecat", error=error)

    def test_vm1806_profile(self):
        # No SEL on this board. Save after MOV with INC already prefetched.
        base = self.config.replace("timing = vm2", "bus_sync = 1\n    timing = PROFILE")
        step = """COMMAND cpu.tstep(1)
LOG cpu.vm1806
LOG cpu.sel_present
LOG cpu.registers
LOG cpu.bus_accesses
LOG cpu.bus_clocks"""
        for profile, other, flag in (("vm2", "vm1806", 0), ("vm1806", "vm2", 1)):
            with self.subTest(profile=profile):
                self.config = base.replace("PROFILE", profile)
                log = self.script("""COMMAND ram.set16(001000,012700,01234,005200,000777)
COMMAND cpu.setreg(PC,001000)
COMMAND cpu.tstep(1)
SAVESTATE "cpu.ecats"
""" + step)
                self.assertIn(f"[cpu.vm1806] {flag}\n[cpu.sel_present] 0", log)
                self.assertIn("R0=001235", log)
                self.assertIn("PC=001006", log)
                # A fresh process must use the embedded configuration.
                self.put("computers/test.cfg", base.replace("PROFILE", other))
                self.assertEqual(log, self.script(step, "cpu.ecats"))

    def test_vm1806_ash_state(self):
        # Both sequential opcodes survive the shift. MOV PC,R3 sees
        # the new PC even though the opcode itself comes from 1004.
        self.config = self.config.replace("timing = vm2", "bus_sync = 1\n    timing = vm1806")
        for steps in (1, 2):
            with self.subTest(steps=steps):
                tail = f"""COMMAND cpu.tstep({3 - steps})
LOG cpu.registers
LOG cpu.bus_accesses
LOG cpu.bus_clocks"""
                log = self.script(f"""COMMAND ram.set16(001000,072702,005201,010703)
COMMAND ram.set16(002004,000777)
COMMAND cpu.setreg(R2,1)
COMMAND cpu.setreg(PC,001000)
COMMAND cpu.tstep({steps})
SAVESTATE "ash.ecats"
""" + tail)
                self.assertIn("R1=000001 R2=000001 R3=002004", log)
                self.assertIn("PC=002004", log)
                self.assertEqual(log, self.script(tail, "ash.ecats"))

    def test_vm1806_mul_state(self):
        # The accepted INC, the MOV at the high word (zero), then the
        # low word as the PC read by MOV. Zero must survive the snapshot.
        self.config = self.config.replace("timing = vm2", "bus_sync = 1\n    timing = vm1806")
        tail = """COMMAND cpu.tstep(2)
LOG cpu.registers
LOG cpu.bus_accesses
LOG cpu.bus_clocks"""
        log = self.script("""COMMAND ram.set16(001000,070702,005201,005301)
COMMAND ram.set16(0,010703)
COMMAND ram.set16(002004,000777)
COMMAND cpu.setreg(R2,2)
COMMAND cpu.setreg(PC,001000)
COMMAND cpu.tstep(1)
SAVESTATE "mul.ecats"
""" + tail)
        self.assertIn("R1=000001 R2=000002 R3=002004", log)
        self.assertIn("PC=002004", log)
        self.assertEqual(log, self.script(tail, "mul.ecats"))

    def vm2(self, holes=(), no_reply=False):
        # SEL=0 boots in USER with the zeroed vector. For a HALT start
        # the caller writes a new vector and pulses DCLO via ctrl.
        config = text(TESTS / "files" / "cpu-static.cfg")
        config = config.replace("timing = vm2", f"""timing = legacy
    sel = 0
    virq_no_reply = {int(no_reply)}
    ~dclo = !ctrl.value[1]
    ~virq = !ctrl.value[0]
    ~vector = vector.value""")
        # Distinct banks detect fetching a vector before switching maps.
        ranges = ["~config[0] = cpu.halt_mode"]
        for bit, bank in enumerate(("ram", "console")):
            start = 0
            for address in sorted(holes):
                # Only reads time out. The trap frame can still be written
                # over a failed RTI stack read.
                if start < address:
                    ranges.append(f"@memory[{bit}:1][{start:06o}-{address-1:06o}] = {bank}[{start:06o}]")
                ranges.append(f"@memory[{bit}:1][{address:06o}-{address+1:06o}] = {bank}[{address:06o}]"
                              " {mode = w, strict = 1}")
                start = address + 2
            ranges.append(f"@memory[{bit}:1][{start:06o}-177777] = {bank}[{start:06o}]")
        self.config = config.replace("@memory[000000-177777] = ram", "\n    ".join(ranges))
        self.config += """console : ram {
    size = _64k
    fill = 0
}
ctrl : port {
    size = _16
    default = 0
}
vector : port {
    size = _16
    default = 0
}
"""

    @staticmethod
    def boot(halt):
        if not halt:
            return ""
        return """COMMAND console.set16(0,01400,0600)
COMMAND console.set16(01400,240,240)
COMMAND ctrl.set16(0,2)
COMMAND ctrl.set16(0,0)
COMMAND cpu.tstep(1)
COMMAND cpu.setreg(PSW,0)
"""

    def test_vm2_addressing(self):
        # JMP, SWAB, JSR, CLR, INC, SXT, MTPS, MFPS, MOV, CMP and EIS.
        ops = (0o100, 0o300, 0o4500, 0o5000, 0o5200, 0o6700, 0o106400, 0o106700,
               0o10000, 0o20000, 0o70000, 0o71000, 0o72000, 0o73000, 0o74000)
        # @(R2)+, @-(R2), X(R2), @X(R2) missing displacement or pointer.
        for mode, hole in ((3, 0o4000), (5, 0o3776), (6, 0o2002), (7, 0o2002), (7, 0o4006)):
            for fault in (False, True):
                self.vm2([hole] if fault else [])
                commands = []
                for op in ops:
                    commands.append(f"""COMMAND ram.set16(4,02200,0)
COMMAND ram.set16(02000,{op | mode << 3 | 2:06o},6)
COMMAND ram.set16(03776,06000,06000)
COMMAND ram.set16(04006,06000)
COMMAND ram.set16(06000,7)
COMMAND ram.set16(07774,0,0)
COMMAND cpu.setreg(R0,1)
COMMAND cpu.setreg(R2,04000)
COMMAND cpu.setreg(R5,012345)
COMMAND cpu.setreg(SP,010000)
COMMAND cpu.setreg(PC,02000)
COMMAND cpu.setreg(PSW,013)
COMMAND cpu.tstep(1)
LOG cpu.registers
LOG cpu.traps
LOG cpu.trap_vector
LOG cpu.timeouts
LOG ram.value16(07774,07777)
LOG ram.value16(04006)
LOG ram.value16(06000)""")
                lines = self.script("\n".join(commands)).splitlines()
                self.assertEqual(len(lines), len(ops) * 7)
                for i, op in enumerate(ops):
                    with self.subTest(op=oct(op), mode=mode, hole=oct(hole), fault=fault):
                        regs, traps, vector, timeouts, stack, indexed, indirect = lines[i*7:i*7+7]
                        self.assertEqual(traps, f"[cpu.traps] {i+1 if fault else 0}")
                        self.assertEqual(timeouts, f"[cpu.timeouts] {i+1 if fault else 0}")
                        link = 0o2002 if mode < 6 else 0o2004
                        if fault:
                            self.assertEqual(vector, "[cpu.trap_vector] 4")
                            self.assertIn("R5=012345 SP=007774 PC=002200", regs)
                            self.assertEqual(stack.split(": ")[1], f"{link} 11")
                            self.assertEqual(indirect.split(": ")[1], "7")
                        else:
                            if op in (0o100, 0o4500):
                                self.assertIn("PC=004006" if mode == 6 else "PC=006000", regs)
                            if op == 0o4500:
                                self.assertIn(f"R5={link:06o}", regs)
                                self.assertEqual(stack.split(": ")[1], f"0 {0o12345}")
                            if op == 0o6700:
                                self.assertEqual((indexed if mode == 6 else indirect).split(": ")[1], "65535")
                                self.assertIn("PSW=000011", regs)

    def test_vm2_reserved(self):
        self.vm2()
        log = self.script("\n".join(f"""COMMAND ram.set16(010,02200,0)
COMMAND ram.set16(01000,{op:06o})
COMMAND ram.set16(07774,0,0)
COMMAND cpu.setreg(PC,01000)
COMMAND cpu.setreg(SP,010000)
COMMAND cpu.setreg(PSW,0)
COMMAND cpu.tstep(1)
LOG cpu.registers
LOG cpu.trap_vector
LOG ram.value16(07774,07777)""" for op in range(0o6500, 0o6700)))
        lines = log.splitlines()
        self.assertEqual(len(lines), 128 * 3)
        for i in range(128):
            with self.subTest(op=oct(0o6500 + i)):
                regs, vector, stack = lines[3*i:3*i+3]
                self.assertIn("SP=007774 PC=002200", regs)
                self.assertEqual(vector, "[cpu.trap_vector] 8")
                self.assertEqual(stack.split(": ")[1], f"{0o1002} 0")

    def test_vm2_sources(self):
        for op, hole in (("023021", 0o4000), ("127021", 0o1002)):
            self.vm2([hole])
            log = self.script(f"""COMMAND ram.set16(4,02200,0)
COMMAND ram.set16(01000,{op})
COMMAND cpu.setreg(R0,04000)
COMMAND cpu.setreg(R1,06000)
COMMAND cpu.setreg(PC,01000)
COMMAND cpu.setreg(SP,010000)
COMMAND cpu.tstep(1)
LOG cpu.registers
LOG cpu.trap_vector""")
            self.assertIn("R1=006000", log)
            self.assertIn("PC=002200", log)
            self.assertIn("[cpu.trap_vector] 4", log)

        for fault in (False, True):
            self.vm2([0o160000] if fault else [])
            log = self.script("""COMMAND ram.set16(4,01070,0)
COMMAND ram.set16(01000,011414)
COMMAND cpu.setreg(R4,0160000)
COMMAND cpu.setreg(PC,01000)
COMMAND cpu.setreg(SP,010000)
COMMAND cpu.tstep(1)
LOG cpu.registers
SAVESTATE "mov.ecats" """)
            self.assertIn("PC=001070" if fault else "PC=001002", log)
            self.assertEqual(self.state_counter("mov.ecats", "clock"), 82 if fault else 39)

    def test_vm2_return(self):
        for op in (2, 6):  # RTI, RTT
            for halt in (False, True):
                for fault in (0, 0o4000, 0o4002):
                    with self.subTest(op=op, halt=halt, fault=oct(fault)):
                        self.vm2([fault] if fault else [])
                        bank = "console" if halt else "ram"
                        log = self.script(self.boot(halt) + f"""COMMAND {bank}.set16(4,03000,{"0600" if halt else "0"})
COMMAND {bank}.set16(01000,{op})
COMMAND {bank}.set16(04000,0162000,{"0" if halt else "0600"})
COMMAND cpu.setreg(SP,04000)
COMMAND cpu.setreg(PC,01000)
COMMAND cpu.tstep(1)
LOG cpu.registers
LOG cpu.halt_mode
LOG cpu.cpc
LOG cpu.cpsw
LOG cpu.trap_vector
LOG ram.value16(03776,04003)""")
                        self.assertIn(f"[cpu.halt_mode] {int(halt if fault else not halt)}", log)
                        if not fault:
                            self.assertIn("SP=004004 PC=162000", log)
                            continue
                        self.assertIn("PC=003000", log)
                        self.assertIn("[cpu.trap_vector] 4", log)
                        saved = 0o1002 if fault == 0o4000 else 0o162000
                        if halt:
                            self.assertIn(f"[cpu.cpc] {saved}\n", log)
                            self.assertIn(f"[cpu.cpsw] {0o400}\n", log)
                        else:
                            stack = log.split(": ")[1].split()
                            index = (fault - 0o4000) // 2
                            self.assertIn(f"SP={fault-2:06o}", log)
                            self.assertEqual(stack[index:index+2], [str(saved), "0"])

    def test_vm2_double_timeout(self):
        self.vm2([0o6000, 0o2200])
        for halt in (False, True):
            with self.subTest(halt=halt):
                bank = "console" if halt else "ram"
                log = self.script(self.boot(halt) + f"""COMMAND {bank}.set16(4,02200,{"0600" if halt else "0"})
COMMAND console.set16(0174,03000,0600)
COMMAND {bank}.set16(01000,005737,06000)
COMMAND cpu.setreg(SP,010000)
COMMAND cpu.setreg(PC,01000)
COMMAND cpu.tstep(1)
LOG cpu.registers
LOG cpu.trap_vector
LOG cpu.halt_mode
SAVESTATE "pending.ecats.zip" """)
                sp = "010000" if halt else "007774"
                self.assertIn(f"SP={sp} PC=002200", log)
                self.assertIn("[cpu.trap_vector] 4", log)
                self.assertIn(f"[cpu.halt_mode] {int(halt)}", log)
                with zipfile.ZipFile(self.root / "pending.ecats.zip") as archive:
                    self.assertIn(b"vm2_timeout = 1", archive.read("pending.ecats"))
                log = self.script("""COMMAND cpu.tstep(1)
LOG cpu.trap_vector
LOG cpu.halt_mode
LOG cpu.registers""", "pending.ecats.zip")
                self.assertIn(f"[cpu.trap_vector] {0o174}", log)
                self.assertIn("[cpu.halt_mode] 1", log)
                self.assertIn(f"SP={sp} PC=003000", log)

    def test_vm2_iako_timing(self):
        # Two identical instruction boundaries, except for the IAKO reply.
        # VIRQ has already been sampled. The bus is idle, so start and s0
        # are at the first odd CLC at or after "now" (12 ticks per CLC).
        elapsed = [[], []]
        for missing in (0, 1):
            self.vm2(no_reply=missing)
            self.config = self.config.replace("timing = legacy", "timing = vm2").replace("_7700000", "_8000000")
            self.script("""COMMAND ram.set16(0,02000,0)
COMMAND console.set16(0274,02000,0600)
COMMAND cpu.setreg(SP,010000)
COMMAND cpu.setreg(PC,01002)
COMMAND cpu.setreg(PSW,0)
COMMAND ctrl.set16(0,1)
SAVESTATE "idle.ecats" """)
            base = text(self.root / "idle.ecats")
            for phase in range(16):
                state = base
                for key, old, new in (("irq_seen", "&000000", "&000004"),
                                      ("clock", "_0", f"_{phase}"),
                                      ("timing_now", "_0", f"_{phase * 12}"),
                                      ("timing_start", "_12", f"_{(phase | 1) * 12}"),
                                      ("timing_s0", "_12", f"_{(phase | 1) * 12}")):
                    before = f"\t{key} = {old}\n"
                    self.assertEqual(state.count(before), 1, key)
                    state = state.replace(before, f"\t{key} = {new}\n")
                self.put("phase.ecats", state)
                log = self.script("""LOG cpu.bus_clocks
COMMAND cpu.tstep(1)
LOG cpu.bus_clocks
LOG cpu.iako_count
LOG cpu.iako_timeouts
LOG cpu.registers""", "phase.ecats")
                before, after = re.findall(r"\[cpu\.bus_clocks\] (\d+) 0 (\d+) 0", log)
                self.assertEqual(before, (str(phase), str(phase | 1)))
                self.assertIn(f"[cpu.iako_count] 1\n[cpu.iako_timeouts] {missing}", log)
                self.assertIn("SP=007774 PC=002000", log)
                elapsed[missing].append(int(after[0]) - phase)
        for phase, (reply, timeout) in enumerate(zip(*elapsed)):
            self.assertGreater(reply, 0)
            self.assertEqual(timeout - reply, 128 - 7, f"IAKO phase {phase}")

    def test_vm2_iako(self):
        for missing in (False, True):
            self.vm2(no_reply=missing)
            # First NOP completes before VIRQ. The unanswered path leaves
            # the line up for another three NOPs, dispatches via STEP and
            # returns through the one USER frame with RTI.
            commands = """COMMAND ram.set16(0,03000,0)
COMMAND console.set16(0274,02000,0600)
COMMAND ram.set16(01000,240,240)
COMMAND console.set16(02000,240,240,240,012700,04000,032,005000,034,016)
COMMAND ram.set16(04000,2)
COMMAND cpu.setreg(SP,010000)
COMMAND cpu.setreg(PC,01000)
COMMAND cpu.setreg(PSW,0)
COMMAND ctrl.set16(0,1)
COMMAND cpu.tstep(1)
LOG cpu.iako_count
COMMAND cpu.tstep(1)
LOG cpu.iako_count
LOG cpu.iako_timeouts
LOG cpu.registers
LOG cpu.halt_mode
LOG cpu.psw
LOG cpu.cpc
LOG cpu.cpsw
LOG ram.value16(07774,07777)"""
            if missing:
                commands += """
COMMAND cpu.tstep(3)
LOG cpu.iako_count
LOG cpu.registers
COMMAND ctrl.set16(0,0)
COMMAND cpu.tstep(6)
LOG cpu.registers
LOG cpu.halt_mode
COMMAND cpu.tstep(1)
LOG cpu.iako_count"""
            log = self.script(commands)
            self.assertEqual(re.findall(r"\[cpu.iako_count\] (\d+)", log),
                             ["0", "1", "1", "1"] if missing else ["0", "1"])
            self.assertIn(f"[cpu.iako_timeouts] {int(missing)}", log)
            self.assertIn(f"[ram.value16] {0o7774}: {0o1002} 0", log)
            if missing:
                self.assertIn("SP=007774 PC=002000", log)
                self.assertIn(f"[cpu.halt_mode] 1\n[cpu.psw] {0o600}", log)
                self.assertIn(f"[cpu.cpc] {0o1002}\n[cpu.cpsw] 0", log)
                self.assertIn("SP=007774 PC=002006", log)
                self.assertIn("SP=010000 PC=001002 PSW=000000\n[cpu.halt_mode] 0", log)
            else:
                self.assertIn("SP=007774 PC=003000", log)
                self.assertIn("[cpu.halt_mode] 0", log)

    def test_vm2_held_irq(self):
        self.vm2(no_reply=True)
        log = self.script("""COMMAND console.set16(0274,02000,0600)
COMMAND ram.set16(01000,1,240)
COMMAND cpu.setreg(SP,010000)
COMMAND cpu.setreg(PC,01000)
COMMAND cpu.setreg(PSW,0200)
COMMAND vector.set16(0,01234)
COMMAND ctrl.set16(0,1)
COMMAND cpu.tstep(2)
LOG cpu.iako_count
LOG cpu.registers
SAVESTATE "masked.ecats.zip" """)
        self.assertIn("[cpu.iako_count] 0", log)
        log = self.script("""COMMAND cpu.setreg(PSW,0)
COMMAND cpu.tstep(1)
LOG cpu.iako_count
LOG cpu.iako_timeouts
LOG cpu.registers""", "masked.ecats.zip")
        self.assertIn("[cpu.iako_count] 1\n[cpu.iako_timeouts] 1", log)
        self.assertIn("SP=007774 PC=002000", log)

    def test_vm2_reset(self):
        self.vm2()
        # RESET generates INIT. DCLO then restarts via the vector at 0.
        log = self.script("""COMMAND console.set16(0,01000,0600)
COMMAND console.set16(01000,0777)
COMMAND ram.set16(01200,5)
COMMAND ram.set16(04000,065432)
COMMAND cpu.setreg(R0,012345)
COMMAND cpu.setreg(PC,01200)
COMMAND cpu.tstep(1)
LOG cpu.registers
LOG cpu.halt_mode
LOG ram.value16(04000)
COMMAND ctrl.set16(0,2)
COMMAND ctrl.set16(0,0)
COMMAND cpu.tstep(1)
LOG cpu.registers
LOG cpu.halt_mode
LOG cpu.psw
LOG ram.value16(04000)""")
        self.assertIn("R0=012345", log.splitlines()[0])
        self.assertIn("PC=001202 PSW=000000\n[cpu.halt_mode] 0", log)
        self.assertIn(f"PC=001000 PSW=000200\n[cpu.halt_mode] 1\n[cpu.psw] {0o600}", log)
        self.assertEqual(log.count(f"[ram.value16] {0o4000}: {0o65432}"), 2)


if __name__ == "__main__":
    import argparse

    parser = argparse.ArgumentParser(description="Run script and CLI checks with eCat3-headless")
    parser.add_argument("--exe", type=Path, required=True)
    args, selection = parser.parse_known_args()
    EXE = args.exe.resolve(strict=True)
    unittest.main(argv=[sys.argv[0], *selection], verbosity=2)
