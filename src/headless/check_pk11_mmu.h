// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: S04 independent address/WE vectors, mapper caching and state checks.

#pragma once

#include <memory>
#include <stdexcept>
#include "emulator/emulator.h"
#include "emulator/state.h"
#include "emulator/devices/specific/pk11_mmu.h"
#include "headless/pk11_mmu_vectors.h"

namespace pk11_mmu_checks {
inline void need(bool ok, const char *why) { if (!ok) throw std::runtime_error(why); }
inline void good(const emulator::Result &r) { if (!r) throw std::runtime_error(r.message); }

struct Rig {
    EmulatorConfig config;
    SystemData sd;
    std::unique_ptr<InterfaceManager> im;
    std::unique_ptr<DeviceManager> dm;
    MemoryMapper *map;
    PK11MMU *mmu;
    RAM *ram;
    AddressableDevice *mode;
    explicit Rig(unsigned int size = 0x100000, bool video = false) {
        const std::string text = "system { radix = 8 }\n"
            "cpu : 1801vm2 { clock = _8000000\n stopped = 1 }\n"
            "ram : ram { size = _" + std::to_string(size) + "\n fill = 0 }\n"
            "rom : rom { size = _16384\n fill = $A5 }\n"
            "mode : port { size = _1\n default = 0 }\n"
            "mmu : pk11-mmu { ram = ram\n ~mode = mode.value[0] }\n"
            "mapper : memory-mapper { ~config[0] = mode.value[0]\n"
            "@memory[1:1][&000000-&037777] = rom {mode = r, strict = 1}\n"
            "@memory[&000000-&157777] = mmu {routed = 1}\n"
            "@memory[&161200-&161277] = mmu[&161200]\n"
            "@memory[&174000-&177677] = mmu[&174000] {routed = 1}\n}\n";
        good(config.load_from_text(text + (video ? "display : pk11-display { mmu = mmu }\n" : "")));
        dm.reset(new DeviceManager()); im.reset(new InterfaceManager(dm.get()));
        register_all_devices(dm.get());
        for (unsigned int n = 0; n < config.get_devices_count(); ++n)
            if (!config.get_device(n)->type.empty()) good(dm->add_device(im.get(), config.get_device(n)));
        sd.radix = 8; good(dm->load_devices_config(&sd)); dm->reset_devices(true);
        map = dynamic_cast<MemoryMapper*>(dm->get_device_by_name("mapper"));
        mmu = dynamic_cast<PK11MMU*>(dm->get_device_by_name("mmu"));
        ram = dynamic_cast<RAM*>(dm->get_device_by_name("ram"));
        mode = dynamic_cast<AddressableDevice*>(dm->get_device_by_name("mode"));
        select(false);
    }
    void select(bool halt) { mode->set_value(0, halt ? 1 : 0); }
    void reg(bool user, unsigned int n, unsigned int value) { map->write_word((user ? 0161220 : 0161200) + 2*n, value); }
    unsigned int field(const char *name) {
        DeviceFieldValue v; need(mmu->get_field(name, 0, 0, v) && v.values.size() == 1, name); return v.values[0];
    }
    std::string save() {
        StateWriter w(8);
        for (ComputerDevice *d : {static_cast<ComputerDevice*>(mmu), static_cast<ComputerDevice*>(mode), static_cast<ComputerDevice*>(ram)}) {
            w.begin_device(d->name, d->type); d->save_state(w); w.end_device();
        }
        return w.text();
    }
    void restore(const std::string &text) {
        EmulatorConfig saved; good(saved.load_from_text(text));
        for (unsigned int n = 0; n < saved.get_devices_count(); ++n) {
            EmulatorConfigDevice *cd = saved.get_device(n); StateReader reader(cd, &sd);
            good(dm->get_device_by_name(cd->name)->load_state(reader));
        }
        for (unsigned int n = 0; n < dm->device_count; ++n) dm->get_device(n)->device->state_restored();
    }
};

inline bool check(std::string &message)
{
    std::string stage = "module wiring";
    try {
        const unsigned int sizes[] = {0x80000, 0x100000, 0x200000, 0x400000};
        const unsigned int probes[] = {0, 0x80000, 0x200000, 0x280000};
        const unsigned int offsets[4][4] = {{0,0,~0u,~0u}, {0,0,0x80000,0x80000},
            {0,0x80000,~0u,~0u}, {0,0x80000,0x200000,0x280000}};
        unsigned int address_checks = 0;
        for (unsigned int s = 0; s < 4; ++s) {
            Rig r(sizes[s]);
            for (unsigned int p = 0; p < 4; ++p) {
                need(r.mmu->physical_offset(probes[p]) == offsets[s][p], "pair selection");
                if (offsets[s][p] != ~0u) r.ram->get_buffer()[offsets[s][p]] = static_cast<uint8_t>(17+p);
            }
            need(r.mmu->physical_offset(0x400000) == ~0u, "out of physical bus");
            stage = "P1/P3 pin vectors, size " + std::to_string(sizes[s]);
            for (unsigned int halt = 0; halt < 2; ++halt) {
                r.select(halt != 0);
                for (unsigned int n = 0; n < 7; ++n)
                    for (unsigned int b = 0; b < 1024; ++b) {
                        r.reg(!halt, n, b << 4);
                        for (unsigned int half = 0; half < 2; ++half)
                            for (unsigned int edge = 0; edge < 2; ++edge) {
                                const unsigned int va = (n << 13) | (half << 12) | (edge ? 4095 : 0);
                                const unsigned int pa = (pk11_mmu_vectors::blocks[b*2+half] << 12) | (edge ? 4095 : 0);
                                if (r.mmu->physical_address(va) != pa)
                                    throw std::runtime_error("map=" + std::to_string(halt) + " window=" + std::to_string(n) +
                                        " base=" + std::to_string(b) + " va=" + std::to_string(va) + " expected pa=" +
                                        std::to_string(pa) + " actual=" + std::to_string(r.mmu->physical_address(va)));
                                ++address_checks;
                                if (halt && n < 2) { need(r.map->read(va) == 0xA5, "HALT ROM selection"); continue; }
                                // Independent dense-storage calculation by installed module pair.
                                const unsigned int pair = pa / 0x200000;
                                const unsigned int pair_size = s < 2 ? 0x80000 : 0x200000;
                                const bool installed = pair == 0 || s == 1 || s == 3;
                                const unsigned int index = pair * pair_size + (pa % pair_size);
                                if (installed) r.ram->get_buffer()[index] = static_cast<uint8_t>((b + n + half + edge) & 255);
                                const unsigned int expected = installed ? (b + n + half + edge) & 255 : 0;
                                need(r.map->read(va) == expected && !r.map->no_device, "CPU/bank data or absent-pair RPLY");
                                need(r.map->get_direct(va) == expected && r.mmu->physical_byte(pa) == expected, "debug/DMA physical mapping");
                            }
                    }
            }
            // Both maps' page 7 ignores the base, but still uses DIS and mask.
            for (unsigned int halt = 0; halt < 2; ++halt) {
                r.select(halt != 0); r.reg(!halt, 7, 0xFFF0);
                need(r.map->read_word(halt ? 0161216 : 0161236) == 0xFFF0, "all 16 register bits");
                r.ram->get_buffer()[0x800] = 0xAB;
                need(r.map->read(0174000) == 0xAB && r.mmu->physical_address(0177560) == 0xF70, "page 7 physical bypass");
                r.reg(!halt, 7, 8);
                need(!r.map->responds(0174000, MODE_R), "page 7 DIS");
                r.map->write(0174000, 1); need(r.map->no_device && r.ram->get_direct(0x800) == 0xAB, "DIS write changed RAM");
                r.reg(!halt, 7, 1); r.map->write(0174000, 4);
                need(r.ram->get_direct(0x800) == 0xA7, "page 7 mask");
                r.reg(!halt, 7, 0);
            }
            for (unsigned int halt = 0; halt < 2; ++halt) {
                r.select(halt != 0);
                for (unsigned int n = 0; n < 7; ++n) {
                    const unsigned int va = n << 13;
                    r.reg(!halt, n, 0x10); r.ram->get_buffer()[0x1000] = 0x96;
                    need(r.map->read(va) == ((halt && n < 2) ? 0xA5 : 0x96), "pre-DIS cached data");
                    r.reg(!halt, n, 0x18);
                    r.map->read(va); need(r.map->no_device == !(halt && n < 2), "DIS versus HALT ROM");
                    r.map->write(va, 0x66); need(r.map->no_device && r.ram->get_direct(0x1000) == 0x96, "DIS write or ROM protection");
                    r.reg(!halt, n, 0x10);
                    need(r.map->read(va) == ((halt && n < 2) ? 0xA5 : 0x96) && !r.map->no_device, "DIS route re-enable");
                }
            }
            if (s == 0 || s == 2) {
                r.select(false); r.reg(true, 2, 0x2000);
                r.ram->get_buffer()[0] = 0x5A; r.ram->get_buffer()[1] = 0x5B;
                r.map->write_word(0040000, 0xFFFF);
                need(!r.map->no_device && r.map->read_word(0040000) == 0 && !r.map->no_device &&
                     r.ram->get_direct(0) == 0x5A && r.ram->get_direct(1) == 0x5B, "absent pair write aliased or timed out");
            }
        }
        need(address_checks == 229376, "address comparison count");

        stage = "rights, cached routes, boundaries";
        Rig r;
        r.select(true); r.reg(false, 2, 0x10); r.reg(true, 2, 0x30);
        r.ram->get_buffer()[0x1000] = 0x11; r.ram->get_buffer()[0x3000] = 0x33;
        need(r.map->read(0040000) == 0x11, "HALT HR2");
        r.reg(false, 2, 0x30); need(r.map->read(0040000) == 0x33, "cached base change");
        r.reg(false, 2, 0x38); r.map->read(0040000); need(r.map->no_device, "cached answer to timeout");
        r.reg(false, 2, 0x10); need(r.map->read(0040000) == 0x11 && !r.map->no_device, "cached timeout to answer");
        r.select(false); need(r.map->read(0040000) == 0x33, "cached map switch");
        r.reg(false, 2, 0xFFFF); need(!r.map->no_device && r.map->read_word(0161204) == 0x10 && r.field("denied_hr") == 1, "USER HR denial or reply");
        r.map->write_word(0161264, 0xFFFF); need(r.map->read_word(0161224) == 0xFFFF, "A5 register mirror");
        r.select(true); r.map->write_word(0161240, 0xC004);
        need(r.map->read_word(0161200) == 0xC004, "HR0 mirror/all bits");
        r.reg(false, 1, 0xF004); need(r.map->read_word(0161202) == 0xF004, "HALT HR1 write");
        const unsigned int boundary[] = {0157777,0160000,0173777,0174000,0177677,0177700,0177777};
        const bool answers[] = {true,false,false,true,true,false,false};
        for (unsigned int halt = 0; halt < 2; ++halt) {
            r.select(halt != 0); r.reg(!halt, 6, 0); r.reg(!halt, 7, 0);
            for (unsigned int i = 0; i < 7; ++i)
                for (unsigned int access : {MODE_R, MODE_W})
                    need(r.map->responds(boundary[i], access) == answers[i], "upper boundary reply");
            need(r.mmu->physical_address(0174000) == 0x800 && r.mmu->physical_address(0177677) == 0xFBF, "direct-page endpoint");
            // The last 64-byte hole shares a mapper page with responding RAM.
            r.map->read(0177600); r.map->read(0177700); need(r.map->no_device, "mixed-page cache overran RAM");
        }
        r.select(true); r.ram->get_buffer()[0] = 0x5A;
        need(r.map->read(0) == 0xA5, "ROM read"); r.map->write_word(0, 0x1234);
        need(r.map->no_device && r.ram->get_direct(0) == 0x5A && r.map->read(0) == 0xA5, "ROM write fell through");

        stage = "V4/VA/V5 exhaustive WE";
        r.select(false);
        const unsigned int reads = r.field("reads"), writes = r.field("writes");
        unsigned int mask_checks = 0;
        for (unsigned int mode = 0; mode < 4; ++mode) {
            r.reg(true, 2, mode);
            for (unsigned int lane = 0; lane < 2; ++lane)
                for (unsigned int old = 0; old < 256; ++old)
                    for (unsigned int data = 0; data < 256; ++data) {
                        uint8_t *bytes = r.ram->get_buffer(); bytes[lane] = static_cast<uint8_t>(old); bytes[1-lane] = 0x5A;
                        const unsigned int bits = pk11_mmu_vectors::enabled[mode][lane][data] >> (8*lane);
                        const unsigned int expected = (old & ~bits) | (data & bits);
                        r.map->write(0040000+lane, data);
                        need(bytes[lane] == expected && bytes[1-lane] == 0x5A, "WE or adjacent byte changed");
                        ++mask_checks;
                    }
        }
        need(mask_checks == 524288 && r.field("reads") == reads && r.field("writes") - writes == mask_checks, "hidden DATI or extra DOUT");
        const unsigned int words[] = {0, 0xFFFF, 0x0400, 0x0004, 0xA504, 0x8001};
        for (unsigned int mode = 0; mode < 4; ++mode) {
            r.reg(true, 2, mode);
            for (unsigned int va : {0040000u, 0047776u, 0050000u, 0057776u})
                for (unsigned int data : words) {
                    const unsigned int pa = r.mmu->physical_address(va);
                    r.ram->get_buffer()[pa] = 0xAB; r.ram->get_buffer()[pa+1] = 0xCD;
                    const unsigned int mask = pk11_mmu_vectors::enabled[mode][0][data & 255] | pk11_mmu_vectors::enabled[mode][1][data >> 8];
                    r.map->write_word(va, data);
                    need(r.map->get_direct(va) == (((0xCDAB & ~mask) | (data & mask)) & 255) &&
                         r.map->get_direct(va+1) == (((0xCDAB & ~mask) | (data & mask)) >> 8), "word or half-window edge WE");
                }
        }

        stage = "debug and restored derived map";
        r.select(true); r.reg(false, 6, 0x3FF1); r.reg(true, 6, 0x1018);
        r.map->read(0140000); const std::string saved = r.save();
        const unsigned int saved_reads = r.field("reads");
        for (int n = 0; n < 3; ++n) { r.map->get_direct(0140000); DeviceFieldValue out; need(r.mmu->get_field("physical", 0, 15, out), "physical field"); }
        need(saved == r.save() && r.field("reads") == saved_reads, "debug mutated state");
        r.map->write(0140000, 4); const std::string continued = r.save();
        r.select(false); r.reg(true, 6, 0); r.restore(saved);
        need(r.field("active_map") == 1 && r.mmu->physical_address(0150000) == 0x200000, "restored line or derived pages");
        r.map->write(0140000, 4); need(continued == r.save(), "state continuation differs");
        message = "229376 address comparisons; 524288 byte masks; 96 boundary words; maps, banks, permissions, cache, debug and state";
        return true;
    } catch (const std::exception &e) { message = stage + ": " + e.what(); return false; }
}
}
