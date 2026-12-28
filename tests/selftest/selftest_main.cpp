// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Standalone emulator self-tests

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "globals.h"
#include "emulator/emulator.h"
#include "emulator/core.h"
#include "emulator/config_ext.h"
#include "emulator/cache.h"
#include "emulator/config_fields.h"
#include "emulator/thread_compat.h"
#include "emulator/utils.h"
#include "libs/zip_reader.h"
#include "libs/zip_writer.h"
#include "emulator/devices/cpu/vm1_timing.h"
#include "cpu/check_vm2_console.h"
#include "emulator/disasm.h"
#include "emulator/disasm_pdp11.h"
#include "emulator/disasm_buffer.h"
#include "emulator/audio/rate_match.h"
#include "emulator/devices/common/sound.h"
#include "platform/audio_driver.h"
#include "headless/renderer_null.h"
// Use the full path to the private dsk_tools utilities.
// With a short quoted include MSVC also searches the including files
// and may pick emulator/utils.h instead.
#include "libs/dsk_tools/src/utils.h"

#include "headless/console_args.h"

#ifdef _WIN32
    // windows.h still defines the 16-bit pointer modifier used as a field name below.
    #undef far
#endif

namespace fs = std::filesystem;

namespace {

//--------------------------------- Selftest --------------------------------//
//A saved state (.ecats) carries the configuration of its machine inside
//itself, written by serialize_config(). A value that does not survive the
//round trip through the parser is a state that loads as a different machine -
//and the ways that can happen are all silent: a lost duplicate mapper line, a
//type written where the system section must have none, a value the tokenizer
//breaks apart. So every configuration of the installation is checked

std::string parameter_difference(const EmulatorConfigDevice * a, const EmulatorConfigDevice * b)
{
    if (a->name != b->name) return "device name '" + a->name + "' became '" + b->name + "'";
    if (a->type != b->type) return "type of '" + a->name + "' became '" + b->type + "'";
    if (a->parameters.size() != b->parameters.size())
        return "'" + a->name + "' had " + std::to_string(a->parameters.size())
             + " parameters, now " + std::to_string(b->parameters.size());
    for (size_t i = 0; i < a->parameters.size(); i++)
    {
        const EmulatorConfigParameter &p = a->parameters[i];
        const EmulatorConfigParameter &q = b->parameters[i];
        if (p.name == q.name && p.left_range == q.left_range && p.value == q.value
            && p.right_range == q.right_range && p.right_extended == q.right_extended) continue;
        return "'" + a->name + "' parameter " + std::to_string(i) + ": '"
             + config_parameter_text(p) + "' became '" + config_parameter_text(q) + "'";
    }
    return std::string();
}

bool check_config_round_trip(const std::string &file, const std::string &computers_path, std::string &message)
{
    //An extension of the installation is checked as the machine it builds:
    //its base with its edits applied, the chain included
    EmulatorConfig original;
    emulator::Result res = emulator::Result::ok();
    if (is_extension_file(file))
    {
        MachinePaths mp;
        mp.computers_path = computers_path;
        MachineSource source;
        res = load_machine_description(file, mp, original, source);
    }
    else
        res = original.load_from_file(file);
    if (!res) { message = strip_message_context(res.message); return false; }

    EmulatorConfig again;
    res = again.load_from_text(serialize_config(original));
    if (!res) { message = "re-reading what was written: " + strip_message_context(res.message); return false; }

    if (original.get_devices_count() != again.get_devices_count())
    {
        message = "had " + std::to_string(original.get_devices_count()) + " devices, now "
                + std::to_string(again.get_devices_count());
        return false;
    }
    for (unsigned int i = 0; i < original.get_devices_count(); i++)
    {
        message = parameter_difference(original.get_device(static_cast<int>(i)),
                                       again.get_device(static_cast<int>(i)));
        if (!message.empty()) return false;
    }
    return true;
}

// The snapshot header includes wall time, and StateBundle sanitizes names.
// Only the raw writer accepts controlled, byte-identical inputs and paths.
bool check_zip_writer(std::string &message)
{
    std::string noise;
    for (unsigned i = 0; i < 8192; i++)
        noise += static_cast<char>((i * 1103515245u + 12345u) >> 16);

    std::string archive[2];
    for (auto &bytes : archive) {
        ZipWriter w;
        w.add("state.ecats", std::string());
        w.add("a.txt", std::string("x"));
        w.add("rom/monitor.rom", std::string(4096, '\0'));
        w.add("media/disk.raw", noise);
        if (!w.build(bytes)) { message = w.error(); return false; }
    }
    if (archive[0] != archive[1]) { message = "identical inputs produced different archives"; return false; }

    ZipWriter bad;
    bad.add("../escape.txt", std::string("x"));
    std::string ignored;
    if (bad.build(ignored)) { message = "an unsafe entry name was accepted"; return false; }
    return true;
}

// --print-config exposes the applied machine, but cannot serialize the
// extension itself. Reparse the edits and apply them to a fresh base.
bool check_ext_serialization(std::string &message)
{
    const std::string base_text =
        "system {\n\tversion = base\n}\n"
        "cpu : i8080 {\n\tclock = 1000000\n}\n"
        "ram : ram {\n\tsize = 64k\n}\n"
        "mapper : memory-mapper {\n\t@memory[$0000-$7FFF] = ram\n\t@memory[$8000-$FFFF] = ram\n}\n";
    const std::string ext_text =
        "@extends base.cfg\n@version variant\n"
        "// first a block at the end, then one placed\n"
        "rom : rom {\n\tdata = {$C3, $00, $00}\n\tsize = 3 // a comment\n}\n"
        "// one @before for a run of blocks, which keeps its order\n"
        "@before ram\n"
        "port : port { default = $12 }\n"
        "\n"
        "port2 : port { default = 1 }\n"
        "@before mapper:@memory[$8000-$FFFF] = ram\n"
        "mapper:@memory[$8000-$8002] = rom {mode = r}\n"
        "mapper:@memory[$8003-$8003] = port2 {mode = r}\n"
        "// the same range to the same device again, for writing: not a line of the base\n"
        "mapper:@memory[$8003-$8003] = port2 {mode = w}\n"
        "// an edit of another kind ends the run: the next range goes to the end\n"
        "rom:size = 4\n"
        "mapper:@memory[$F000-$F000] = port\n";

    EmulatorConfig config;
    emulator::Result res = config.load_from_text(base_text);
    if (!res) { message = "base: " + res.message; return false; }
    ConfigExtension ext;
    res = ext.parse(ext_text, "selftest.ext");
    if (!res) { message = "parse: " + res.message; return false; }
    res = ext.apply(config);
    if (!res) { message = "apply: " + res.message; return false; }

    const std::string first = serialize_config(config);
    ConfigExtension again;
    res = again.parse(ext.serialize(), "selftest-again.ext");
    if (!res) { message = "parse of the written extension: " + res.message + "\n" + ext.serialize(); return false; }
    EmulatorConfig config2;
    config2.load_from_text(base_text);
    res = again.apply(config2);
    if (!res) { message = "apply of the written extension: " + res.message; return false; }
    if (serialize_config(config2) != first) { message = "the written extension builds another machine"; return false; }

    return true;
}

// The editor of the machine chooser rewrites an extension from its model: the
// device blocks and the @before lines must survive a save with no change
bool check_ext_editor_keeps_blocks(const std::string &computers_path, std::string &message)
{
    const std::string base = "base.cfg";
    const std::string text =
        "@extends " + base + "\n@version editor\n"
        "counter2 : rom {\n\tdata = {$9F,$0A,$42,$00,$FD,$01}\n}\n"
        "@before mapper:@memory[100000-100005]\n"
        "mapper:@memory[100000-100005] = spare {mode = r}\n"
        "@before ram\nspare : port {\n\tsize = _16\n}\n"
        "ram:fill = 0\n";
    const std::string path = (fs::temp_directory_path() / "ecat3-selftest-editor.ext").generic_string();
    {
        dsk_tools::UTF8_ofstream f(path, std::ios::binary);
        f.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    MachinePaths paths;
    paths.computers_path = computers_path;
    ExtEditModel model;
    emulator::Result res = model.open(path, paths);
    std::error_code ec;
    fs::remove(path, ec);
    if (!res) { message = "open: " + res.message; return false; }
    const std::string saved = model.build();

    std::string machine[2];
    const std::string texts[2] = { text, saved };
    for (int k = 0; k < 2; k++)
    {
        EmulatorConfig c;
        res = c.load_from_file(computers_path + base);
        ConfigExtension e;
        if (res) res = e.parse(texts[k], "editor.ext");
        if (res) res = e.apply(c);
        if (!res) { message = (k ? "the saved text: " : "the original: ") + res.message + (k ? "\n" + saved : ""); return false; }
        machine[k] = serialize_config(c);
    }
    if (machine[0] != machine[1]) { message = "a save without changes builds another machine:\n" + saved; return false; }
    return true;
}

// The power-on phase of a bus-timing device is a field of the editor: the variants of
// phases, the one the config sets when it is not among them, and random; the
// choice is written as a timing:phase line the machine loads
bool check_ext_editor_phase(const std::string &computers_path, std::string &message)
{
    struct Case { const char * cfg; const char * base; const char * values; };
    const Case cases[] = {
        { "base.cfg",     "0", "0,1,2,random" },
        { "alternate.cfg", "0", "0,2,3,random" },
    };
    for (const Case &c : cases)
    {
        MachinePaths paths;
        paths.computers_path = computers_path;
        ExtEditModel model;
        emulator::Result res = model.open(computers_path + c.cfg, paths);
        if (!res) { message = std::string(c.cfg) + ": " + res.message; return false; }
        DeviceConfigField * f = nullptr;
        for (DeviceConfigField &d : model.fields)
            if (d.device == "timing" && d.field.name == "phase") f = &d;
        if (f == nullptr) { message = std::string(c.cfg) + ": no phase field"; return false; }
        std::string values;
        for (const ConfigFieldValue &v : f->field.values) values += (values.empty() ? "" : ",") + v.value;
        if (values != c.values || f->base_value != c.base) {
            message = std::string(c.cfg) + ": phase " + f->base_value + " of " + values;
            return false;
        }
        f->present = true;
        f->value = "random";
        const std::string text = model.build();
        EmulatorConfig config;
        res = config.load_from_file(computers_path + c.cfg);
        ConfigExtension e;
        if (res) res = e.parse(text, "phase.ext");
        if (res) res = e.apply(config);
        if (!res) { message = std::string(c.cfg) + ": " + res.message + "\n" + text; return false; }
        const std::string written = config.get_device("timing")->get_parameter("phase", false).value;
        if (written != "random") { message = std::string(c.cfg) + ": phase = " + written + "\n" + text; return false; }
    }
    return true;
}

// The editor saves a new extension as an .ext.zip and edits one in place: the
// text goes back under its own name and the files beside it stay. A copy of a
// user's archive that only sets fields takes its base; one that carries files
// cannot be stood on (@extends takes no archive) and is refused
bool check_ext_editor_zip(const std::string &computers_path, std::string &message)
{
    const std::string base = "variant.ext";
    MachinePaths paths;
    paths.computers_path = computers_path;

    const std::string dir = fs::temp_directory_path().generic_string() + "/";
    const std::string path = unique_ext_file(dir, "ecat3-selftest-zip");
    if (path.size() < 8 || path.compare(path.size() - 8, 8, ".ext.zip") != 0) { message = "a new file is named " + path; return false; }
    const std::string script = "WAIT _100\nEXIT\n";
    std::error_code ec;
    auto fail = [&](const std::string &m) { fs::remove(path, ec); message = m; return false; };

    ExtEditModel model;
    emulator::Result res = model.open(computers_path + base, paths, true);
    if (!res) return fail("open: " + res.message);
    model.version = "Zip";
    model.ext.script = script;
    res = write_extension_file(path, model.build());
    if (!res) return fail("write: " + res.message);

    // A file beside the text, as a packed extension may carry
    {
        ZipReader r;
        if (!r.open(dsk_tools::utf8_read_file(path)) || r.entries().size() != 1) return fail("a new archive holds more than its text");
        std::vector<uint8_t> text;
        r.read(0, text);
        ZipWriter w;
        w.add(r.entries()[0].name, std::string(text.begin(), text.end()));
        w.add("files/data.bin", std::string("\x01\x02\x03", 3));
        std::string out;
        w.build(out);
        dsk_tools::UTF8_ofstream f(path, std::ios::binary);
        f.write(out.data(), static_cast<std::streamsize>(out.size()));
    }

    ExtEditModel edit;
    res = edit.open(path, paths);
    if (!res) return fail("open of the archive: " + res.message);
    if (edit.file != path || edit.extends != base || edit.version != "Zip" || edit.ext.script != script || edit.other_files != 1)
        return fail("the archive came back as another extension");
    edit.version = "Zip 2";
    res = write_extension_file(path, edit.build());
    if (!res) return fail("rewrite: " + res.message);
    {
        ZipReader r;
        std::vector<uint8_t> data;
        if (!r.open(dsk_tools::utf8_read_file(path)) || r.entries().size() != 2 || !r.read("files/data.bin", data) || data.size() != 3)
            return fail("a rewrite lost the files beside the text");
    }
    EmulatorConfig c;
    MachineSource source;
    res = load_machine_description(path, paths, c, source, true);
    if (!res || source.script != script) return fail("the rewritten archive does not load: " + res.message);

    ExtEditModel copy;
    if (copy.open(path, paths, true)) return fail("a copy of an archive carrying files was not refused");

    // Without the file it is a user's copy: the next one stands on its base
    res = write_extension_file(path + ".plain.ext.zip", edit.build());
    if (res) res = copy.open(path + ".plain.ext.zip", paths, true);
    fs::remove(path + ".plain.ext.zip", ec);
    if (!res) return fail("copy of an archive: " + res.message);
    if (copy.extends != base || copy.ext.script != script || !copy.file.empty())
        return fail("a copy of an archive stands on " + copy.extends);

    fs::remove(path, ec);
    return true;
}

// A file embedded into an archive is a file of the archive, and the text names
// it: the chooser reads a short text. The editor sees it inline, as in a plain
// .ext; a rewrite keeps it, a file no longer embedded leaves the archive, and
// the machine finds it where the archive is unpacked
bool check_ext_editor_inline_zip(const std::string &computers_path, std::string &message)
{
    const std::string base = "variant.ext";
    const std::string dir = fs::temp_directory_path().generic_string() + "/";
    MachinePaths paths;
    paths.computers_path = computers_path;
    paths.cache_path = dir + "ecat3-selftest-cache/";

    const std::string path = unique_ext_file(dir, "ecat3-selftest-inline");
    const std::string image = dir + "ecat3-selftest-image.dsk";
    const std::string bytes("\x00\x01\x02\xff selftest", 13);
    {
        dsk_tools::UTF8_ofstream f(image, std::ios::binary);
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    std::error_code ec;
    auto fail = [&](const std::string &m) {
        fs::remove(path, ec); fs::remove(image, ec); fs::remove_all(paths.cache_path, ec);
        message = m; return false;
    };
    auto file_field = [](ExtEditModel &m) -> DeviceConfigField * {
        for (size_t i = 0; i < m.fields.size(); i++)
            if (m.fields[i].field.type == CONFIG_FIELD_FILE && m.fields[i].field.embeddable) return &m.fields[i];
        return nullptr;
    };
    auto members = [&](std::vector<std::string> &names, std::string &text) {
        names.clear();
        ZipReader r;
        if (!r.open(dsk_tools::utf8_read_file(path))) return false;
        for (size_t i = 0; i < r.entries().size(); i++) {
            names.push_back(r.entries()[i].name);
            if (r.entries()[i].name.size() > 4 && r.entries()[i].name.compare(r.entries()[i].name.size() - 4, 4, ".ext") == 0) {
                std::vector<uint8_t> t;
                if (!r.read(i, t)) return false;
                text.assign(t.begin(), t.end());
            }
        }
        return true;
    };

    ExtEditModel model;
    emulator::Result res = model.open(computers_path + base, paths, true);
    if (!res) return fail("open: " + res.message);
    DeviceConfigField * f = file_field(model);
    if (f == nullptr) return fail(base + " has no file field to embed into");
    const std::string field = f->device + ":" + f->field.name;
    res = ExtEditModel::embed_file(*f, image);
    if (!res) return fail("embed: " + res.message);
    model.version = "Inline";
    res = write_extension_file(path, model.build());
    if (!res) return fail("write: " + res.message);

    std::vector<std::string> names;
    std::string text;
    if (!members(names, text) || names.size() != 2) return fail("the embedded file is not a file of the archive");
    if (text.find("base64:") != std::string::npos || text.find("ecat3-selftest-image.dsk") == std::string::npos)
        return fail("the text still holds the data, or does not name the file:\n" + text);

    // Inline again to the editor, and not a file it would refuse to copy
    ExtEditModel edit;
    res = edit.open(path, paths);
    if (!res) return fail("open of the archive: " + res.message);
    f = file_field(edit);
    if (f == nullptr || f->device + ":" + f->field.name != field || !f->is_inline() || edit.other_files != 0)
        return fail("the editor does not see " + field + " embedded");
    if (f->extended != inline_block(std::vector<uint8_t>(bytes.begin(), bytes.end())))
        return fail("the embedded data came back changed");
    edit.version = "Inline 2";
    res = write_extension_file(path, edit.build());
    if (!res) return fail("rewrite: " + res.message);
    if (!members(names, text) || names.size() != 2) return fail("a rewrite changed the files of the archive");

    // The machine finds the file
    {
        EmulatorConfig c;
        MachineSource source;
        res = load_machine_description(path, paths, c, source, false);
        if (!res) return fail("the archive does not load: " + res.message);
        if (dsk_tools::utf8_read_file(source.ext_path + "ecat3-selftest-image.dsk") != bytes)
            return fail("the unpacked archive has no " + source.ext_path + "ecat3-selftest-image.dsk");
    }

    // Embedded no more: the file leaves the archive
    ExtEditModel plain;
    res = plain.open(path, paths);
    if (!res) return fail("open of the rewritten archive: " + res.message);
    f = file_field(plain);
    f->value = "other.dsk";
    f->extended.clear();
    res = write_extension_file(path, plain.build());
    if (!res) return fail("write without the file: " + res.message);
    if (!members(names, text) || names.size() != 1) return fail("a file no longer embedded stayed in the archive");

    fs::remove(path, ec); fs::remove(image, ec); fs::remove_all(paths.cache_path, ec);
    return true;
}

// The chooser's Copy of an extension stands on it: the editor writes an @extends
// of the copied file and none of its edits, and saving that unchanged builds
// the very machine copied. A copy repeating the edits on the bottom .cfg would
// load on the desktop, but the web page fetches the bundle of the machine an
// extension names, and that of the plain base lacks the variant's files
bool check_ext_editor_copy(const std::string &computers_path, std::string &message)
{
    const std::string original = "variant.ext";
    MachinePaths paths;
    paths.computers_path = computers_path;
    ExtEditModel model;
    emulator::Result res = model.open(computers_path + original, paths, true);
    if (!res) { message = "open: " + res.message; return false; }
    if (model.extends != original) { message = "the copy stands on " + model.extends; return false; }
    for (size_t i = 0; i < model.fields.size(); i++)
        if (model.fields[i].changed()) { message = "the copy differs in " + model.fields[i].device + ":" + model.fields[i].field.name; return false; }
    const std::string saved = model.build();
    if (saved.find("@extends " + original) == std::string::npos) { message = "saved without its base:\n" + saved; return false; }

    const std::string path = (fs::temp_directory_path() / "ecat3-selftest-copy.ext").generic_string();
    {
        dsk_tools::UTF8_ofstream f(path, std::ios::binary);
        f.write(saved.data(), static_cast<std::streamsize>(saved.size()));
    }
    std::string machine[2];
    const std::string files[2] = { computers_path + original, path };
    for (int k = 0; k < 2; k++)
    {
        EmulatorConfig c;
        MachineSource source;
        res = load_machine_description(files[k], paths, c, source);
        if (!res) break;
        machine[k] = serialize_config(c);
    }
    std::error_code ec;
    fs::remove(path, ec);
    if (!res) { message = "load: " + res.message + "\n" + saved; return false; }
    // The version is the copy's own; everything else must be the same
    for (int k = 0; k < 2; k++) {
        const size_t v = machine[k].find("version");
        if (v != std::string::npos) machine[k].erase(v, machine[k].find('\n', v) - v);
    }
    if (machine[0] != machine[1]) { message = "the copy builds another machine:\n" + saved; return false; }

    // Only the script of the file opened runs, so the copy carries it along,
    // whether it stands on the file copied or takes that file's base. A user's
    // copy that only sets a field is not stood on; a protected one is
    const DeviceConfigField *field = nullptr;
    for (size_t i = 0; i < model.fields.size() && field == nullptr; i++)
        if (model.fields[i].present && model.fields[i].extended.empty()) field = &model.fields[i];
    if (field == nullptr) { message = "no field to edit in " + original; return false; }
    const std::string script = "WAIT _100\nEXIT\n";
    const std::string scripted = (fs::temp_directory_path() / "ecat3-selftest-scripted.ext").generic_string();
    for (int is_protected = 0; is_protected < 2; is_protected++)
    {
        {
            const std::string text = "@extends " + original + "\n@version Scripted\n"
                                   + (is_protected ? "@protected\n" : "")
                                   + field->device + ":" + field->field.name + " = " + field->value + "\n"
                                   + "@script\n" + script;
            dsk_tools::UTF8_ofstream f(scripted, std::ios::binary);
            f.write(text.data(), static_cast<std::streamsize>(text.size()));
        }
        ExtEditModel copy;
        res = copy.open(scripted, paths, true);
        // Before build(), which drops an edit giving the base's own value
        const bool edit_kept = res && copy.ext.edits.size() == 1;
        const std::string copied = res ? copy.build() : std::string();
        fs::remove(scripted, ec);
        if (!res) { message = "open of a scripted extension: " + res.message; return false; }
        if (copy.ext.script != script || copied.find("@script\n" + script) == std::string::npos) {
            message = "the copy lost the script:\n" + copied; return false;
        }
        const bool on_base = copy.extends == original;
        if (on_base == (is_protected != 0) || edit_kept == (is_protected != 0)) {
            message = std::string(is_protected ? "a copy of a protected extension" : "a copy of a copy that sets a field")
                    + " stands on " + copy.extends + ":\n" + copied;
            return false;
        }
        if (!copy.file.empty()) { message = "the copy has a file name: " + copy.file; return false; }
    }
    return true;
}

// The editor needs real files to follow @extends. Exercise its fields,
// archives and ordering without requiring a particular installed machine.
bool check_editor(std::string &message)
{
    const fs::path dir = unique_ext_file(fs::temp_directory_path().generic_string() + "/",
                                         "ecat3-selftest-editor");
    std::error_code ec;
    if (!fs::create_directory(dir, ec)) {
        message = "cannot create editor fixtures: " + ec.message();
        return false;
    }
    const std::string path = dir.generic_string() + "/";
    auto write = [&](const char *name, const char *data) {
        std::ofstream f(dir / name, std::ios::binary);
        f.write(data, std::strlen(data));
        f.close();
        if (!f) message = std::string("cannot write editor fixture: ") + name;
        return bool(f);
    };
    const bool ok = write("base.cfg",
        "system {\n\tversion = base\n\tradix = 8\n}\n"
        "ram : ram {\n\tsize = _64k\n}\n"
        "mapper : memory-mapper {\n\t@memory[100000-100005] = ram\n}\n"
        "disk : fdd {\n\timage = base.dsk\n}\n"
        "timing : bus-timing {\n\tphase = 0\n\tphases = 0, 1, 2\n}\n")
        && write("alternate.cfg",
        "system {\n\tversion = alternate\n}\n"
        "timing : bus-timing {\n\tphase = 0\n\tphases = 2, 3\n}\n")
        && write("variant.ext", "@extends base.cfg\n@version variant\n@protected\n"
                                "extra : port {\n\tsize = _8\n}\n")
        && check_ext_editor_keeps_blocks(path, message)
        && check_ext_editor_copy(path, message)
        && check_ext_editor_zip(path, message)
        && check_ext_editor_inline_zip(path, message)
        && check_ext_editor_phase(path, message);
    for (const char *file : {"variant.ext", "alternate.cfg", "base.cfg"}) fs::remove(dir / file, ec);
    fs::remove(dir, ec);
    return ok;
}

// Exercise the compiled opcode decoders over all input combinations.
// check_tables.py checks the generated steps and prefetch. Instruction
// timings on RAM are covered by check_headless.py and timing-vm2-static.
bool check_vm1_forms(std::string &message)
{
    for (unsigned int w = 0; w < 0x10000; w++)
        for (int taken = 0; taken < 2; taken++) {
            const unsigned int f = Vm1BusTiming::form_of((uint16_t)w, taken != 0);
            if (f > Vm1BusTiming::F_COUNT) { message = "opcode " + oct_str(w, 6) + " maps outside the table"; return false; }
        }
    return true;
}

bool check_vm2_forms(std::string &message)
{
    for (unsigned int w = 0; w < 0x10000; w++)
        for (int taken = 0; taken < 2; taken++)
            for (int v = 0; v < 2; v++)
                if (Vm1BusTiming::form2_of((uint16_t)w, taken != 0, v != 0) > Vm1BusTiming::F2_COUNT) {
                    message = "opcode " + oct_str(w, 6) + " maps outside the table"; return false;
                }

    // The shortened fetch path must issue the same SYNC and DIN as the
    // general plan, including overlaps and the second fetch of SOB/MARK.
    using Bus = Vm1BusTiming;
    Bus bus(8000000, Bus::CHIP_VM2);
    for (unsigned form = 0; form < Bus::F2_COUNT; ++form) {
        Bus::Vm2Plan plan;
        plan.begin(bus, form, true);
        plan.live_jump = form >= Bus::F2_JMP && form < Bus::F2_RTS;
        for (; plan.i < plan.n; ++plan.i) {
            if (plan.role() != Bus::R_STREAM && plan.role() != Bus::R_PREFETCH) continue;
            for (unsigned mode = 0; mode < 3; ++mode) {
                auto full = plan;
                full.live_overlap = mode == 1;
                full.after_src = mode == 2 && plan.i != 0;
                full.strobe = 4 * Bus::TICKS_PER_CLOCK;
                full.t = 14 * Bus::TICKS_PER_CLOCK;
                auto fetch = full;
                full.issue(bus);
                fetch.issue_fetch(bus, plan.steps[plan.i]);
                if (full.sync != fetch.sync || full.strobe != fetch.strobe || full.after_src != fetch.after_src) {
                    message = "fetch of form " + std::to_string(form) + ", step " + std::to_string(plan.i);
                    return false;
                }
            }
        }
    }
    return true;
}

// The public bus_clocks field rounds to CLC. Check the data and polling
// edges themselves in ticks, including the first reply after a phase change.
bool check_vm2_reply(std::string &message)
{
    using Bus = Vm1BusTiming;
    Bus bus(8000000, Bus::CHIP_VM2);
    bus.restart_vm2(12);
    BusReply ram;
    ram.window_ns = 1000; // 96 ticks
    ram.reply_ns = 188;   // 18 ticks
    for (unsigned phase : {0u, 375u, 188u}) {
        ram.phase_ns = phase;
        // DIN at absolute tick 36. The memory takes it at 96, 36 or 114.
        const unsigned data = phase == 0 ? 102 : phase == 375 ? 42 : 120;
        const unsigned poll = phase == 375 ? 48 : 120;
        for (int pass = 0; pass < 2; ++pass) {
            const auto c = bus.cycle_vm2(24, Bus::K_READ, &ram, nullptr, 0);
            if (c.strobe != 24 || c.data != data || c.poll != poll || c.release != poll + 48) {
                message = "DIN at phase " + std::to_string(phase) + ", pass " + std::to_string(pass);
                return false;
            }
        }
    }

    struct Probe : WaitSource {
        unsigned calls = 0, flags = 0, offset = 0;
        unsigned wait_states(unsigned, bool, unsigned) override { return 0; }
        unsigned wait_cycle(unsigned, unsigned f, unsigned at) override {
            ++calls;
            flags = f;
            offset = at;
            return 3;
        }
    } wait;
    const unsigned flags = WaitSource::WAIT_BYTE | WaitSource::WAIT_RMW;
    const auto c = bus.cycle_vm2(24, Bus::K_WRITE, &ram, &wait, 0, flags, 1);
    if (wait.calls != 1 || wait.flags != (flags | WaitSource::WAIT_WRITE) || wait.offset != 2 ||
        c.data != 60 || c.poll != 72 || c.release != 108) {
        message = "WaitSource priority or DOUT edge";
        return false;
    }
    return true;
}

//The sound fitted to the audio device, which the suite cannot see since it runs
//silent: the slices of the emulation and the periods of a device are played
//against each other on paper, with a tone in them
struct RateCase
{
    double drift;                   //the clocks apart
    unsigned int period, target;    //frames
    double stall;                   //seconds lost every 3 s and caught up
    double stop;                    //seconds the machine stands at 30 s
    double big_stall;               //seconds lost once at 30 s and caught up
    double fixed;                   //frames of a set target from the start
    double set_at_30;               //frames of a set target from 30 s
    double away;                    //seconds from 20 s at a speed the host holds 80% of
    double blocked;                 //seconds of every 0.1 s the device is late, as a page's main thread
};

struct RateResult
{
    unsigned int early = 0, late = 0;   //periods the buffer failed, before and after 50 s
    double mean = 0, target = 0;        //what it holds after 50 s, what it is kept at
    double wobble = 0;                  //the rate off the drift after 50 s, at most
    double swing = 0;                   //the same from 5 s on
    double far = 0;                     //seconds from 30 s the level is 20 ms off the target
    double breaks = 0;                  //the worst break in the tone
};

RateResult play_rate_match(const RateCase &c)
{
    const double rate = 44100, total = 100, settled = 50, slice = 0.001;
    const double amplitude = 8000, w = 2 * 3.14159265358979 * 1000 / rate;
    AudioRateMatch match;
    match.setup(rate, c.target, rate * 0.15);
    if (c.fixed > 0) match.set_fixed(c.fixed);
    RateResult res;
    double made = 0, level = 0, phase = 0;
    double t_slice = 0, t_period = 0, late = 0, next_stall = 6, level_sum = 0;
    double y1 = 0, y2 = 0;
    uint32_t noise = 12345;
    long count = 0, level_n = 0;
    bool stopped = false, stalled = false, started = false, set = false;
    auto out = [&](float v, float) {
        level += 1;
        //Of a sine the second difference is the sine itself scaled: a slipped
        //frame jumps by the amplitude times w, 1100 here
        if (count++ > 8) res.breaks = std::max(res.breaks, std::fabs(v - 2 * y1 + y2 + w * w * y1));
        y2 = y1;
        y1 = v;
    };
    while (t_period < total) {
        //A device held up takes its periods one after another afterwards
        const double held = std::fmod(t_period, 0.1);
        const double t_take = (held < c.blocked) ? t_period - held + c.blocked : t_period;
        const bool away = c.away > 0 && t_period >= 20 && t_period < 20 + c.away;
        if (t_slice + late <= t_take) {
            made += slice * rate * (1 + c.drift) * (away ? 0.8 : 1);
            for (; made >= 1; made -= 1) {
                match.push((float)(amplitude * std::sin(phase)), 0, out);
                phase += w;
                if (phase > 6.28318530717959) phase -= 6.28318530717959;
            }
            t_slice += slice;
            noise = noise * 1103515245u + 12345u;
            late = 0.005 * ((noise >> 16) & 255) / 255;
            if (c.stall > 0 && t_slice >= next_stall) {
                late = c.stall;
                next_stall += 3;
            }
            if (c.big_stall > 0 && !stalled && t_slice >= 30) {
                late = c.big_stall;
                stalled = true;
            }
            if (c.stop > 0 && !stopped && t_slice >= 30) {
                t_slice += c.stop;
                stopped = true;
            }
            continue;
        }
        t_period += c.period / rate;
        if (away) match.hold_off();
        if (c.set_at_30 > 0 && !set && t_period >= 30) {
            match.set_fixed(c.set_at_30);
            set = true;
        }
        if (level < c.period || match.filling(level, c.period)) {
            //The same at every start, which is no failure, and at 1x alone
            if (!away) match.underrun(c.period);
            if (started && !away && !set && !stopped) {
                if (t_period < settled) res.early++; else res.late++;
            }
            continue;
        }
        started = true;
        level -= c.period;
        match.measure(level, c.period);
        level -= match.surplus(level, c.period);
        if (t_period >= 5) res.swing = std::max(res.swing, std::fabs(match.rate() - c.drift));
        if (t_period >= 30 && std::fabs(level - match.target()) > 0.02 * rate) res.far += c.period / rate;
        if (t_period < settled) continue;
        level_sum += level;
        level_n++;
        res.wobble = std::max(res.wobble, std::fabs(match.rate() - c.drift));
    }
    res.mean = level_sum / level_n;
    res.target = match.target();
    return res;
}

//The level must come to the target and stay, the rate must settle at the
//difference of the clocks and stand still, and the tone must have no breaks:
//slipping frames holds the level just as well, and the tones of the Agat YaZS
//howl with it. A host that stalls must get its reserve, and one that merely
//stopped or ran at another speed must not
bool check_rate_match(std::string &message)
{
    RateCase base = {};
    base.drift = 0.0001;
    base.period = 441;
    base.target = 441;

    const double drifts[] = {0.0001, -0.0001, 0.002, -0.002};
    for (double drift : drifts) {
        //A window: 1 ms slices, 10 ms periods, up to 5 ms late on a busy host
        RateCase c = base;
        c.drift = drift;
        const RateResult r = play_rate_match(c);
        const std::string at = ", drift " + std::to_string(drift);
        if (r.early + r.late != 0) {
            message = "the buffer ran dry on a steady host" + at;
            return false;
        }
        //Clocks 0.2% apart take a busy host's reserve down to nothing once,
        //before the loop has found the drift: one raise, and a fair one
        if (r.target > c.target * (std::fabs(drift) < 0.001 ? 1 : 1.5)) {
            message = "the target moved on a steady host: " + std::to_string(r.target) + at;
            return false;
        }
        if (std::fabs(r.mean - r.target) > 0.25 * r.target) {
            message = "the level stays at " + std::to_string(r.mean) + " of " + std::to_string(r.target) + at;
            return false;
        }
        if (r.wobble > 0.0002) {
            message = "the rate does not stand still: " + std::to_string(r.wobble) + at;
            return false;
        }
        if (r.breaks > 8) {
            message = "a break in the tone: " + std::to_string(r.breaks) + at;
            return false;
        }
    }

    //30 ms lost every 3 s: heard at first and then never again, and the raises
    //do not move the sound on the way
    RateCase c = base;
    c.stall = 0.03;
    RateResult r = play_rate_match(c);
    if (r.early == 0) {
        message = "the stalls of the model did not reach the device";
        return false;
    }
    if (r.late != 0 || r.target <= 441) {
        message = "the target did not grow out of the stalls: " + std::to_string(r.target)
            + ", failed " + std::to_string(r.late) + " times after that";
        return false;
    }
    if (r.swing > 0.002 || r.breaks > 8) {
        message = "the sound moves with the stalls: " + std::to_string(r.swing);
        return false;
    }

    //A machine stopped for 2 s, and a turbo the host cannot hold, are no trouble
    //of the reserve
    c = base;
    c.stop = 2;
    r = play_rate_match(c);
    if (r.target != 441) {
        message = "a stopped machine raised the target to " + std::to_string(r.target);
        return false;
    }
    c = base;
    c.away = 15;
    r = play_rate_match(c);
    if (r.target != 441) {
        message = "another speed raised the target to " + std::to_string(r.target);
        return false;
    }

    //A stall too long for any reserve: over with at once, not over half a minute
    c = base;
    c.big_stall = 0.3;
    r = play_rate_match(c);
    if (r.far > 1) {
        message = "a long stall left the level off for " + std::to_string(r.far) + " s";
        return false;
    }

    //A target set in the window covers the same stalls from the first one on,
    //and one too small for them is not raised behind the user's back, nor does
    //it leave the sound at the limit of the rate
    c = base;
    c.stall = 0.03;
    c.fixed = 2205;
    r = play_rate_match(c);
    if (r.target != 2205 || r.early + r.late != 0 || r.swing > 0.001) {
        message = "a set target: " + std::to_string(r.target) + ", failed " + std::to_string(r.early + r.late)
            + " times, rate off by " + std::to_string(r.swing);
        return false;
    }
    c.fixed = 441;
    r = play_rate_match(c);
    if (r.target != 441 || r.wobble > 0.001) {
        message = "a set target grew to " + std::to_string(r.target) + ", rate off by " + std::to_string(r.wobble);
        return false;
    }

    //Changed on the run, it is there at once both ways
    c = base;
    c.fixed = 6615;
    c.set_at_30 = 441;
    r = play_rate_match(c);
    if (r.target != 441 || r.far > 1) {
        message = "setting a smaller target took " + std::to_string(r.far) + " s";
        return false;
    }
    c = base;
    c.set_at_30 = 6615;
    r = play_rate_match(c);
    if (r.target != 6615 || r.far > 1) {
        message = "setting a larger target took " + std::to_string(r.far) + " s";
        return false;
    }

    //A web page: the emulation has its own thread, the device, a
    //ScriptProcessorNode, is late with the main thread
    c = base;
    c.drift = 0.0005;
    c.period = 2048;
    c.target = 661;
    r = play_rate_match(c);
    if (r.early + r.late != 0 || r.target != 661 || r.wobble > 0.001) {
        message = "a web page: failed " + std::to_string(r.early + r.late) + " times, rate off by " + std::to_string(r.wobble);
        return false;
    }
    c.blocked = 0.04;
    r = play_rate_match(c);
    if (r.late != 0) {
        message = "a web page with a busy main thread failed " + std::to_string(r.late) + " times";
        return false;
    }
    return true;
}

//The debugger's listing: the decoders report where a jump goes, the backward
//disassembly reads an instruction with an operand as one (not the operand as
//an instruction of its own), and the arrows of nested jumps get lanes
bool check_disassembly(const std::string &data_path, std::string &message)
{
    std::vector<uint8_t> mem(0x10000, 0);
    auto peek = [&mem](unsigned int a) -> uint8_t { return mem[a & 0xFFFF]; };

    //PDP-11: MOV #0,R0 / JSR PC,+10 / BR . at 001000; zeros (HALT) below
    const uint16_t pdp[] = {0012700, 0000000, 0004767, 0000010, 0000777};
    for (unsigned int i = 0; i < 5; i++) {
        mem[01000 + i * 2] = pdp[i] & 0xFF;
        mem[01000 + i * 2 + 1] = pdp[i] >> 8;
    }
    DisAsmPDP11 dp;
    DisasmBuffer bp(&dp, peek, 0x10000);
    bp.reset(01010, 1);
    if (bp.extend_up(2) != 2 || bp.at(0).address != 01000 || bp.at(1).address != 01004) {
        message = "PDP-11 backward disassembly: " + oct_str(bp.at(0).address, 6);
        return false;
    }
    const DisasmLine &jsr = bp.at(1).d;
    if (jsr.flow != FLOW_CALL || !jsr.has_target || jsr.target != 01020) {
        message = "PDP-11 JSR target";
        return false;
    }
    const DisasmLine &br = bp.at(2).d;
    if (br.flow != FLOW_JUMP || br.conditional || br.target != 01010) {
        message = "PDP-11 BR target";
        return false;
    }

    //8080: MVI A,0 / CALL 1234 / JMP 0100 at 0100, NOPs below
    std::fill(mem.begin(), mem.end(), 0);
    const uint8_t i80[] = {0x3E, 0x00, 0xCD, 0x34, 0x12, 0xC3, 0x00, 0x01};
    for (unsigned int i = 0; i < sizeof(i80); i++) mem[0x100 + i] = i80[i];
    DisAsm d80;
    if (!d80.load_file(data_path + "i8080.dis")) {
        message = "i8080.dis";
        return false;
    }
    DisasmBuffer b80(&d80, peek, 0x10000);
    b80.reset(0x102, 2);
    if (b80.extend_up(1) != 1 || b80.at(0).address != 0x100) {
        message = "8080 backward disassembly: " + hex_str(b80.at(0).address, 4);
        return false;
    }
    if (b80.at(1).d.flow != FLOW_CALL || b80.at(1).d.target != 0x1234
        || b80.at(2).d.flow != FLOW_JUMP || b80.at(2).d.target != 0x100) {
        message = "8080 jump targets";
        return false;
    }

    //65C02: BBR0 $12 jumps from the end of its three bytes
    DisAsm d65;
    if (!d65.load_file(data_path + "65c02.dis")) {
        message = "65c02.dis";
        return false;
    }
    uint8_t bbr[15] = {0x0F, 0x12, 0x05};
    DisasmLine l65;
    d65.decode(&bbr, 0x200, 3, &l65);
    if (l65.flow != FLOW_JUMP || !l65.conditional || l65.target != 0x208) {
        message = "65C02 BBR: " + l65.text;
        return false;
    }

    //Arrows: 0000 JMP 0009, 0003 JNZ 0006, 0006 JMP 0000 - spans of 1, 2 and
    //3 rows, one inside the other
    std::fill(mem.begin(), mem.end(), 0);
    const uint8_t jumps[] = {0xC3, 0x09, 0x00, 0xC2, 0x06, 0x00, 0xC3, 0x00, 0x00};
    for (unsigned int i = 0; i < sizeof(jumps); i++) mem[i] = jumps[i];
    DisasmBuffer bj(&d80, peek, 0x10000);
    bj.reset(0, 6);
    const std::vector<DisasmBuffer::Arrow> arrows = bj.layout_jumps(0, 5, 8);
    int lanes[3] = {-1, -1, -1};
    for (const DisasmBuffer::Arrow &a : arrows)
        if (a.from >= 0 && a.from < 3) lanes[a.from] = a.lane;
    if (arrows.size() != 3 || lanes[1] != 0 || lanes[2] != 1 || lanes[0] != 2) {
        message = "jump arrow lanes";
        return false;
    }
    return true;
}

// Run this executable as the encoder. Check the input pipe through EOF,
// then either report an error or let the recorder launch its second pass.
int test_encoder(const std::vector<std::string> &args)
{
    if (std::find(args.begin(), args.end(), "pipe:0") == args.end()) {
        // The second pass has no pipe. Stay alive until abort(), with a
        // deadline so a missed termination cannot leave a child behind.
        if (std::cin.get() != EOF) return 2;
        std::cerr << "mux ready" << std::endl;
        compat_event timeout;
        timeout.wait_ms(15000);
        return 3;
    }
    char pixels[9];
    std::cin.read(pixels, sizeof(pixels));
    if (std::cin.gcount() != 8 || std::memcmp(pixels, "RGBARGBA", 8)) return 4;
    if (fs::u8path(args.back()).filename() == "error.video.mp4") {
        std::cerr << "encoder error" << std::endl;
        return 5;
    }
    return 0;
}

bool check_video_process(const std::string &exe)
{
    const fs::path dir = fs::temp_directory_path() / fs::u8path("ecat3 видео " + std::to_string(compat_now_ms()));
    std::error_code ec;
    if (!fs::create_directory(dir, ec)) return false;
    const fs::path log = dir / "encoder.log";
    VideoSettings s;
    s.ffmpeg = exe;
    s.log_file = log.generic_u8string();
    auto record = [&](VideoRecorder &recorder, bool mux) {
        s.file = (dir / (mux ? "mux.mp4" : "error.mp4")).generic_u8string();
        std::string error;
        if (!recorder.start(s, 1000, error)) return false;
        recorder.set_start(0);
        const uint8_t pixel[] = {'R', 'G', 'B', 'A'};
        recorder.set_frame(pixel, 1, 1);
        if (mux) {
            const int16_t sample = 0;
            recorder.add_audio(&sample, 1, 44100);
        }
        recorder.stop(20); // Frames at 0 and 20 ms
        const uint64_t deadline = compat_now_ms() + 10000;
        bool aborted = false;
        while (recorder.state() == VideoRecorder::FINISHING && compat_now_ms() < deadline) {
            if (mux && !aborted && fs::file_size(log, ec) > 0 && !ec) {
                std::string line;
                std::ifstream input(log);
                if (std::getline(input, line) && line == "mux ready") {
                    recorder.abort();
                    aborted = true;
                }
            }
            compat_yield();
        }
        if (recorder.state() != VideoRecorder::FAILED || recorder.frames() != 2) return false;
        if (!mux) return recorder.message() == "encoder error";
        return aborted && recorder.message().find("Left on disk") != std::string::npos
            && fs::file_size(dir / "mux.audio.wav", ec) == 46;
    };
    bool ok;
    {
        VideoRecorder recorder;
        ok = record(recorder, true) && record(recorder, false);
        if (!ok) {
            recorder.abort();
            std::cout << "FAIL encoder: " << recorder.message() << std::endl;
        }
    }
    fs::remove_all(dir, ec);
    return ok && !ec;
}

// A torn read at the carry could move a recording ahead by 2^32 cycles.
// Even on hosts where plain 64-bit accesses happen to be indivisible,
// concurrent access needs the C++ atomic guarantee.
bool check_clock_publication()
{
    static_assert(std::is_same<decltype(Emulator::clock_counter), std::atomic<uint64_t>>::value,
                  "the machine clock is shared with GUI, video and MCP readers");
    Emulator e("", "", "", "", nullptr);
    const uint64_t before = 0xfffffff0ULL, after = before + 32;
    e.clock_counter = before;
    if (e.clock_now() != before) return false;

    std::thread writer([&] {
        for (int i = 0; i < 100000; ++i)
            e.clock_counter.store((i & 1) ? after : before, std::memory_order_relaxed);
    });
    bool valid = true;
    for (int i = 0; i < 100000; ++i) {
        const uint64_t now = e.clock_now();
        if (now != before && now != after) valid = false;
    }
    writer.join();
    return valid && e.clock_now() == after;
}

// The window pumps paint events while the recorder finishes, after stop
// has freed the surface. Exercise the same path without Qt or an encoder.
bool check_late_repaint(const std::string &work_path, const std::string &data_path)
{
    NullRenderer renderer;
    Emulator e(work_path, data_path, "", "", &renderer);
    e.set_audio_enabled(false);
    if (!e.load_config("../tests/files/cpu-static.cfg")) return false;
    auto *display = dynamic_cast<GenericDisplay *>(e.dm->get_device_by_name("display"));
    if (!display) return false;
    e.init_video(nullptr);
    if (!display->has_valid_renderer()) return false;
    e.run();
    e.invoke([] {});
    e.stop_emulation();
    if (display->has_valid_renderer() || renderer.get_buffer()) return false;
    e.resize_screen();
    if (display->present(true)) return false;
    e.init_video(nullptr);
    const bool resumed = display->present(true);
    e.stop_video();
    return resumed && !display->has_valid_renderer() && !renderer.get_buffer();
}

// Scripts see individual fields and the compact register log, not the
// numeric rows (including the binary column) used by RegistersView.
bool check_vm2_debug_registers(const std::string &work_path, const std::string &data_path)
{
    NullRenderer renderer;
    Emulator e(work_path, data_path, "", "", &renderer);
    e.set_audio_enabled(false);
    if (!e.load_config("../tests/files/pk11-cpu.ext")) return false;
    auto *cpu = dynamic_cast<CPU *>(e.dm->get_device_by_name("cpu"));
    auto *ram = dynamic_cast<RAM *>(e.dm->get_device_by_name("halt-ram"));
    if (!cpu || !ram) return false;
    // Reset reads the vector from console memory in both modes.
    ram->set_value_word(0, 01000);
    for (unsigned psw : {0601u, 0201u}) {
        ram->set_value_word(2, psw);
        cpu->reset(true);
        cpu->m_debug = DEBUG_STOPPED;
        cpu->execute();
        cpu->set_context_value("CPC", 012346);
        cpu->set_context_value("CPSW", 0740);
        auto rows = cpu->get_register_values();
        const auto matches = [&](const char *name, unsigned value) {
            for (const auto &r : rows)
                if (r.name == name) return r.bits == 16 && r.value == value;
            return false;
        };
        if (!matches("PSW", psw) || !matches("PC", 01000) ||
            !matches("CPC", 012346) || !matches("CPSW", 0740)) return false;
        // Try changing both the carry and the displayed mode bit.
        cpu->set_context_value("PSW", psw ^ 0401);
        rows = cpu->get_register_values();
        if (!matches("PSW", psw ^ 1) || !matches("CPSW", 0740)) return false;
    }
    return true;
}

// Scripts can inspect the instruction, but cannot call the debugger's
// byte editor or ask whether it would accept a write.
bool check_mmu_editor(const std::string &work_path, const std::string &data_path)
{
    NullRenderer renderer;
    Emulator e(work_path, data_path, "", "", &renderer);
    e.set_audio_enabled(false);
    if (!e.load_config("../tests/files/cpu-disasm.ext")) return false;
    bool ok = true;
    for (const char *name : {"vm3", "f11"}) {
        CPU *cpu = dynamic_cast<CPU *>(e.dm->get_device_by_name(name));
        if (!cpu || !cpu->mm) return false;
        cpu->set_context_value("PSW", 0);
        cpu->set_context_value("KPAR2", 0);
        cpu->set_context_value("SR0", 1);
        const auto state = [&]() {
            DeviceFieldValue out;
            for (const char *field : {"mmu", "pdr", "traps"})
                if (!cpu->get_field(field, 0, 0, out)) ok = false;
            return out.values;
        };
        // Wider debugger addresses remain physical even with the MMU enabled.
        if (!cpu->mem_writable(0x10000) || !cpu->poke_mem(0x10000, 0x56) ||
            cpu->mm->get_direct(0x10000) != 0x56 || cpu->peek_mem(0x10000) != 0x56) return false;
        // No mapping, beyond the first 64 bytes, and a valid mapping to zero.
        for (unsigned pdr : {0u, 6u, 077406u}) {
            cpu->set_context_value("KPDR2", pdr);
            const unsigned va = pdr == 6 ? 040100 : 040000;
            const bool mapped = pdr == 077406;
            if (!cpu->mm->poke(0, 0x12)) return false;
            const auto before = state();
            const unsigned read = cpu->peek_mem(va);
            const bool writable = cpu->mem_writable(va);
            const bool written = cpu->poke_mem(va, 0x34);
            const unsigned byte = cpu->mm->get_direct(0);
            if (read != (mapped ? 0x12u : 0xFFu) || writable != mapped || written != mapped ||
                byte != (mapped ? 0x34u : 0x12u) || before != state()) {
                std::cout << name << " KPDR2=" << pdr << " read=" << read << " writable=" << writable
                          << " written=" << written << " RAM[0]=" << byte << std::endl;
                ok = false;
            }
        }
    }
    return ok;
}

// SYNC freezes the responder and offset, but DIN must see fresh data.
// Invalidate and refill the same cache entry while a transfer is pending.
bool check_bus_selection(const std::string &work_path, const std::string &data_path)
{
    NullRenderer renderer;
    Emulator e(work_path, data_path, "", "", &renderer);
    e.set_audio_enabled(false);
    if (!e.load_config("../tests/files/cpu-static.cfg")) return false;

    EmulatorConfigDevice cfg("test-map", "memory-mapper");
    cfg.add_parameter("cancelinit", "", "_256", "", "");
    cfg.add_parameter("@memory", "[*][_0-_511]", "ram", "[_512]", "");
    cfg.add_parameter("@memory", "[_0-_511]", "ram", "[_0]", "");
    cfg.add_parameter("@memory", "[_512-_1023]", "ram", "", "mode=w");
    cfg.add_parameter("@memory", "[_1024-_1535]", "ram", "[_0]", "or_read=1,through=1");
    cfg.add_parameter("@memory", "[_1024-_1535]", "ram", "[_512]", "");
    InterfaceManager interfaces(e.dm);
    MemoryMapper mapper(&interfaces, &cfg);
    if (!mapper.load_config(e.get_system_data())) return false;
    mapper.reset(true);

    const auto before = mapper.select_bus(2, false);
    const auto pending = mapper.select_bus(2, true);
    mapper.select_bus(256, false);
    const auto after = mapper.select_bus(2, false);
    pending.write(2, 16, 0x1234);
    mapper.write_word(2, 0x4001);
    if (before.read(2, 16) != 0x1234 || after.read(2, 16) != 0x4001) return false;

    const auto ack = mapper.select_bus(512, false);
    const auto missing = mapper.select_bus(1536, false);
    if (ack.device || ack.timeout || ack.read(512, 16) != 0xffff || !missing.timeout) return false;
    if (mapper.select_bus(1026, false).read(1026, 16) != 0x5235) return false;
    mapper.select_bus(1026, true).write(1026, 16, 0x5678);
    return before.read(2, 16) == 0x5678 && after.read(2, 16) == 0x5678;
}

// A guest cannot observe the individual clock() calls or supply a shorter
// completion count than the prefix already delivered by the bus.
bool check_instruction_clock(const std::string &work_path, const std::string &data_path)
{
    struct Probe : ComputerDevice {
        Probe(InterfaceManager *im, EmulatorConfigDevice *cd) : ComputerDevice(im, cd) {
            m_clocked = true;
        }
        bool whole = false, change = false;
        std::vector<unsigned> calls;
        std::string *trace = nullptr;
        bool select_instruction_clock() override { return whole; }
        bool has_clock_events() const override { return true; }
        unsigned clocks_to_event() const override { return whole ? 1 : UINT_MAX; }
        void clock(unsigned n) override {
            calls.push_back(n);
            if (trace) *trace += name + std::to_string(n) + " ";
            if (change) {
                change = false;
                whole = !whole;
                im->dm->request_clock_rebuild();
            }
        }
    };
    NullRenderer renderer;
    EmulatorConfigDevice a("bus", "clock-probe"), b("step", "clock-probe");
    std::vector<EmulatorConfigDevice> extra;
    std::string trace;
    Emulator e(work_path, data_path, "", "", &renderer);
    e.set_audio_enabled(false);
    if (!e.load_config("../tests/files/cpu-static.cfg")) return false;
    DeviceManager &dm = *e.dm;
    dm.register_device(a.type, [](InterfaceManager *im, EmulatorConfigDevice *cd) -> ComputerDevice * {
        return new Probe(im, cd);
    });
    InterfaceManager interfaces(&dm);
    if (!dm.add_device(&interfaces, &a) || !dm.add_device(&interfaces, &b)) return false;
    auto &bus = *static_cast<Probe *>(dm.get_device_by_name(a.name));
    auto &step = *static_cast<Probe *>(dm.get_device_by_name(b.name));
    step.whole = true;
    dm.rebuild_clock_lists();
    CPU *cpu = dm.get_cpus().front();
    if (dm.clocks_to_event(cpu) != 1) return false;
    dm.clock(0, 0);
    for (unsigned n : {10u, 8u, 6u}) {
        dm.clock_to(cpu, 3);
        dm.clock_to(cpu, 8);
        dm.clock(0, n);
    }
    if (bus.calls != std::vector<unsigned>{3,5,2,3,5,3,5} ||
        step.calls != std::vector<unsigned>{10,8,8}) return false;

    // Swap policies during the first prefix. The remainder still uses
    // the old lists. Only the following instruction sees the swap.
    bus.change = step.change = true;
    bus.calls.clear();
    step.calls.clear();
    for (int i = 0; i < 2; ++i) {
        dm.clock_to(cpu, 2);
        dm.clock(0, 7);
    }
    if (bus.calls != std::vector<unsigned>{2,5,7} || step.calls != std::vector<unsigned>{7,2,5})
        return false;

    // Cross a full unrolled group and its tail. E carries the first three
    // cycles into the remaining five. Only bus takes the whole instruction.
    bus.trace = step.trace = &trace;
    for (char id = 'A'; id <= 'I'; ++id)
        extra.emplace_back(std::string(1, id), a.type);
    for (auto &cd : extra) {
        if (cd.name == "E") cd.add_parameter("clock", "", "1/4", "", "");
        if (!dm.add_device(&interfaces, &cd)) return false;
        static_cast<Probe *>(dm.get_device_by_name(cd.name))->trace = &trace;
    }
    dm.rebuild_clock_lists();
    dm.clock_to(cpu, 3);
    dm.clock_to(cpu, 3);
    dm.clock_to(cpu, 2);
    dm.clock(0, 8);
    return trace == "step3 A3 B3 C3 D3 F3 G3 H3 I3 "
                    "step5 A5 B5 C5 D5 E2 F5 G5 H5 I5 bus8 ";
}

// Check the requested period before the host can negotiate a different one.
// The console targets use the desktop default of 10 ms.
bool check_audio_period()
{
    struct Period { unsigned rate; int ms; unsigned native_frames, sdl_frames; };
    const Period cases[] = {
        {22050,   0,  220,  256},  // default
        {44100,   1,  441,  512},  // out of range on either side
        {48000, 201,  480,  512},
        { 8000,   2,   32,   64},  // minimum
        {32000,   8,  256,  256},  // already a power of two
        {44100,   8,  352,  512},  // same setting after a rate change
        {22050, 200, 4410, 8192}
    };
    for (const Period &p : cases) {
#ifdef USE_SDL_AUDIO
        const unsigned expected = p.sdl_frames;
#else
        const unsigned expected = p.native_frames;
#endif
        if (AudioDriver::period_samples(p.rate, p.ms) != expected) return false;
    }
    return true;
}

// Video capture takes samples even when playback is closed and muted.
// Compare constant-level intervals with a reference clocked tick by tick.
bool check_partial_samples()
{
    struct Probe : GenericSound {
        Probe(EmulatorConfigDevice *cd) : GenericSound(nullptr, cd) {
            m_system_clock = 1000003; // fractional ticks per sample
            set_filter(5000);
            set_muted(true);
        }
        int16_t level = 0;
        int16_t calc_sound_value() override { return level; }
        void interval(unsigned ticks) {
            if (accumulate_partial(ticks, level)) return;
            while (ticks) {
                const unsigned n = sample_span(ticks);
                clock(n);
                ticks -= n;
            }
        }
    };
    EmulatorConfigDevice config("probe", "sample-probe");
    Probe reference(&config), batched(&config);
    for (int pass = 0; pass < 2; ++pass) {
        reference.begin_video_capture();
        batched.begin_video_capture();
        for (unsigned i = 0; i < 200; ++i) {
            reference.level = batched.level = (i & 1) ? 12345 : -23456;
            const unsigned n = (i % 5 == 0) ? 73 : i % 17 + 1;
            for (unsigned j = 0; j < n; ++j) reference.clock(1);
            batched.interval(n);
        }
        std::vector<int16_t> expected, actual;
        reference.take_video_samples(expected);
        batched.take_video_samples(actual);
        if (expected.empty() || expected != actual) return false;
        reference.end_video_capture();
        batched.end_video_capture();
        // No consumer during the gap. The partial sample must survive.
        reference.clock(41);
        batched.interval(41);
    }
    return true;
}

// A WAV cannot tell which thread changed the mute flag. Use a stopped CPU
// just to keep the real dispatch loop alive, without opening an audio device.
bool check_mute_thread(const std::string &work_path, const std::string &data_path)
{
    struct Probe : GenericSound {
        using GenericSound::GenericSound;
        std::thread::id owner, writer;
        bool value = false;
        int16_t calc_sound_value() override { return 0; }
        void reset(bool) override { owner = std::this_thread::get_id(); }
        void set_muted(bool on) override {
            writer = std::this_thread::get_id();
            value = on;
        }
    };
    NullRenderer renderer;
    EmulatorConfigDevice config("probe", "mute-probe");
    Emulator e(work_path, data_path, "", "", &renderer);
    e.set_audio_enabled(false);
    if (!e.load_config("../tests/files/cpu-static.cfg")) return false;
    e.dm->register_device(config.type, [](InterfaceManager *im, EmulatorConfigDevice *cd) -> ComputerDevice * {
        return new Probe(im, cd);
    });
    if (!e.dm->add_device(nullptr, &config)) return false;
    Probe *probe = static_cast<Probe *>(e.dm->get_device_by_name(config.name));
    e.set_muted(true);
    if (!probe->value || probe->writer != std::this_thread::get_id()) return false;
    e.init_video(nullptr);
    e.run();
    e.invoke([] {}); // Wait for reset before simulating a live button press.
    e.set_muted(false);
    e.stop_emulation();
    return !probe->value && probe->writer == probe->owner && probe->owner != std::this_thread::get_id();
}

// Script input already runs on the emulation thread. Exercise the window's
// entry points, including an implicit release on focus loss.
bool check_host_key_thread(const std::string &work_path, const std::string &data_path)
{
    struct Probe : Keyboard {
        using Keyboard::Keyboard;
        std::thread::id owner;
        std::string events;
        void reset(bool) override { owner = std::this_thread::get_id(); }
        void key_down(unsigned) override { note('D'); }
        void key_up(unsigned) override { note('U'); }
        void note(char event) {
            events += std::this_thread::get_id() == owner ? event : '!';
        }
    };
    NullRenderer renderer;
    EmulatorConfigDevice config("keyboard", "key-probe");
    Emulator e(work_path, data_path, "", "", &renderer);
    e.set_audio_enabled(false);
    if (!e.load_config("../tests/files/cpu-static.cfg")) return false;
    // run() looks up the keyboard by name. Leave the original device wired.
    e.dm->get_device_by_name("keyboard")->name = "unused-keyboard";
    InterfaceManager interfaces(e.dm);
    e.dm->register_device(config.type, [](InterfaceManager *im, EmulatorConfigDevice *cd) -> ComputerDevice * {
        return new Probe(im, cd);
    });
    if (!e.dm->add_device(&interfaces, &config)) return false;
    Probe *probe = static_cast<Probe *>(e.dm->get_device_by_name(config.name));
    ScriptRecorder *recorder = e.script_recorder();
    e.init_video(nullptr);
    e.run();
    e.invoke([] {});
    e.host_key(EmuKey::Left, 0, 0, true);
    e.host_key(EmuKey::Left, 0, 0, false);
    e.host_key(EmuKey::Right, 0, 0, true);
    e.release_host_keys();

    // Two physical Shifts are one logical press. On focus loss the remaining
    // scan code differs from the first, but the recorder must pair them now.
    recorder->begin(e.clock_now(), e.ticks_per_ms(), "");
    auto shift = [&](unsigned scan, bool down) {
        e.host_key(EmuKey::Shift, scan, 0, down);
        e.record_key(EmuKey::Shift, scan, down);
    };
    shift(42, true);
    shift(54, true);
    shift(42, false);
    e.release_host_keys();
    const auto &commands = e.script_engine()->get_commands();
    const bool paired = commands.size() == 1 && commands[0].verb == SCRIPT_CMD_KEY
                        && commands[0].args.size() == 3 && commands[0].args[2] == "shift";
    recorder->end(e.clock_now());
    e.stop_emulation();
    return paired && probe->events == "DUDUDU" && probe->owner != std::this_thread::get_id();
}

int run_selftest(const std::string &work_path, const std::string &data_path, const std::string &exe)
{
    std::vector<std::string> files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(work_path, ec), end; it != end; it.increment(ec))
    {
        if (ec) break;
        const std::string ext = dsk_tools::to_lower(it->path().extension().string());
        if (it->is_regular_file(ec) && (ext == ".cfg" || ext == ".ext"))
            files.push_back(it->path().generic_u8string());
    }
    std::sort(files.begin(), files.end());

    if (files.empty())
    {
        std::cout << "No configurations found in " << work_path
                  << " - run from the deploy directory or pass --workdir" << std::endl;
        return 2;
    }

    unsigned int failed = 0;
    for (size_t i = 0; i < files.size(); i++)
    {
        std::string message;
        if (check_config_round_trip(files[i], work_path, message)) continue;
        std::cout << "FAIL " << files[i] << ": " << message << std::endl;
        failed++;
    }
    std::cout << "config round trip: " << (files.size() - failed) << " of " << files.size()
              << " configurations" << (failed ? " - FAILED" : " - ok") << std::endl;

    std::string message;
    const bool zip_ok = check_zip_writer(message);
    if (!zip_ok) { std::cout << "FAIL zip: " << message << std::endl; failed++; }
    std::cout << "zip writer: " << (zip_ok ? "ok" : "FAILED") << std::endl;

    message.clear();
    bool ext_ok = check_ext_serialization(message);
    if (ext_ok) ext_ok = check_editor(message);
    if (!ext_ok) { std::cout << "FAIL ext devices: " << message << std::endl; failed++; }
    std::cout << "extension device blocks: " << (ext_ok ? "ok" : "FAILED") << std::endl;

    message.clear();
    const bool vm1_ok = check_vm1_forms(message);
    if (!vm1_ok) { std::cout << "FAIL vm1 timing: " << message << std::endl; failed++; }
    std::cout << "К1801ВМ1 form decoder: " << (vm1_ok ? "ok" : "FAILED") << std::endl;

    message.clear();
    const bool vm2_ok = check_vm2_forms(message);
    if (!vm2_ok) { std::cout << "FAIL vm2 timing: " << message << std::endl; failed++; }
    std::cout << "КМ1801ВМ2 form decoder and fetch: " << (vm2_ok ? "ok" : "FAILED") << std::endl;

    message.clear();
    const bool reply_ok = check_vm2_reply(message);
    if (!reply_ok) { std::cout << "FAIL vm2 RPLY: " << message << std::endl; failed++; }
    std::cout << "КМ1801ВМ2 RPLY: " << (reply_ok ? "ok" : "FAILED") << std::endl;

    message.clear();
    const bool console_ok = vm2_checks::check(message);
    if (!console_ok) { std::cout << "FAIL vm2 console: " << message << std::endl; failed++; }
    std::cout << "КМ1801ВМ2 console and IAKO: " << (console_ok ? "ok" : "FAILED") << std::endl;

    message.clear();
    const bool disasm_ok = check_disassembly(data_path, message);
    if (!disasm_ok) { std::cout << "FAIL disassembly: " << message << std::endl; failed++; }
    std::cout << "debugger listing: " << (disasm_ok ? "ok" : "FAILED") << std::endl;

    const bool regs_ok = check_vm2_debug_registers(work_path, data_path);
    if (!regs_ok) failed++;
    std::cout << "VM2 debugger registers: " << (regs_ok ? "ok" : "FAILED") << std::endl;

    const bool editor_ok = check_mmu_editor(work_path, data_path);
    if (!editor_ok) failed++;
    std::cout << "VM3/F-11 debugger writes: " << (editor_ok ? "ok" : "FAILED") << std::endl;

    const bool clock_ok = check_clock_publication();
    if (!clock_ok) failed++;
    std::cout << "machine clock publication: " << (clock_ok ? "ok" : "FAILED") << std::endl;

    const bool selection_ok = check_bus_selection(work_path, data_path);
    if (!selection_ok) failed++;
    std::cout << "mapper bus selection: " << (selection_ok ? "ok" : "FAILED") << std::endl;

    const bool instruction_ok = check_instruction_clock(work_path, data_path);
    if (!instruction_ok) failed++;
    std::cout << "instruction clock: " << (instruction_ok ? "ok" : "FAILED") << std::endl;

    const bool process_ok = check_video_process(exe);
    if (!process_ok) failed++;
    std::cout << "video encoder process: " << (process_ok ? "ok" : "FAILED") << std::endl;

    const bool repaint_ok = check_late_repaint(work_path, data_path);
    if (!repaint_ok) failed++;
    std::cout << "repaint after video stop: " << (repaint_ok ? "ok" : "FAILED") << std::endl;

    const bool period_ok = check_audio_period();
    if (!period_ok) failed++;
    std::cout << "audio device period: " << (period_ok ? "ok" : "FAILED") << std::endl;

    const bool samples_ok = check_partial_samples();
    if (!samples_ok) failed++;
    std::cout << "partial sound samples: " << (samples_ok ? "ok" : "FAILED") << std::endl;

    const bool mute_ok = check_mute_thread(work_path, data_path);
    if (!mute_ok) failed++;
    std::cout << "mute thread: " << (mute_ok ? "ok" : "FAILED") << std::endl;

    const bool keys_ok = check_host_key_thread(work_path, data_path);
    if (!keys_ok) failed++;
    std::cout << "host key thread: " << (keys_ok ? "ok" : "FAILED") << std::endl;

    message.clear();
    const bool rate_ok = check_rate_match(message);
    if (!rate_ok) { std::cout << "FAIL sound rate: " << message << std::endl; failed++; }
    std::cout << "sound rate match: " << (rate_ok ? "ok" : "FAILED") << std::endl;

    return failed ? 1 : 0;
}

} // namespace

int main(int argc, char *argv[])
{
    const auto args = utf8_arguments(argc, argv);
    if (args.size() > 2 && args[1] == "-hide_banner" && args[2] == "-nostdin")
        return test_encoder(args);
    const auto program = fs::u8path(args[0]);
    const auto exe = program.has_parent_path() ? fs::absolute(program).u8string() : args[0];
    if (args.size() == 3 && args[1] == "--workdir")
    {
        std::error_code ec;
        fs::current_path(fs::u8path(args[2]), ec);
        if (ec)
        {
            std::cerr << "Unable to change the working directory to " << args[2] << std::endl;
            return 2;
        }
    }
    else if (args.size() != 1)
    {
        const bool help = args.size() == 2 && (args[1] == "--help" || args[1] == "-h");
        (help ? std::cout : std::cerr) << "Usage: eCat3-selftest [--workdir <deploy>]\n";
        return help ? 0 : 2;
    }

    const std::string root = fs::current_path().generic_u8string();
    return run_selftest(root + "/computers/", root + "/data/", exe);
}
