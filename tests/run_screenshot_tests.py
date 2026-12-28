# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Link the screenshot test main against a Qt 6 MinGW Ninja build.

from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile
import zipfile

DEFAULT_FIXTURE = Path("tests/files/state-pk11.ecats.zip")


def run(build, work, fixture):
    subprocess.run(["cmake", "--build", build, "--target", "eCat3", "-j", "4"],
                   check=True, timeout=900)
    # Keep the application's resources, moc output and feature switches.
    ninja = (build / "build.ninja").read_text(encoding="utf-8")
    main = "CMakeFiles/eCat3.dir/main.cpp.obj"
    compile_rule = ninja.split("build " + main + ": ", 1)[1].split("  OBJECT_DIR", 1)[0]
    flags = []
    for key in ("DEFINES", "FLAGS", "INCLUDES"):
        flags.extend(shlex.split(compile_rule.split(key + " = ", 1)[1].splitlines()[0]))
    source = Path(__file__).with_name("screenshot_tests.cpp").resolve()
    obj, exe = work / "test.obj", work / "test.exe"
    subprocess.run(["g++", *flags, "-c", source, "-o", obj], cwd=build,
                   check=True, timeout=120)
    link = ninja.split("build eCat3.exe: ", 1)[1]
    objects = link.splitlines()[0].split(" |")[0].split(" ", 1)[1]
    libs = link.split("LINK_LIBRARIES = ", 1)[1].splitlines()[0]
    if main not in objects:
        raise RuntimeError("Cannot locate the GUI entry point")
    rsp = work / "link.rsp"
    rsp.write_text(objects.replace(main, '"' + obj.as_posix() + '"') + " " + libs,
                   encoding="utf-8")
    subprocess.run(["g++", "@" + str(rsp), "-o", exe], cwd=build, check=True, timeout=120)

    defaults = Path("deploy/.ecat.ini").read_bytes()
    if b"screenshot=original" not in defaults:
        raise RuntimeError("Missing screenshot setting")
    disks = work / "disks.cfg"
    config = Path("tests/files/cpu-static.cfg").read_text(encoding="utf-8")
    config += """motors : port {
    default = 4
}
"""
    for i in range(2):
        config += f"""disk{i} : fdd {{
    sides = 1
    tracks = 1
    sectors = 1
    sector_size = _512
    selector_value = {i}
    title = disk{i}
    ~motor_on = motors.value[2]
    ~select = motors.value[0-1]
    files = "Test (*.dsk)"
}}
"""
    config += """ppi : i8255 {
    ~A = $A5
    ~B = $3C
    ~CH[4-7] = $B
    ~CL = $4
}
wide : port {
    size = _16
    default = $1234
    constant_return = 0
}
addr : port-address {
    default = $5A
    store_on_read = 1
}
latch : register {
    default = $1C3
}
"""
    disks.write_text(config, encoding="utf-8")
    args = [exe, fixture, disks]
    # The default snapshot is stopped mid-field. Its saved slice is the
    # reference even before the guest completes another frame.
    if fixture == DEFAULT_FIXTURE.resolve():
        reference = work / "image.rgba"
        with zipfile.ZipFile(fixture) as bundle:
            pixels = bundle.read("media/displayimage.rgba")
        if len(pixels) != 832 * 300 * 4:
            raise RuntimeError("Invalid PK-11 snapshot image")
        reference.write_bytes(pixels)
        args.append(reference)
    for mode in ("original", "shown"):
        print(mode, flush=True)
        (work / "ecat.ini").write_bytes(defaults.replace(b"screenshot=original",
                                                       b"screenshot=" + mode.encode()))
        subprocess.run(args, cwd="deploy", check=True, timeout=45,
                       env=dict(os.environ, QT_QPA_PLATFORM="offscreen"))


if __name__ == "__main__":
    if sys.platform != "win32" or len(sys.argv) not in (2, 3):
        sys.exit("Usage on Windows: py tests/run_screenshot_tests.py <Qt 6 MinGW Ninja build> [machine file]")
    with tempfile.TemporaryDirectory() as temp:
        fixture = Path(sys.argv[2]) if len(sys.argv) == 3 else DEFAULT_FIXTURE
        run(Path(sys.argv[1]).resolve(), Path(temp), fixture.resolve())
