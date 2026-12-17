// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Real VM2 bus, USER interception, PIC/console separation and state.

#pragma once

#include <chrono>
#include <filesystem>
#include <fstream>
#include "emulator/devices/common/byte_tap.h"
#include "emulator/devices/common/joystick.h"
#include "emulator/emu_key.h"
#include <memory>
#include <stdexcept>
#include "emulator/emulator.h"
#include "emulator/state.h"
#include "emulator/devices/common/keyboard.h"
#include "emulator/devices/cpu/k1801vm1.h"
#include "emulator/devices/specific/pk11_mmu.h"

namespace pk11_halt_checks {
inline void need(bool ok, const char *why) { if (!ok) throw std::runtime_error(why); }
inline void good(const emulator::Result &r) { if (!r) throw std::runtime_error(r.message); }

struct Rig {
    EmulatorConfig config;
    SystemData sd;
    std::unique_ptr<InterfaceManager> im;
    std::unique_ptr<DeviceManager> dm;
    k1801vm1 *cpu;
    PK11MMU *mmu;
    MemoryMapper *map;
    AddressableDevice *ram, *rom, *ppi, *pic, *stim;
    explicit Rig(const std::string &cpu_options = "", CreateDeviceFunc probe = nullptr,
                 std::initializer_list<unsigned> program = {}, bool console = false, bool video = false,
                 unsigned sel = 0, const std::string &extra_ranges = "", const std::string &input_data = "") {
        std::string text = "system { radix = 8 }\n"
            "cpu : 1801vm2 { clock = _8000000\n sel = _" + std::to_string(sel) + "\n virq_no_reply = 1\n"
            "bus_observer = mmu\n ~halt = !mmu.halt\n ~virq = !mmu.virq\n" + cpu_options + "}\n"
            "ram : ram { size = _1024k\n fill = 0 }\nrom : rom { size = _16k\n fill = 0 }\n"
            "pic : i8259 { ~ir[0] = cpu.init\n ~ir[4] = " +
            std::string(input_data.empty() ? "stim.value[4]" : "d25.irq") + " }\n"
            + (input_data.empty() ? "ppi : i8255 { ~B[0-3] = mmu.pb[0-3] }\n" :
R"(ppi : pk11-ppi {
    ~B[0-3] = mmu.pb[0-3]
    ~B[4] = 0
    ~B[5] = printer.online
    ~B[6] = !printer.ack
    ~B[7] = printer.busy
    ~slct = printer.online
    ~CH[4-7] = ppi.msd[0-3]
    ~mouse = mouse.contacts
    ~joy = joystick.out[0-5]
}
mouse : msx-mouse {
    ~strobe = ppi.mstb
    ~sample = ppi.sample
}
joystick : joystick {
    map = msx.map
    sampled = 1
}
xp7 : connector {
    devices = mouse|joystick
    default = mouse
}
printer : printer {
    ~data = ppi.pd
    ~init = !ppi.lpt[0]
    ~strobe = !ppi.lpt[1]
    char_time = _1000
    ack_time = _10
}
)") +
            "stim : port { size = _8\n default = 0 }\n"
            "mmu : pk11-mmu { ram = ram\n ~mode = cpu.halt_mode\n ~ioint = pic.int\n"
            "~pc = ppi.CL\n ~pc_enable = ppi.CL_output }\n"
            "mapper : memory-mapper { ~config[0] = cpu.halt_mode\n" + extra_ranges +
            "@memory[1:1][&000000-&037777] = rom {mode = r, strict = 1}\n"
            "@memory[&000000-&157777] = mmu {routed = 1}\n"
            "@memory[&161200-&161277] = mmu[&161200]\n"
            "@memory[&174000-&177677] = mmu[&174000] {routed = 1}\n";
        for (unsigned int n = 0; n < 8; ++n) {
            text += "@memory[&" + std::to_string(161000+n) + "-&" + std::to_string(161000+n) + "] = pic[_" + std::to_string((n/2)&1) + "]\n";
            text += "@memory[&" + std::to_string(161030+n) + "-&" + std::to_string(161030+n) + "] = ppi[_" + std::to_string(n/2) + "]\n";
        }
        if (probe) text += "@memory[&161600-&161601] = sampler\n}\nsampler : sampler {\n~init = cpu.init\n";
        text += "}\n";
        if (video) text += "display : pk11-display { mmu = mmu }\n";
        if (!input_data.empty()) {
            sd.data_path = input_data;
            text += "d25 : i8279 { ~rl = keyboard.rl\n clock = 1/4 }\n"
                    "keyboard : ms7007 { keys = pk11.keys\n ~sl = d25.sl }\n";
        }
        good(config.load_from_text(text));
        dm.reset(new DeviceManager()); im.reset(new InterfaceManager(dm.get()));
        register_all_devices(dm.get());
        if (probe) dm->register_device("sampler", probe);
        for (unsigned int n = 0; n < config.get_devices_count(); ++n)
            if (!config.get_device(n)->type.empty()) good(dm->add_device(im.get(), config.get_device(n)));
        sd.radix = 8; good(dm->load_devices_config(&sd)); dm->reset_devices(true);
        cpu = dynamic_cast<k1801vm1*>(dm->get_device_by_name("cpu"));
        mmu = dynamic_cast<PK11MMU*>(dm->get_device_by_name("mmu"));
        map = dynamic_cast<MemoryMapper*>(dm->get_device_by_name("mapper"));
        ram = device("ram"); rom = device("rom"); ppi = device("ppi"); pic = device("pic"); stim = device("stim");
        ppi->set_value(3, 0202); ppi->set_value(2, 014);
        pic->set_value(0, 022); pic->set_value(1, 0); pic->set_value(1, 0);
        put(rom, 0, {01000,0600,03000,0600});
        put(rom, 0170, {01550,0600}); put(rom, 0274, {01446,0600});
        put(rom, 01000, {012706,010000,012700,02000,000032,005000,000034,000010});
        put(rom, 01550, {000777}); put(rom, 03000, {000777});
        put(ram, 4, {06000,0}); put(ram, 06000, {000777});
        put(ram, 07560, {012345,076543,0,0});
        if (console) put(rom, 01000, {000137,02000});
        put(console ? rom : ram, 02000, program);
        // Keep the established USER phase for the bus and beam probes.
        // START itself now takes one ROM word time longer. Initialize
        // R0 at the WCPS boundary instead of executing CLR R0.
        if (!console && cpu_options.find("bus_sync = 1") != std::string::npos) {
            put(rom,01012,{000034,000010});
            until(01012,true);
            cpu->set_context_value("R0",0);
        }
        until(02000, console);
    }
    AddressableDevice *device(const char *n) { return dynamic_cast<AddressableDevice*>(dm->get_device_by_name(n)); }
    static void put(AddressableDevice *d, unsigned int a, std::initializer_list<unsigned int> words) {
        for (unsigned int w : words) { d->set_value_word(a, w, true); a += 2; }
    }
    static std::vector<unsigned int> values(ComputerDevice *d, const char *f) {
        DeviceFieldValue v; need(d->get_field(f, 0, 0, v) && v.numeric, f); return v.values;
    }
    static unsigned int field(ComputerDevice *d, const char *f) { return values(d, f).at(0); }
    unsigned int m(const char *f) { return field(mmu, f); }
    unsigned int c(const char *f) { return field(cpu, f); }
    unsigned int sp() { unsigned int value = 0; need(cpu->get_sp(value), "SP unavailable"); return value; }
    unsigned step() {
        cpu->m_debug = DEBUG_OFF;
        unsigned dt = cpu->execute();
        need(dt > 0, "CPU did not advance");
        dm->clock(0, dt);
        cpu->m_debug = DEBUG_STOPPED;
        return dt;
    }
    void until(unsigned int pc, bool halt) {
        for (unsigned int i = 0; i < 80; ++i) {
            if (cpu->get_pc() == pc && c("halt_mode") == halt) return;
            step();
        }
        throw std::runtime_error("PC boundary not reached: actual=" + std::to_string(cpu->get_pc()));
    }
    void state(bool load, std::string &text) {
        if (!load) {
            StateWriter w(8);
            for (unsigned int n = 0; n < dm->device_count; ++n) {
                ComputerDevice *d = dm->get_device(n)->device.get();
                w.begin_device(d->name, d->type); d->save_state(w); w.end_device();
            }
            text = w.text(); return;
        }
        EmulatorConfig saved; good(saved.load_from_text(text));
        for (unsigned int n = 0; n < saved.get_devices_count(); ++n) {
            EmulatorConfigDevice *cd = saved.get_device(n); StateReader reader(cd, &sd);
            good(dm->get_device_by_name(cd->name)->load_state(reader));
        }
        for (unsigned int n = 0; n < dm->device_count; ++n) dm->get_device(n)->device->state_restored();
    }
};

inline void check_xp(const std::string &data_path)
{
    Rig r("", nullptr, {013700,0177560}, false, false, 0, "", data_path);
    auto p = r.ppi;
    auto dev = [&](const char *n) { return r.dm->get_device_by_name(n); };
    auto m = dev("mouse"), pr = dev("printer");
    auto mouse = dynamic_cast<HostMouse*>(m);
    auto tap = dynamic_cast<ByteTap*>(pr);
    auto joy = dynamic_cast<Joystick*>(dev("joystick"));
    need(mouse && tap && joy, "XP5/XP7 devices");
    auto pa = [&](unsigned a) { p->set_value(0, a); };
    auto phase = [&]() { return Rig::field(m, "phase"); };
    auto pc = [&]() { return p->get_value(2); };
    auto pb = [&]() { return p->get_value(1); };
    p->set_value(3,0212);
    p->set_value(2,015);
    pa(0340); // already high at power-on
    m->clock(11999);
    mouse->move(2,-3,3);
    m->clock(1);
    pa(0360);
    need(p->get_direct(2) == 0375 && p->get_direct_word(2) == 0375 && !mouse->mouse_used(), "peek polled mouse");
    need(pc() == 0375 && pc() == 0375 && !phase() && mouse->mouse_used(), "XH");
    need(p->get_value(0) == 0220 && Rig::field(p,"a") == 0360, "live buttons vs latch");
    mouse->move(130,-130,2);
    pa(0160);
    m->clock(11999);
    need(pc() == 0355 && phase() == 1 && p->get_value(0) == 0060, "XL, button");
    std::string saved;
    r.state(false,saved);
    pa(0360); need(pc() == 015, "YH");
    pa(0160); need(pc() == 075, "YL");
    auto packet = [&]() {
        unsigned v = 0;
        for (unsigned i = 0; i < 4; ++i) {
            pa((i & 1) ? 0160 : 0360);
            const unsigned c = pc();
            need((c & 15) == 015, "CL corrupted");
            v = (v << 4) | (c >> 4);
        }
        return v;
    };
    need(packet() == 0x807f && packet() == 0xfe03, "limits or remainder");
    r.state(true,saved);
    need(pc() == 0355 && p->get_value(0) == 0160, "mouse state or held contact");
    pa(0360); need(phase() == 2 && pc() == 015, "short pause");
    r.state(true,saved);
    m->clock(1); pa(0360);
    need(phase() == 0 && pc() == 015, "timeout or queued motion restored");

    good(dev("xp7")->send_command("plug","joystick"));
    joy->key_event(EmuKey::Up,true);
    joy->key_event(EmuKey::Right,true);
    joy->key_event(EmuKey::End,true);
    joy->key_event(EmuKey::Home,true);
    r.dm->clock(0,1);
    need(!mouse->mouse_plugged() && pc() == 0155 && p->get_value(0) == 0220, "XP7 joystick");
    pa(0160); need(pc() == 0155 && p->get_value(0) == 020, "static triggers");
    good(dev("xp7")->send_command("plug","none"));
    need(pc() == 0375 && p->get_value(0) == 0160, "XP7 pull-ups");
    good(dev("xp7")->send_command("plug","mouse"));
    p->set_value(3,0232);
    pa(0377); need(p->get_value(0) == 0360, "released PA");
    p->set_value(3,0212);
    need(!p->get_value(0), "PA mode clear");
    p->set_value(2,015);
    r.step(); // USER interception keeps EF asserted throughout printing
    need(r.m("halt_req") && (r.m("pb") & 3) == 2, "no EF");
    tap->set_tap(true);
    for (unsigned bit = 0; bit < 4; ++bit) {
        pa(1u << bit);
        auto pins = Rig::values(p,"printer");
        for (unsigned i = 0; i < 4; ++i)
            need(pins[i+1] == unsigned(i != (bit < 2 ? bit : 5-bit)), "D22 inversion or crossover");
    }
    // The preceding PA1 pulse printed the cold D27 value.
    pr->clock(8000);
    std::vector<uint8_t> bytes;
    tap->take_tap(bytes);
    need(bytes == std::vector<uint8_t>{0}, "D22 single strobe");
    p->set_value_word(1,0xff41);
    mouse->move(0,0,3); m->clock(1);
    pa(0162); pa(0162);
    p->set_value(1,0x42);
    pa(0160); pa(0162);
    need(p->get_value(0) == 022 && pb() == (0340 | r.m("pb")), "busy + triggers");
    pr->clock(7919);
    need((pb() & 0300) == 0300, "early ACK");
    pr->clock(1);
    need((pb() & 0360) == 0240, "missing ACK");
    r.state(false,saved);
    pr->clock(80);
    p->set_value(1,0);
    r.state(true,saved);
    pr->clock(79);
    need((pb() & 0360) == 0240, "ACK state");
    pr->clock(1);
    need((pb() & 0360) == 0140, "ready");
    pa(0162); pa(0160); pa(0162);
    pa(0163);
    need((pb() & 0360) == 0140, "PRST");
    pa(0161); pa(0163);
    good(pr->send_command("plug","0"));
    pa(0160); pa(0162);
    need(p->get_value(0) == 0142 && (pb() & 0360) == 0100, "absent printer");
    p->reset(false);
    need(Rig::field(pr,"printed") == 3 && r.m("halt_req") && (r.m("pb") & 3) == 2, "reset or EF lost");
    tap->take_tap(bytes);
    need(bytes == std::vector<uint8_t>({0x41,0x42}), "D27 or duplicated output");

    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("ecat3-xp5-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    need(fs::create_directory(dir), "temporary XP5 directory");
    const auto path = dir / "print.bin";
    std::ofstream(path,std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    std::ifstream file(path,std::ios::binary);
    const bool ok = file.get() == 'A' && file.get() == 'B' && file.get() == EOF;
    file.close();
    fs::remove(path);
    fs::remove(dir);
    need(ok, "XP5 file");
}

inline void check_input(const std::string &data_path)
{
    Rig r("", nullptr, {013700,0177560}, false, false, 0, "", data_path);
    auto d = r.device("d25");
    auto k = dynamic_cast<Keyboard*>(r.dm->get_device_by_name("keyboard"));
    need(k && k->key_ids().size() == 88, "MS7007 layout");
    auto cmd = [&](unsigned v) { d->set_value(1,v); };
    auto requests = [&]() { return Rig::field(d,"requests"); };
    auto init = [&]() { cmd(014); cmd(050); cmd(0360); };

    // One input clock before accepting row 7. A USER read sets EF.
    // Complete the scan before the CPU enters the console.
    init();
    k->key_event_id("key_a",true);
    d->clock(4095);
    need(!requests() && Rig::values(d,"scan")[1] == 7, "early scan IRQ");
    r.step();
    need(requests() == 1 && r.m("halt_req"), "D25 missed EF");
    r.step();
    need(r.cpu->get_pc() == 01550 && r.m("pb") == 016 && Rig::field(r.pic,"irr") == 020,
         "live IR4 + EF");
    r.map->write_word(0161200,0);
    need(r.m("halt_req") && r.m("pb") == 017, "EF cleared keyboard request");
    r.pic->set_value(0,014);
    need(r.pic->get_direct(0) == 0204 && r.pic->get_value(0) == 0204, "D25 Poll");
    r.pic->set_value(0,040);
    cmd(0120);
    for (int i=0; i<3; ++i) need(!d->get_value(0), "prefix");
    k->key_event_id("key_a",false);
    d->clock(4096 + 73);
    need(d->get_value(1) == 0100 && d->get_direct(0) == 3 && requests() == 1, "overrun");
    std::string saved;
    r.state(false,saved);
    for (int split=0; split<2; ++split) {
        if (split) r.state(true,saved);
        need(d->get_value(1) == 0100 && d->get_direct(0) == 3 && d->get_value_word(0) == 3, "locked read");
        for (int i=4; i<8; ++i) need(!d->get_value(0), "suffix");
        need(!Rig::values(d,"sensor")[2], "sensor wrap");
        cmd(0302);
        auto scan = Rig::values(d,"scan");
        unsigned left = (8 - scan[1])*512 - scan[2];
        if (split) for (unsigned i=1; i<left; ++i) d->clock(1);
        else d->clock(left-1);
        need(requests() == 1 && !Rig::field(r.pic,"irr"), "early reissue");
        d->clock(1);
        need(requests() == 2 && Rig::field(r.pic,"irr") == 020 &&
             Rig::values(d,"rows") == std::vector<unsigned>(8,0), "release IRQ");
    }

    // Independent physical order (columns of the MS7007, not RL order).
    const char *columns[][8] = {
        {"num_comma","num_minus","stop",nullptr,"shift_1","num_7","num_8","num_9"},
        {"ar2","tab","ctrl","graf","alf","num_0","num_dot","num_enter"},
        {"semi","j","f","q","fiks","num_1","num_2","num_3"},
        {"k1","1","c","y","caret","num_4","num_5","num_6"},
        {"k2","2","u","w","s","num_plus","isp","reset"},
        {"k3","3","k","a","m","bksp","ust","pom"},
        {"4","e","p","i","space","right","enter","colon"},
        {"k4","5","n","r","t","down","up","slash"},
        {"k5","6","g","o","x","dot","under","minus"},
        {"7","lbr","l","b","left","bksl","h","0"},
        {"8","rbr","d","at","comma","v","z","9"}
    };
    const unsigned masks[] = {0100,0200,1,2,4,3,010,020,5,040,6};
    auto expect = [&](unsigned row, unsigned mask) {
        unsigned before = requests();
        cmd(0360);
        d->clock(4096);
        need(requests() == before+1, "missing contact IRQ");
        cmd(0120);
        for (unsigned i=0; i<8; ++i)
            need(d->get_value(0) == (i == row ? mask : 0), "MS7007 row or RL");
        cmd(0302);
        d->clock(8192);
        need(requests() == before+1, "repeated contact IRQ");
    };
    for (unsigned col=0; col<11; ++col) for (unsigned line=0; line<8; ++line) {
        if (!columns[col][line]) continue;
        std::string id = std::string("key_") + columns[col][line];
        k->key_event_id(id,true); expect(line,masks[col]);
        k->key_event_id(id,false); expect(line,0);
    }
    k->key_event_id("key_shift_2",true); expect(4,0100);
    k->key_event_id("key_shift_2",false); expect(4,0);
    auto host = [&](unsigned key,bool down) { k->key_event(key,key,down,true); };
    host('Q',true); host('Y',true); expect(3,3);
    host('W',true); expect(3,7);
    host('Q',false); expect(3,6);
    host('Y',false); host('W',false); expect(3,0);
    host(EmuKey::Shift,true); host(EmuKey::Shift,true); expect(4,0100);
    host(EmuKey::Shift,false);
    unsigned before = requests();
    d->clock(4096);
    need(requests() == before, "first Shift released NR");
    host(EmuKey::Shift,false); expect(4,0);

    // SL has already sampled A at 2048. Restore that partial sweep,
    // but neither the live contact nor a queued second press.
    d->reset(true);
    init();
    host('A',true);
    d->clock(2048);
    host('B',true);
    r.state(false,saved);
    d->clock(2048);
    need(Rig::values(d,"rows")[3] == 3, "changed a sampled row");
    r.state(true,saved);
    d->clock(2047);
    need(!requests(), "restored partial scan too early");
    d->clock(1);
    need(requests() == 1 && Rig::values(d,"rows")[3] == 3, "lost partial scan");
    cmd(0340);
    d->clock(4096);
    need(requests() == 2 && Rig::values(d,"rows")[3] == 0, "restored live input");

    cmd(0237); d->set_value(0,0123); d->set_value(0,0321);
    cmd(0250); cmd(0217); d->set_value(0,0254);
    cmd(0177);
    need(d->get_direct(0) == 0134 && d->get_direct_word(0) == 0134 && d->get_value(0) == 0134 && d->get_value(0) == 0321,
         "display inhibit, peek or wrap");
    cmd(0323); d->clock(127);
    need(d->get_value(1) == 0200, "early display clear");
    d->clock(1); cmd(0140);
    need(!d->get_value(1) && !d->get_value(0), "display clear");
    cmd(040); d->clock(50000);
    need(Rig::field(d,"unsupported") == 1, "zero divider");
}

inline bool check(std::string &message, const std::string &data_path)
{
    std::string stage = "capture matrix";
    try {
        struct Case { std::initializer_list<unsigned int> code; unsigned int hr0, hr1, ef, count, a, data; };
        const Case cases[] = {
            {{013700,0177560},0177560,0,2,1,07560,012345},
            {{0112737,0253,0177567},0177567,0,0,1,07566,0125400},
            {{005237,0177560},0177560,0,0,1,07560,012346},
            {{013737,0177562,0177566},0177562,0177566,0,2,07566,076543},
            {{013737,0177560,0177560},0177560,0177560,0,2,07560,012345},
            // Odd word addresses still carry A0 at SYNC; RAM ignores A0.
            {{013700,0177561},0177561,0,2,1,07560,012345},
            {{023737,0177560,0177562},0177560,0177562,2,2,07560,012345}
        };
        unsigned int row = 0;
        for (const Case &v : cases) {
            stage = "capture matrix row " + std::to_string(++row);
            Rig r; Rig::put(r.ram, 02000, v.code);
            good(r.mmu->send_command("trace", "_128")); r.step();
            const auto hr = Rig::values(r.mmu, "hr");
            need(hr[0] == v.hr0 && hr[1] == v.hr1, "HR address order or A0");
            const auto ef = Rig::values(r.mmu, "ef_pins");
            need((ef[0] | (ef[1]<<1)) == v.ef && r.m("captures") == v.count, "EF or SYNC count");
            need(r.ram->get_value_word(v.a) == v.data, "data before HALT");
            need(!r.c("halt_mode") && r.m("halt_req") && r.sp() == 010000, "interrupted inside instruction");
            std::string user_before, user_after;
            r.state(false,user_before);
            r.cpu->peek_mem(0177560); r.cpu->peek_mem(0177567); r.map->get_direct(0177560);
            r.mmu->get_direct(0177567);
            r.state(false,user_after); need(user_before == user_after, "USER peek acquired address or modified state");
            const unsigned int next = r.cpu->get_pc();
            const auto trace = Rig::values(r.mmu, "trace");
            unsigned int syncs = 0, reads = 0, writes = 0;
            for (unsigned int i = 0; i < trace.size(); i += 12)
                if (trace[i+1] >= 0174000) {
                    syncs += trace[i] == 1; reads += trace[i] == 2; writes += trace[i] == 3;
                }
            need(syncs == v.count && reads == (v.ef == 2 && v.hr1 != 0 ? 2u : 1u)
                 && writes == (v.ef == 0 ? 1u : 0u), "phase trace");
            r.step();
            need(r.c("halt_mode") && r.cpu->get_pc() == 01550 && r.c("cpc") == next && r.c("cpsw") < 0400,
                 "HALT boundary or shadows");
            need(r.sp() == 010000 && r.c("iako_count") == 0, "console entry acknowledged VIRQ or pushed stack");
            // Reads and all debugger paths are observational, including raw peeks in USER.
            std::string before, after; r.state(false, before);
            for (unsigned int a : {0161200u,0161202u,0177560u,0177567u,0177700u}) {
                r.map->get_direct(a); r.mmu->get_direct(a); r.cpu->peek_mem(a);
            }
            for (const char *f : {"hr","ur","ef_pins","trace","pb","halt_req","captures","physical"}) {
                DeviceFieldValue out; need(r.mmu->get_field(f, 0, 0, out), "peek field");
            }
            r.state(false, after); need(before == after, "debugger mutated state");
            r.map->read_word(0161200); r.map->read_word(0161202);
            need(Rig::values(r.mmu,"ef_pins") == ef, "HR read cleared EF");
            // A nonzero write to just HR0 must clear both EF, keeping HR1.
            r.map->write_word(0161200, 01234);
            need(Rig::values(r.mmu,"hr")[1] == v.hr1 && r.m("pb") == 013 && !r.m("halt_req"), "HR0 clear");
            r.state(true, before);
            need(Rig::values(r.mmu,"hr")[0] == v.hr0 && r.m("halt_req"), "capture restore");
            r.map->write_word(0161202, 04321);
            need(Rig::values(r.mmu,"hr")[0] == v.hr0 && r.m("pb") == 013 && !r.m("halt_req"), "HR1 clear");
        }
        // D37 sees MMRA2/MMRA4, but not MMRA3: HR4/5 also release EF.
        // Exercise every register/alias through real guest DOUT and START.
        for (unsigned int capture_write = 0; capture_write < 2; ++capture_write)
            for (unsigned int lane = 0; lane < 3; ++lane)
                for (unsigned int base = 0161200; base < 0161300; base += 2) {
                    const unsigned int a = base + (lane == 2 ? 1 : 0);
                    stage = "EF release address " + std::to_string(a) + " lane " +
                        std::to_string(lane) + " capture-write " + std::to_string(capture_write);
                    Rig r;
                    Rig::put(r.ram,02000,{capture_write ? 010037u : 013700u,0177560,000240});
                    r.step();
                    const auto captured = Rig::values(r.mmu,"ef_pins");
                    auto hr = Rig::values(r.mmu,"hr");
                    auto ur = Rig::values(r.mmu,"ur");
                    if ((base & 020) == 0) {
                        r.map->write_word(base,020);
                        need(Rig::values(r.mmu,"hr") == hr && Rig::values(r.mmu,"ef_pins") == captured &&
                             r.m("denied_hr") == 1, "USER HR write changed capture or lost denial");
                    }
                    r.step();
                    for (unsigned int read = 0161200; read < 0161300; read += 2) r.map->read_word(read);
                    need(Rig::values(r.mmu,"ef_pins") == captured, "register read released EF");
                    Rig::put(r.rom,01550,{lane == 0 ? 012737u : 0112737u,020,a,000010});
                    good(r.mmu->send_command("trace", "_32"));
                    const unsigned int writes = r.m("register_writes");
                    r.step();
                    // Hand-enumerated addresses, independently of the working decode.
                    const bool clear = base == 0161200 || base == 0161202 || base == 0161210 ||
                        base == 0161212 || base == 0161240 || base == 0161242 || base == 0161250 || base == 0161252;
                    const unsigned int flags = clear ? 3 : (capture_write ? 0 : 2);
                    auto &regs = (base & 020) ? ur : hr;
                    const unsigned int n = (base >> 1) & 7;
                    regs[n] = lane == 0 ? 020 : (lane == 1 ? (regs[n] & 0177400) | 020 : (regs[n] & 0377) | 010000);
                    need(Rig::values(r.mmu,"hr") == hr && Rig::values(r.mmu,"ur") == ur,
                         "register write changed another HR/UR or wrong byte");
                    const auto ef = Rig::values(r.mmu,"ef_pins");
                    need((ef[0] | (ef[1]<<1)) == flags && r.m("pb") == 010 + flags &&
                         r.m("halt_req") == !clear && r.m("register_writes") == writes + 1, "DOUT EF/PB/HALT");
                    const auto trace = Rig::values(r.mmu,"trace");
                    std::vector<unsigned int> sync;
                    unsigned int dout = 0;
                    for (unsigned int i = 0; i < trace.size(); i += 12) {
                        if (trace[i] == 1) sync.push_back(trace[i+1]);
                        if (trace[i] == 3) {
                            ++dout;
                            need(trace[i+1] == a && trace[i+3] == (lane == 0 ? 16u : 8u) &&
                                 trace[i+8] == flags, "first EF difference at guest DOUT");
                        }
                    }
                    need(sync == std::vector<unsigned int>({01550,01552,01554,a}) && dout == 1, "guest SYNC/DOUT order");
                    r.step(); r.step();
                    need(r.cpu->get_pc() == (clear ? 02006u : 01550u) && r.c("halt_mode") == !clear &&
                         r.sp() == 010000 && r.c("timeouts") == 0 && r.c("iako_count") == 0, "START repeated or lost HALT");
                }
        stage = "HR4/5 EF release keeps INT and PC2";
        for (unsigned int a : {0161210u,0161212u,0161250u,0161252u})
            for (bool irq : {false,true}) {
                Rig r; Rig::put(r.ram,02000,{013700,0177560}); r.step(); r.step();
                if (irq) r.stim->set_value(0,020);
                else r.ppi->set_value(2,010);
                r.map->write_word(a,020);
                need(Rig::values(r.mmu,"ef_pins") == std::vector<unsigned int>({1,1}) &&
                     r.m("pb") == (irq ? 017u : 003u) && r.m("halt_req") &&
                     r.c("iako_count") == 0, "EF release hid external HALT source");
            }
        stage = "two reads, third address and HALT access";
        {
            Rig r;
            for (unsigned int a : {0177560u,0177562u,0177562u}) {
                r.mmu->bus_address(a, false, 16, false, true);
                r.mmu->bus_complete(a, false, 16, 0, true);
            }
            need(Rig::values(r.mmu,"hr")[0] == 0177560 && Rig::values(r.mmu,"hr")[1] == 0177562 && r.m("pb") == 012 && r.m("captures") == 3, "read-only EF1 or third capture");
            r.step(); r.map->write_word(0161200,0); r.map->write_word(0161202,0);
            Rig::put(r.rom,01550,{013700,0177560}); r.step();
            need(r.m("captures") == 3 && r.m("pb") == 013 && Rig::values(r.mmu,"hr")[0] == 0, "HALT address captured");
        }
        stage = "MFUS/MTUS and STEP";
        {
            Rig r; Rig::put(r.ram,02000,{013700,0177560,005201,000240}); r.step(); r.step();
            r.map->write_word(0161200,0); r.map->write_word(0161202,0);
            Rig::put(r.rom,01550,{000021,000031,000016});
            r.cpu->set_context_value("R5",0177560); r.step();
            need(r.c("halt_mode") && r.m("captures") == 2 && r.cpu->get_pc() == 01552, "MFUS map or capture");
            r.cpu->set_context_value("R5",0177564); r.cpu->set_context_value("R0",0777); r.step();
            need(r.c("halt_mode") && r.m("captures") == 3 && r.ram->get_value_word(07562) == 0777 && r.m("pb") == 010, "MTUS map/capture/write");
            r.step(); need(!r.c("halt_mode") && r.cpu->get_pc() == 02004, "STEP return");
            r.step(); need(!r.c("halt_mode") && r.cpu->get_pc() == 02006, "STEP first poll");
            r.step(); need(r.c("halt_mode") && r.c("cpc") == 02006, "STEP pending level");
        }
        stage = "unanswered region";
        for (bool dis : {false,true}) {
            Rig r;
            if (dis) r.map->write_word(0161236,010);
            Rig::put(r.ram,02000,{005737,dis ? 0177560u : 0177700u}); r.step();
            need(r.m("captures") == 0 && r.m("pb") == 013 && !r.m("halt_req"), "timeout acquired artificial HR or raw HALT stuck");
            need(r.c("timeouts") == 1 && !r.c("halt_mode") && r.cpu->get_pc() == 06000 && r.sp() == 07774, "USER 004 path");
        }
        stage = "CMP source timeout before HR or Poll";
        for (bool fault : {true,false}) {
            Rig r;
            Rig::put(r.ram,02000,{021011}); // CMP (R0),(R1)
            r.cpu->set_context_value("R0",fault ? 0160000 : 04000);
            r.cpu->set_context_value("R1",0177561);
            r.step();
            need(r.m("captures") == (fault ? 0u : 1u) && r.m("halt_req") == !fault &&
                 Rig::values(r.mmu,"hr")[0] == (fault ? 0u : 0177561u), "CMP destination HR after failed source");
            r.step();
            need(r.cpu->get_pc() == (fault ? 06000 : 01550) && r.sp() == (fault ? 07774 : 010000),
                 "CMP did not reach USER 004 or normal HALT");

            Rig h;
            h.stim->set_value(0,020); h.step(); // IR4 enters HALT without acknowledging it
            need(h.cpu->get_pc() == 01550 && h.c("halt_mode"), "missing IR4 console entry");
            Rig::put(h.rom,01550,{021011});
            h.cpu->set_context_value("R0",fault ? 0160000 : 04000);
            h.cpu->set_context_value("R1",0161000);
            h.pic->set_value(0,014);
            h.step();
            need(h.cpu->get_pc() == (fault ? 03000 : 01552) && h.sp() == 010000, "CMP console 004");
            need(Rig::field(h.pic,"poll") == fault && Rig::field(h.pic,"poll_reads") == !fault &&
                 Rig::field(h.pic,"irr") == (fault ? 020u : 0u) && Rig::field(h.pic,"isr") == (fault ? 0u : 020u),
                 "CMP destination consumed Poll after failed source");
        }
        stage = "failed displacement before SXT/JSR/JMP effects";
        for (unsigned int opcode : {006770u,004770u,000170u}) {
            Rig r; Rig::put(r.ram,0,{012345}); Rig::put(r.ram,017776,{opcode});
            r.cpu->set_context_value("PC",0157776); r.cpu->set_context_value("R0",0);
            good(r.mmu->send_command("trace", "_80")); r.step();
            need(r.ram->get_value_word(0) == 012345 && r.ram->get_value_word(07776) == 0 &&
                 r.ram->get_value_word(07774) == 0160002, "bad displacement committed operand, flags or return PC");
            need(r.cpu->get_pc() == 06000 && r.sp() == 07774 && r.c("timeouts") == 1 &&
                 r.m("captures") == 0, "bad displacement 004 frame");
            const auto trace = Rig::values(r.mmu,"trace");
            std::vector<unsigned int> sync;
            for (unsigned int i = 0; i < trace.size(); i += 12)
                if (trace[i] == 1) sync.push_back(trace[i+1]);
            need(sync == std::vector<unsigned int>({0157776,0160000,07776,07774,4,6}),
                 "extra bus cycle after failed displacement");
        }
        stage = "RTI/RTT missing PC must not acknowledge Poll";
        for (unsigned int opcode : {000002u,000006u})
            for (bool fault : {true,false}) {
                Rig r; r.stim->set_value(0,020); r.step();
                Rig::put(r.rom,01550,{opcode});
                // 160776 is unanswered; the following word is PIC's Poll.
                // The control starts directly at PIC and must acknowledge it.
                r.cpu->set_context_value("SP",fault ? 0160776 : 0161000);
                r.pic->set_value(0,014);
                const unsigned int cpc = r.c("cpc"), cpsw = r.c("cpsw");
                good(r.mmu->send_command("trace", "_80")); r.step();
                need(Rig::field(r.pic,"poll") == fault && Rig::field(r.pic,"poll_reads") == !fault &&
                     Rig::field(r.pic,"irr") == (fault ? 020u : 0u) &&
                     Rig::field(r.pic,"isr") == (fault ? 0u : 020u), "failed return consumed IR4 Poll");
                if (fault) {
                    need(r.cpu->get_pc() == 03000 && r.c("halt_mode") && r.c("timeouts") == 1 &&
                         r.c("cpc") == cpc && r.c("cpsw") == cpsw, "failed return console 004");
                    const auto trace = Rig::values(r.mmu,"trace");
                    std::vector<unsigned int> sync;
                    for (unsigned int i = 0; i < trace.size(); i += 12)
                        if (trace[i] == 1) sync.push_back(trace[i+1]);
                    need(sync == std::vector<unsigned int>({01550,0160776,4,6}), "extra return bus cycle after timeout");
                }
            }
        stage = "simultaneous EF/IR4, Poll, PC2 and high impedance";
        {
            Rig r; Rig::put(r.ram,02000,{013700,0177560}); r.step(); r.stim->set_value(0,020); r.step();
            need(r.m("pb") == 016 && Rig::field(r.pic,"irr") == 020 && Rig::field(r.pic,"isr") == 0, "HALT consumed PIC");
            r.map->write_word(0161200,0); need(r.m("halt_req") && r.m("pb") == 017, "EF clear hid INT");
            r.pic->set_value(0,014);
            std::string before, after; r.state(false,before); need(r.pic->get_direct(0) == 0204, "poll peek"); r.state(false,after);
            need(before == after && r.pic->get_value(0) == 0204 && !r.m("halt_req"), "Poll side effects");
            r.pic->set_value(0,040); need(Rig::field(r.pic,"isr") == 0 && r.c("iako_count") == 0, "PIC EOI/IAKO separation");
            r.ppi->set_value(3,0202); r.ppi->set_value(2,010);
            need(r.m("halt_req") && !r.m("virq_req") && (r.m("pb") & 8) == 0, "PC2 request");
            r.ppi->set_value(2,004); need(!r.m("halt_req") && r.m("virq_req"), "C3 separation");
            r.ppi->set_value(3,0233); need(!r.m("halt_req") && !r.m("virq_req") && r.m("pb") == 013, "released C2/C3 stayed low");
        }
        stage = "MS7007 and live IR4";
        check_xp(data_path);
        check_input(data_path);
        stage = "RESET INIT retains RAM and register file";
        {
            Rig r; Rig::put(r.ram,02000,{000005}); r.map->write_word(0161224,020); r.step();
            need(r.m("pb") == 017 && Rig::field(r.pic,"irr") == 1 && r.ram->get_value_word(07560) == 012345 && Rig::values(r.mmu,"ur")[2] == 020, "INIT lost memory or IR0");
        }
        stage = "level VIRQ under mask and two vectors without a new edge";
        {
            Rig r; Rig::put(r.ram,02000,{000240,000240,000240});
            Rig::put(r.ram,060,{04000,0200}); Rig::put(r.ram,0100,{05000,0200});
            Rig::put(r.ram,04000,{005202,000002}); Rig::put(r.ram,05000,{005203,000002});
            Rig::put(r.rom,01446,{010405,000021,000032,000021,000034,000016});
            r.cpu->set_context_value("R4",060);
            r.cpu->set_context_value("PSW",0200); r.ppi->set_value(2,004); r.step(); r.step();
            need(r.c("iako_count") == 0 && r.m("virq_req"), "masked VIRQ lost");
            r.cpu->set_context_value("PSW",0); r.step();
            need(r.cpu->get_pc() == 01446 && r.c("iako_timeouts") == 1 && r.sp() == 07774 && r.c("cpc") == 02004, "first 274/stack");
            need(r.ram->get_value_word(07774) == 02004 && r.ram->get_value_word(07776) == 0, "USER frame");
            std::string saved; r.state(false,saved);
            r.until(04000,false); r.step(); r.step();
            need(r.sp() == 010000 && r.cpu->get_pc() == 02004, "first RTI");
            r.cpu->set_context_value("R4",0100);
            r.step(); need(r.cpu->get_pc() == 01446 && r.c("iako_timeouts") == 2 && r.sp() == 07774, "second level request");
            std::string second; r.state(false,second);
            r.ppi->set_value(2,014);
            r.until(05000,false); r.step(); r.step();
            need(r.sp() == 010000 && r.cpu->get_pc() == 02004 && r.c("iako_count") == 2, "second RTI");
            r.step(); need(r.c("iako_count") == 2, "phantom third request");
            r.state(true,saved); need(r.m("virq_req") && r.c("iako_timeouts") == 1 && r.sp() == 07774, "restore outstanding 274");
            r.until(04000,false); r.step(); r.step();
            r.cpu->set_context_value("R4",0100); r.step();
            need(r.cpu->get_pc() == 01446 && r.c("iako_timeouts") == 2 && r.sp() == 07774,
                 "restored level continuation");
            std::string replay; r.state(false,replay); need(replay == second, "restored continuation differs from uninterrupted machine");
        }
        message = "7 guest matrix rows, 192 register EF/START probes + 8 INT/PC2, DATIO/A0, HR clear, MFUS/MTUS, STEP, 004, EF+IR4, D25/88 keys, XP7/XP5, INIT, C2/C3, 2 level vectors, peeks/state";
        return true;
    } catch (const std::exception &e) { message = stage + ": " + e.what(); return false; }
}
} // namespace pk11_halt_checks
