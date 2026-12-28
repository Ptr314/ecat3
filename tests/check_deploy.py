#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Static checks of key tables, keyboard pictures and platform launch files.

import hashlib
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path


def text(path):
    return path.read_text(encoding="utf-8-sig")


def blocks(path):
    # Only direct device properties are of interest here. Inline range
    # attributes in braces belong to the preceding property.
    source = re.sub(r"//[^\n]*", "", text(path))
    pictures = len(re.findall(r"(?m)(?:^|\{)\s*picture\s*=", source))
    for block in re.finditer(r"(?m)^\s*([\w.-]+)\s*:\s*[\w.-]+\s*\{((?:[^{}]|\{[^{}]*\})*)\}", source):
        fields = []
        for line in block[2].splitlines():
            name, sep, value = line.partition("=")
            if sep:
                fields.append((name.strip(), value.strip().strip('"')))
        pictures -= sum(name == "picture" for name, _ in fields)
        yield block[1], fields
    if pictures:
        raise ValueError(f"{path}: unparsed picture declaration")
    # An extension can supply its own pair outside a device block (Pravetz-8M).
    if path.suffix.lower() == ".ext":
        overrides = {}
        for device, name, value in re.findall(
                r"(?m)^[ \t]*([\w.-]+):\s*(keys|picture)\s*=\s*([^\n]+)", source):
            overrides.setdefault(device, []).append((name, value.strip().strip('"')))
        yield from overrides.items()


def asset(root, machine, name):
    for base in (machine.parent, machine.parent / "files", root / "software",
                 root / "software" / machine.parent.name, root / "data"):
        if (base / name).is_file():
            return base / name
    raise ValueError(f"{machine}: missing {name}")


def keyboards(root):
    count = 0
    for machine in sorted((root / "computers").rglob("*")):
        if machine.suffix.lower() not in (".cfg", ".ext"):
            continue
        for device, fields in blocks(machine):
            props = dict(fields)
            if not (props.get("keys") and props.get("picture")):
                continue
            table = asset(root, machine, props["keys"])
            svg = asset(root, machine, props["picture"])
            # key_0/S and key_0 use the same physical key. Extra drawn
            # switches are intentional, e.g. on the Irisha panel.
            keys = {word.split("/")[0] for line in text(table).splitlines()
                    for word in re.split(r"[\s|:]+", line.partition("//")[0])
                    if word.startswith("key_")}
            drawn = {node.get("id") for node in ET.parse(svg).iter()}
            if not keys or keys - drawn:
                raise ValueError(f"{machine} ({device}): {table} -> {svg}: "
                                 + (", ".join(sorted(keys - drawn)) or "empty key table"))
            count += 1
    if not count:
        raise ValueError(f"No keyboard pictures in {root}")
    return count


def platforms(root):
    table = root / "launch" / "platforms.cfg"
    owners = {}
    launches = 0
    seen = set()
    for device, fields in blocks(table):
        if device in seen:
            raise ValueError(f"{table}: duplicate platform {device}")
        seen.add(device)
        for alias in [device] + dict(fields).get("names", "").split("|"):
            # Match platform_name_key, including NBSP and Cyrillic Ё.
            folded = re.sub(r"[A-ZЀ-Я]", lambda m: m[0].lower(), alias)
            key = re.sub(r"[ \t\r\n\u00a0]+", " ", folded).strip(" ")
            if owners.setdefault(key, device) != device:
                raise ValueError(f"{table}: {alias} in both {owners[key]} and {device}")
        for kind, name in fields:
            if kind in ("names", "prefer"):
                continue
            script = table.parent / name
            first = next((s for s in map(str.strip, text(script).splitlines())
                          if s and not s.startswith(("#", "//"))), "")
            command = re.fullmatch(r'MACHINE\s+(?:"([^"]+)"|(\S+))\s*(?://.*)?', first, re.I)
            if not command:
                raise ValueError(f"{script}: expected MACHINE first")
            machine = root / "computers" / (command[1] or command[2])
            if not machine.is_file():
                raise ValueError(f"{script}: missing {machine}")
            launches += 1
    if len(seen) != len(re.findall(r":\s*platform\s*\{", re.sub(r"//[^\n]*", "", text(table)))):
        raise ValueError(f"{table}: unparsed platform declaration")
    if not launches:
        raise ValueError(f"No launch scripts in {table}")
    return launches


def pk11_profiles(root):
    # The entire directory ships on desktop. Catch extra images and test
    # programs even when no config refers to them.
    folder = root / "computers" / "souz-neon"
    if not folder.exists() and not (root / "data" / "pk11.keys").exists():
        return
    rom = folder / "files" / "pk11.rom"
    if hashlib.sha256(rom.read_bytes()).hexdigest() != "9f7b303605c91469144e92b94a663cc95d667f878c34c983e3a91d76025f8a16":
        raise ValueError(f"{rom}: expected PK-11/16 series 1 firmware")
    demo = root / "software" / "souz-neon" / "SOUZ-NEON_DEMO_.dsk"
    if hashlib.sha256(demo.read_bytes()).hexdigest() != "0d93dc08d71fb1f60d53fa8dc756e2726cbcccd608404066c8115f8669272523":
        raise ValueError(f"{demo}: expected PK-11/16 RT-11 demo disk")
    expected = {rom}
    for size in (512, 1024, 2048, 4096):
        stem = "pk11-16" if size == 1024 else f"pk11-16-{size}"
        profile = folder / (stem + (".cfg" if size == 1024 else ".ext"))
        source = text(profile)
        if re.search(r"@script|\{base64:", source):
            raise ValueError(f"{profile}: startup script or embedded data")
        public = size in (512, 4096)
        key = "debug" if size == 1024 else "system:debug"
        if not re.search(rf"(?m)^\s*{key}\s*=\s*{int(not public)}\s*$", source):
            raise ValueError(f"{profile}: unexpected debug setting")
        if public and not re.search(rf"(?m)^fdd0:image\s*=\s*{re.escape(demo.name)}\s*$", source):
            raise ValueError(f"{profile}: expected demo disk in FD0")
        expected.add(profile)
        for suffix in (".md", ".en.md", ".bg.md"):
            doc = folder / (stem + suffix)
            if not text(doc).strip():
                raise ValueError(f"{doc}: empty machine description")
            expected.add(doc)
    extra = [p for p in folder.rglob("*") if p.is_file() and p not in expected]
    if extra:
        raise ValueError(f"Unexpected PK-11 distribution files: {extra}")


def check(root):
    root = Path(root)
    try:
        pk11_profiles(root)
        print(f"Keyboard pictures: {keyboards(root)}, platform mappings: {platforms(root)}")
    except (OSError, ValueError, ET.ParseError) as error:
        sys.exit(str(error))


if __name__ == "__main__":
    check(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).resolve().parents[1] / "deploy")
