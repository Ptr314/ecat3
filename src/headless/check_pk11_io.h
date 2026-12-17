// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: ROM-free PIC Poll, RTC divider, mapper and PPI invariants.

#pragma once

#include <memory>
#include <stdexcept>
#include "emulator/emulator.h"
#include "emulator/state.h"
#include "emulator/devices/common/i8259.h"
#include "emulator/devices/common/mc146818.h"

namespace pk11_io_checks {

inline void need(bool ok, const char *why) { if (!ok) throw std::runtime_error(why); }
inline void good(const emulator::Result &r) { if (!r) throw std::runtime_error(r.message); }

// Test-only consumer: observes every propagated SQW edge, including those
// inside a single large clock(). No new production device or factory.
class Edges : public ComputerDevice {
    Interface in;
public:
    unsigned int rises = 0, falls = 0;
    Edges(InterfaceManager *im, EmulatorConfigDevice *cd)
        : ComputerDevice(im, cd), in(this, im, 1, "in", MODE_R, 1) {}
    void interface_callback(unsigned int, unsigned int v, unsigned int old) override {
        v &= 1; old &= 1;
        if (v == old) return;
        if (v) ++rises; else ++falls;
    }
};
inline ComputerDevice *create_edges(InterfaceManager *im, EmulatorConfigDevice *cd) { return new Edges(im, cd); }

struct Rig {
    EmulatorConfig config;
    SystemData sd;
    std::unique_ptr<InterfaceManager> im;
    std::unique_ptr<DeviceManager> dm;
    MemoryMapper *map;
    MC146818 *rtc;
    I8259 *pic;
    AddressableDevice *stim, *ppi;
    Edges *edges;
    AddressableDevice *snd, *snl, *serial;
    ComputerDevice *sound;
    explicit Rig(unsigned int step = 1, bool quartz = false, bool speaker = true, const std::string &extra = "") {
        // Per-register ranges can express A1 decoding without a new adapter.
        // Both byte addresses alias the same physical low-byte register.
        std::string text = "system { radix = 8 }\n"
            "cpu : 1801vm2 { clock = _8000000\n stopped = 1 }\n"
            "ram : ram { size = _64k\n fill = 0 }\n"
            "stim : port { size = _8 }\nack : port { size = _8\n default = 0 }\n"
            "solo : i8253 { clock1 = 3/4\n ~clk[2] = stim.value[7] }\n"
            "snd : i8253 { clock = 1/4\n low_byte = 1 }\n"
            "snl : i8253 { clock = 1/4\n low_byte = 1\n ~gate = snd.output }\n"
            "pitclk : i8253-clock { timers = snd|snl\n first_edge = 2 }\n";
        if (speaker) text += "sound : speaker { clock_feed = pitclk\n ~mixer[0-2] = snl.output[0-2] }\n";
        text +=
            "serial : i8251 { low_byte = 1\n ~c = snd.output[1]\n"
            " ~rxd = serial.txd\n ~cts = stim.value[6] }\n"
            "pic : i8259 { ~ir[0-1] = stim.value[0-1]\n ~ir[4] = stim.value[4]\n"
            " ~ir[2] = serial.rxrdy\n ~ir[3] = serial.txrdy\n ~ir[5] = rtc.sqw\n ~inta = ack.value[0] }\n"
            "ppi : i8255 {}\n";
        if (quartz) text += "quartz : register { soft_reset = 0\n ~in = 1\n ~c = ppi.CL[0] }\n";
        text += "rtc : mc146818 {" +
            (quartz ? std::string(" ~osc_enable = quartz.out[0]\n") : std::string()) +
            (step == 2 ? std::string() : " register_step = _" + std::to_string(step)) + " }\n"
            "edges : edge-probe { ~in = rtc.sqw }\nmapper : memory-mapper {\n";
        for (unsigned int a = 0; a < 8; ++a)
            text += "@memory[&" + std::to_string(161000 + a) + "-&" + std::to_string(161000 + a) +
                "] = pic[_" + std::to_string((a / 2) & 1) + "]\n";
        for (unsigned int a = 0; a < 8; ++a)
            text += "@memory[&" + std::to_string(161030 + a) + "-&" + std::to_string(161030 + a) +
                "] = ppi[_" + std::to_string(a / 2) + "]\n";
        text += "@memory[&161400-&161577] = rtc\n@memory[&000000-&177777] = ram\n}\n";
        good(config.load_from_text(text + extra));
        dm.reset(new DeviceManager()); im.reset(new InterfaceManager(dm.get()));
        register_all_devices(dm.get()); dm->register_device("edge-probe", create_edges);
        for (unsigned int i = 0; i < config.get_devices_count(); ++i)
            if (!config.get_device(i)->type.empty()) good(dm->add_device(im.get(), config.get_device(i)));
        sd.radix = 8;
        sd.audio_enabled = false;
        good(dm->load_devices_config(&sd)); dm->reset_devices(true);
        map = dynamic_cast<MemoryMapper*>(dm->get_device_by_name("mapper"));
        rtc = dynamic_cast<MC146818*>(dm->get_device_by_name("rtc"));
        pic = dynamic_cast<I8259*>(dm->get_device_by_name("pic"));
        ppi = dynamic_cast<AddressableDevice*>(dm->get_device_by_name("ppi"));
        stim = dynamic_cast<AddressableDevice*>(dm->get_device_by_name("stim"));
        edges = dynamic_cast<Edges*>(dm->get_device_by_name("edges"));
        snd = dynamic_cast<AddressableDevice*>(dm->get_device_by_name("snd"));
        snl = dynamic_cast<AddressableDevice*>(dm->get_device_by_name("snl"));
        serial = dynamic_cast<AddressableDevice*>(dm->get_device_by_name("serial"));
        sound = dm->get_device_by_name("sound", false);
        stim->set_value(0, 0); edges->rises = edges->falls = 0;
    }
    unsigned int field(ComputerDevice *d, const char *name) {
        DeviceFieldValue v; need(d->get_field(name, 0, 0, v) && v.values.size() == 1, name);
        return v.values[0];
    }
    unsigned at(ComputerDevice *d, const char *name, unsigned idx = 0) {
        DeviceFieldValue v; need(d->get_field(name, 0, 0, v) && idx < v.values.size(), name);
        return v.values[idx];
    }
    void init_pic() { map->write_word(0161000, 022); map->write_word(0161002, 0); }
    unsigned int poll() { map->write_word(0161000, 014); return map->read_word(0161000); }
    std::string save() {
        StateWriter w(8);
        for (unsigned int i = 0; i < dm->device_count; ++i) {
            ComputerDevice *d = dm->get_device(i)->device.get();
            // This fixture never executes its CPU. Save only the peripheral
            // owners under test, not the CPU's as-yet-uninitialised context.
            if (d != pic && d != rtc && d != ppi && d != stim &&
                d != snd && d != snl && d != serial && d != sound && d->name != "pitclk" &&
                d->name != "quartz" && d->name != "solo" && d->name != "pins" &&
                d->name != "pit" && d->name != "osc") continue;
            w.begin_device(d->name, d->type); d->save_state(w); w.end_device();
        }
        return w.text();
    }
    void restore(const std::string &text) {
        EmulatorConfig saved; good(saved.load_from_text(text));
        for (unsigned int i = 0; i < saved.get_devices_count(); ++i) {
            EmulatorConfigDevice *cd = saved.get_device(i);
            StateReader r(cd, &sd); good(dm->get_device_by_name(cd->name)->load_state(r));
        }
        for (unsigned int i = 0; i < dm->device_count; ++i) dm->get_device(i)->device->state_restored();
    }
};

// An explicit channel ratio selects clock_channels even at 1:1. Compare
// that independent scheduler with a divided chip across event-free spans,
// GATE sampling, odd reloads and writes between the two edges.
inline void test_timer_intervals()
{
    Rig r(1, false, false, "pins : port { default = 7 }\n"
        "pit : i8253 { clock = 1/4\n ~gate = pins.value[0-2] }\n"
        "reference : i8253 { clock = 1/4\n clock0 = 1/1\n ~gate = pins.value[0-2] }\n");
    auto pit = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("pit"));
    auto ref = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("reference"));
    auto pins = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("pins"));
    auto write = [&](unsigned a, unsigned v) {
        pit->set_value(a, v);
        ref->set_value(a, v);
    };
    auto step = [&](unsigned clocks) {
        r.dm->clock(0, clocks);
        for (auto field : {"counters", "outputs", "rises"})
            for (unsigned ch = 0; ch < 3; ++ch)
                need(r.at(pit, field, ch) == r.at(ref, field, ch), "PIT interval vs channel clock");
    };
    for (unsigned mode = 0; mode < 6; ++mode) {
        for (unsigned ch = 0; ch < 3; ++ch) {
            write(3, ch*64 + 060 + 2*((mode+ch)%6));
            write(ch, ch ? 37+ch : 0);
            write(ch, 0);
        }
        pins->set_value(0, 0);
        step(4);
        pins->set_value(0, 7);
        step(4);
        step(12);
        step(47);
        write(3, 0);  // a latch must see the current count
        step(5);
        for (unsigned i = 0; i < 2; ++i)
            need(pit->get_value(0) == ref->get_value(0), "PIT interval latch");
        step(18);
        pins->set_value(0, 2);
        step(2);
        step(79);
        pins->set_value(0, 7);
        step(8);
        write(1, 17);
        step(9);
        write(1, 0);
        step(193);
    }
    // Save within a square wave, restore the old interval
    // over a different one, then approach the next transition one CLC at a time.
    write(3, 066);
    write(0, 64); write(0, 0);
    step(32);
    const auto mid = r.save();
    r.dm->clock(0, 100);
    const auto end = r.save();
    pit->set_value(3, 064);
    pit->set_value(0, 0); pit->set_value(0, 0);
    r.dm->clock(0, 16);
    r.restore(mid);
    for (unsigned i = 0; i < 100; ++i) r.dm->clock(0, 1);
    need(r.save() == end, "PIT interval split after restore");
}

inline void test_independent_clocks()
{
    Rig bulk, split;
    auto timer = [](Rig &r) {
        return dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("solo"));
    };
    for (Rig *r : {&bulk, &split}) {
        AddressableDevice *pit = timer(*r);
        pit->set_value(3, 021); // BCD zero in mode 0 = 10000
        pit->set_value(0, 0);
        pit->set_value(3, 0126); pit->set_value(1, 5);
        pit->set_value(3, 0226); pit->set_value(2, 5);
    }
    bulk.dm->clock(0, 10000);
    for (unsigned i = 0; i < 10000; ++i) split.dm->clock(0, 1);
    need(bulk.save() == split.save(), "independent clock split");
    auto pit = timer(bulk);
    need(bulk.at(pit, "counters") == 1 && !bulk.at(pit, "outputs"), "BCD load clock");
    need(bulk.at(pit, "rises", 1) == 1499 && !bulk.at(pit, "outputs", 1), "3/4 clock");
    need(bulk.at(pit, "counters", 2) == 0, "external channel counted CPU clocks");
    bulk.dm->clock(0, 1);
    need(bulk.at(pit, "outputs") == 1, "BCD terminal count");
    // CLK2 samples GATE on the rise and counts on the fall.
    for (unsigned i = 0; i < 7500; ++i) {
        bulk.stim->set_value(0, 0200);
        if (!i) need(!bulk.at(pit, "counters", 2), "CLK rise loaded CE");
        bulk.stim->set_value(0, 0);
    }
    for (const char *field : {"counters", "outputs", "rises"})
        need(bulk.at(pit, field, 1) == bulk.at(pit, field, 2), "external vs divided clock");
}

inline void test_gate_phase()
{
    // At first_edge=2 the first rise is at reset, before any guest write.
    for (bool first : {false,true}) for (bool invert : {false,true}) {
        const std::string source = invert ? "pins : port { default = 1 }\n" : "pins : port { default = 0 }\n";
        const std::string timers = std::string("pit : i8253 { clock = 1/4\n ~gate[0] = ") +
            (invert ? "!" : "") + "pins.value[0] }\nosc : i8253-clock { timers = pit\n first_edge = 2 }\n";
        Rig r(1,false,false,first ? source + timers : timers + source);
        auto pit = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("pit"));
        auto pins = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("pins"));
        pit->set_value(3,024); pit->set_value(0,5);
        need(!r.at(pit,"gates"), "initial GATE pin");
        pins->set_value(0,!invert);
        const auto start = r.save();
        r.dm->clock(0,2);
        need(!r.at(pit,"counters"), "first fall used unsettled or live GATE");
        r.dm->clock(0,4);
        need(r.at(pit,"counters") == 5, "next rise missed trigger");
        const auto end = r.save();
        r.restore(start);
        r.dm->clock(0,6);
        need(r.save() == end, "initial GATE split and restore");
    }

    // For 2/7, rises are at 1.75, 5.25, ... and falls at 3.5, 7, ...
    // The guest can write only at integer CLC, after any coincident edge.
    for (const char *key : {"clock", "clock0"}) for (bool fractional : {false,true})
    for (unsigned mode : {0u,2u,3u,4u}) for (bool late : {false,true}) {
        Rig r(1,false,false,std::string("pins : port { default = 1 }\npit : i8253 { ") +
            key + (fractional ? " = 2/7" : " = 1/_10") + "\n ~gate[0] = pins.value[0] }\n");
        auto pit = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("pit"));
        auto pins = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("pins"));
        pit->set_value(3,020 + 2*mode); pit->set_value(0,6);
        const unsigned drop = (fractional ? 5 : 14) + late;
        const unsigned finish = fractional ? 14 : 40;
        r.dm->clock(0,drop);
        pins->set_value(0,0);
        const auto mid = r.save();
        r.dm->clock(0,finish-drop);
        need(r.at(pit,"counters") == 6 - (late ? (mode == 3 ? 2 : 1) : 0), "divided CLK sample");
        const auto end = r.save();
        r.restore(mid);
        for (unsigned t = drop; t < finish; ++t) r.dm->clock(0,1);
        need(r.save() == end, "divided CLK split and restore");
    }
    // A reset at CLC 9 clears the PIT registers but the input CLK
    // still rises at 12 and falls at 24, however the divider is split.
    for (const char *clocks : {"clock0 = 1/_24", "clock = 1/_8\n clock0 = 1/3"})
    for (bool cold : {false,true}) for (unsigned drop : {11u,12u}) {
        Rig r(1,false,false,std::string("pins : port { default = 1 }\npit : i8253 { ") +
            clocks + "\n ~gate[0] = pins.value[0] }\n");
        auto pit = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("pit"));
        auto pins = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("pins"));
        r.dm->clock(0,9);
        r.dm->reset_devices(cold);
        pit->set_value(3,024); pit->set_value(0,5);
        r.dm->clock(0,drop-9);
        pins->set_value(0,0);
        const auto mid = r.save();
        r.dm->clock(0,24-drop);
        need(r.at(pit,"counters") == (drop == 12 ? 5u : 0u), "CLK phase after PIT reset");
        const auto end = r.save();
        r.restore(mid);
        for (unsigned t = drop; t < 24; ++t) r.dm->clock(0,1);
        need(r.save() == end, "CLK split and restore after PIT reset");
    }
    // The second rise is at 1.5 periods, even between device ticks.
    // Drop GATE just before / at the first integer CLC reaching it.
    struct Ratio { const char *device, *channel; unsigned rise, finish; };
    const Ratio ratios[] = {
        {"1/_8", "1/3", 36, 72}, {"1/3", "1/5", 23, 45},
        {"1/7", "2/1", 6, 11}, {"3/2", "1/7", 7, 14}
    };
    for (const auto &ratio : ratios) for (unsigned early : {0u,1u}) {
        Rig r(1,false,false,std::string("pins : port { default = 1 }\npit : i8253 { clock = ") +
            ratio.device + "\n clock0 = " + ratio.channel + "\n ~gate[0] = pins.value[0] }\n");
        auto pit = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("pit"));
        auto pins = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("pins"));
        pit->set_value(3,024); pit->set_value(0,0100);
        const unsigned drop = ratio.rise - early;
        r.dm->clock(0,drop);
        pins->set_value(0,0);
        const auto mid = r.save();
        r.dm->clock(0,ratio.finish-drop);
        need(r.at(pit,"counters") == (early ? 0100u : 077u), "composed CLK sample");
        const auto end = r.save();
        r.restore(mid);
        for (unsigned t = drop; t < ratio.finish; ++t) r.dm->clock(0,1);
        need(r.save() == end, "composed CLK split and restore");
    }
    // At 3/2 the rise at CLC 1 still sees low. CLC 2 contains two
    // falls separated by a rise that sees the newly enabled counter.
    for (const char *key : {"clock", "clock0"}) {
        Rig r(1,false,false,std::string("pit : i8253 { ") +
            key + " = 3/2\n ~gate[0] = stim.value[0] }\n");
        auto pit = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("pit"));
        pit->set_value(3,020); pit->set_value(0,5);
        r.dm->clock(0,1);
        r.stim->set_value(0,1);
        r.dm->clock(0,1);
        need(r.at(pit,"counters") == 4, "multiple falls in one CLC");
    }
    for (const char *key : {"clock", "clock0"}) for (unsigned mode : {2u,3u}) {
        Rig r(1,false,false,std::string("pit : i8253 { ") +
            key + " = 1/4\n ~gate[0] = !stim.value[0] }\n");
        auto pit = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("pit"));
        pit->set_value(3,020 + 2*mode); pit->set_value(0,2);
        r.dm->clock(0,8);
        need(!r.at(pit,"outputs"), "divided OUT low");
        r.stim->set_value(0,1);
        need(r.at(pit,"outputs"), "divided GATE must force OUT immediately");
    }
}

inline void test_shared_gate()
{
    // Rises at 4,8,..., falls at 2,6,... . The guest writes after
    // device advancement, so a write at 4 misses that sample.
    for (unsigned t : {3u,4u,5u}) {
        Rig r;
        r.snl->set_value(3,020);
        r.snl->set_value(0,1);
        r.dm->clock(0,t);
        r.snd->set_value(3,020);
        const auto mid = r.save();
        r.dm->clock(0,18-t);
        need(r.at(r.snl,"counters") == (t < 4) && r.at(r.snl,"outputs") == (t >= 4),
             "shared GATE around CLK rise");
        const auto end = r.save();
        r.restore(mid);
        for (unsigned n = t; n < 18; ++n) r.dm->clock(0,1);
        need(r.save() == end, "shared GATE restore and split");
    }
    for (unsigned mode : {2u,3u}) {
        Rig r;
        r.snl->set_value(3,020 + 2*mode);
        r.snl->set_value(0,4);
        r.dm->clock(0,5);
        r.snd->set_value(3,020);
        r.dm->clock(0,1);
        need(r.at(r.snl,"counters") == (mode == 2 ? 3u : 2u) && r.at(r.snl,"outputs"),
             "shared periodic previous sample");
        r.dm->clock(0,3);
        r.snd->set_value(3,024);
        const auto pending = r.save();
        r.dm->clock(0,1);
        need(r.at(r.snl,"counters") != 4, "shared early restart");
        r.dm->clock(0,4);
        need(r.at(r.snl,"counters") == 4, "shared missed restart");
        const auto end = r.save();
        r.restore(pending);
        r.dm->clock(0,5);
        need(r.save() == end, "shared pending trigger restore");
    }
}

inline void test_shared_clock()
{
    test_shared_gate();
    Rig one, many, silent(1, false, false);
    for (Rig *r : {&one, &many, &silent}) {
        // D16: mode 2 /5, mode 3 /13, mode 2 /65536. All D24: mode 2 /3.
        for (unsigned ch = 0; ch < 3; ++ch) {
            r->snd->set_value_word(3, ch*64 + (ch == 1 ? 026 : 024));
            r->snd->set_value_word(ch, ch == 0 ? 5 : ch == 1 ? 13 : 0);
            r->snl->set_value_word(3, ch*64 + 064);
            r->snl->set_value_word(ch, 3);
            r->snl->set_value_word(ch, 0);
        }
    }
    // Hand vector. Tick 4 still decrements D24, tick 5 still sees GATE=0.
    const unsigned c0[] = {3,2,1,3,2,2,3,2,1,3,3,3,2};
    unsigned area = 6;
    one.dm->clock(0, 2);
    for (unsigned t = 0; t < 13; ++t) {
        if (t) one.dm->clock(0, 4);
        if (one.at(one.snl, "counters") != c0[t])
            throw std::runtime_error("D24 C0 at CLC " + std::to_string(2+4*t));
        need(one.at(one.snd, "outputs", 1) == (t < 7), "odd /13 duty");
        need(one.at(one.snl, "gates", 1) == (t < 7), "OUT1 to GATE1");
        need(one.at(one.snd, "counters", 2) == ((65536-t)&65535), "binary zero count");
        need(one.at(one.sound, "area") == area, "pre-mix integral");
        // D24.0 is low at 2,8. D24.1 is held high from 7. D24.2 runs freely.
        area += 4 * (3 - (t == 2 || t == 8) - (t == 2 || t == 5) - (t%3 == 2));
    }
    one.dm->clock(0, 4);
    need(one.at(one.sound, "area") == area && one.at(one.snd, "rises", 1) == 1, "first period");
    for (unsigned i = 0; i < 65536; ++i) one.dm->clock(0, 4);
    many.dm->clock(0, 54 + 65536*4);
    need(one.save() == many.save(), "six channels: split/bulk state");

    need(!silent.sound, "speaker still present");
    silent.dm->clock(0, 54 + 65536*4);
    for (const char *field : {"counters", "outputs", "rises", "gates"})
        for (unsigned i = 0; i < 3; ++i)
            need(one.at(one.snd, field, i) == silent.at(silent.snd, field, i) &&
                 one.at(one.snl, field, i) == silent.at(silent.snl, field, i), "speaker affected PITs");

    // Mimic the VHLT 0264, two byte reads, then a zero word in two strobes.
    Rig h;
    h.snd->set_value(3, 0264);
    h.snd->set_value(2, 0); h.snd->set_value(2, 0);
    h.dm->clock(0, 2+4*257);
    h.snd->set_value(3, 0200);
    need(h.snd->get_direct(2) == 0377 && h.snd->get_direct_word(2) == 0377 && h.snd->get_value_word(2) == 0377, "latch LSB");
    h.snd->set_value(2, 0123);
    const std::string mid = h.save();
    for (int pass = 0; pass < 2; ++pass) {
        if (pass) h.restore(mid);
        h.dm->clock(0, 4*512);
        h.snd->set_value(3, 0200);
        need(h.snd->get_value_word(2) == 0376, "second latch replaced unread MSB");
        h.snd->set_value(2, 045);
        need(h.at(h.snd, "start", 2) == 045*256+0123, "independent write phase");
    }
    h.snd->set_value(3, 0040); h.snd->set_value(0, 1);
    h.dm->clock(0, 4);
    need(h.snd->get_value(0) == 1 && h.snd->get_value(0) == 1, "MSB only");
    h.snd->set_value(3, 0020); h.snd->set_value(0, 3);
    h.dm->clock(0, 12);
    need(h.at(h.snd, "outputs") == 0 && h.snd->get_value(0) == 1, "mode 0 countdown");
    h.dm->clock(0, 4);
    need(h.at(h.snd, "outputs") == 1, "mode 0 terminal");
    // A low-high pulse between two PIT clocks forces OUT high, then reloads.
    h.snd->set_value(3, 024);
    h.snl->set_value(3, 024); h.snl->set_value(0, 3);
    h.dm->clock(0, 12);
    need(h.at(h.snl, "outputs") == 0, "short GATE setup");
    h.snd->set_value(3, 020);
    need(h.at(h.snl, "outputs") == 1, "GATE did not raise OUT immediately");
    h.snd->set_value(3, 024);
    need(h.at(h.snl, "counters") == 1, "GATE reloaded before next clock");
    h.dm->clock(0, 4);
    need(h.at(h.snl, "counters") == 3, "lost inter-clock GATE");
    for (unsigned mode : {1u,4u,5u}) {
        h.snl->set_value(3, 020 + mode*2);
        h.snl->set_value(0, 2);
        h.dm->clock(0, 4);
        if (mode != 4) {
            need(h.at(h.snl, "outputs") == 1, "hardware trigger needed");
            h.snd->set_value(3, 020); h.snd->set_value(3, 024);
            h.dm->clock(0, 4);
        }
        h.dm->clock(0, 4);
        need(h.at(h.snl, "outputs") == (mode != 1), "one shot before terminal");
        h.dm->clock(0, 4);
        need(h.at(h.snl, "outputs") == (mode == 1), "one shot terminal");
        h.dm->clock(0, 4);
        need(h.at(h.snl, "outputs") == 1, "strobe recovery");
    }
}

inline void test_loop(unsigned divisor, bool speaker = true)
{
    Rig r(1, false, speaker);
    r.snd->set_value(3, 0126);
    r.snd->set_value(1, 015);
    for (unsigned v : {0,0,0,0100,0316,005}) r.serial->set_value_word(1, v);
    r.init_pic(); r.map->write_word(0161002, 0377);
    r.stim->set_value(0, 0100); // CTS inactive
    r.serial->set_value_word(0, 0123);
    r.dm->clock(0, 2 + 4*13);
    need(!r.at(r.serial, "shift"), "CTS did not block start");
    if (divisor != 13) {
        r.snd->set_value(1, divisor);
        r.dm->clock(0, 4*(7+divisor/2)); // change on next half cycle
    }
    r.stim->set_value(0, 0);
    r.dm->clock(0, 4*((divisor+1)/2)); // falling TxC after the high half
    need(r.at(r.serial, "shift") && r.at(r.serial, "shift", 2) == 0 &&
         (r.serial->get_direct(1)&5) == 1 && r.poll() == 0, "shift load and masked IR3");
    r.serial->set_value(0, 0123); // identical bytes must still cause two RX strobes
    const unsigned period = 176*divisor*4;
    r.dm->clock(0, period-1);
    need(!r.at(r.serial, "traffic") && r.at(r.serial, "shift", 2) == 175, "early byte");
    const std::string mid = r.save();
    r.dm->clock(0, 1);
    const std::string after = r.save();
    r.restore(mid); r.dm->clock(0, 1);
    need(after == r.save(), "shift restore");
    need(r.at(r.serial, "traffic") == 1 && r.at(r.serial, "traffic", 1) == 1 &&
         r.serial->get_direct(0) == 0123 && r.field(r.pic, "irr") == 014, "masked IR2/3");
    r.map->write_word(0161002, 0);
    need(r.poll() == 0202, "IR2 priority"); r.map->write_word(0161000, 040);
    need(r.poll() == 0203, "IR3 after EOI"); r.map->write_word(0161000, 040);
    r.stim->set_value(0, 0100);
    r.dm->clock(0, period);
    need(r.at(r.serial, "traffic", 5) == 1 && (r.serial->get_direct(1)&026) == 026,
         "CTS interrupted shift or missed overrun");
    need(r.serial->get_direct_word(0) == 0123 && (r.serial->get_direct(1)&2), "RxRDY word peek");
    need(r.serial->get_value_word(0) == 0123 && !(r.serial->get_direct(1)&2), "RxRDY read");
    r.serial->set_value(1, 025);
    need(!(r.serial->get_direct(1)&020), "error reset");
}

inline void test_transparent_inputs()
{
    for (std::string type : {"buffer", "latch-pos", "latch-neg"}) {
        Rig r(1,false,false,
            "neg : register { type = flip-flop-neg\n ~in = 1\n ~c = mid.out[0] }\n"
            "pos : register { type = flip-flop-pos\n ~in = 1\n ~c = mid.out[0] }\n"
            "mid : register { type = " + type + "\n ~in[0] = ctl.value[0]\n ~c = " +
            (type == "latch-neg" ? "1" : "0") + " }\nctl : port { default = 1 }\n");
        const auto q = [&](const char *name) { return r.field(r.dm->get_device_by_name(name),"value"); };
        need(q("mid") == 1 && !q("neg") && !q("pos"), "cold transparent clock pulse");
        auto ctl = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("ctl"));
        ctl->set_value(0,0);
        need(q("neg") && !q("pos"), "missing real fall");
        ctl->set_value(0,1);
        need(q("pos"), "missing real rise");
    }
    for (bool first : {false, true}) {
        const std::string src = "ctl : port { default = 1 }\n";
        const std::string sinks =
            "buf : register { type = buffer\n ~in[0] = 1\n ~in[1] = ctl.value[0]\n"
            " ~in[2] = ppi.CL[2] }\n"
            "direct : port { ~data[0] = 1\n ~data[1] = ctl.value[0]\n ~data[2] = ppi.CL[2] }\n"
            "via : port { ~data[0-2] = buf.out[0-2] }\n"
            "watch : edge-probe { ~in = buf.out[1] }\n"
            "pins : edge-probe { ~in = direct.value[1] }\n"
            "sink : port { ~data[0-2] = direct.value[0-2] }\n"
            "access : edge-probe { ~in = direct.access }\n";
        Rig r(1, false, false, first ? src + sinks : sinks + src);
        auto ctl = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("ctl"));
        auto pins = dynamic_cast<Edges*>(r.dm->get_device_by_name("pins"));
        auto access = dynamic_cast<Edges*>(r.dm->get_device_by_name("access"));
        need(!pins->rises && !pins->falls, "cold reset published a temporary low");
        need(access->rises == 1, "late driver repeated port access");
        for (bool cold : {true, false}) {
            pins->rises = pins->falls = 0;
            if (!cold) r.dm->reset_devices(false);
            need(!pins->rises && !pins->falls && access->rises == (cold ? 1u : 2u), "first soft port pulse");
            need(r.im->get_interface_by_name("direct","value")->value == 3, "reset port output");
            for (const char *name : {"direct", "via", "sink"}) {
                auto port = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name(name));
                need(port->get_direct(0) == 3, "driven and floating pins at reset");
            }
        }
        ctl->set_value(0,0);
        need(r.field(r.dm->get_device_by_name("buf"),"value") == 1, "floating PPI input");
        r.dm->reset_devices(false);
        need(r.field(r.dm->get_device_by_name("buf"),"value") == 3, "soft reset after low");
        ctl->set_value(0,1);
        for (const char *name : {"watch", "pins"}) {
            auto probe = dynamic_cast<Edges*>(r.dm->get_device_by_name(name));
            probe->rises = probe->falls = 0;
            r.dm->reset_devices(false);
            need(!probe->rises && !probe->falls, "stable high pulsed at soft reset");
        }
    }
    // A loop has no first driver. Fall back to reset order, once per port.
    {
        Rig r(1,false,false,
            "left : port { mask = 1\n ~data[1] = right.value[0] }\n"
            "right : port { default = 1\n ~data[1] = left.value[0] }\n"
            "watch : edge-probe { ~in = left.access }\n");
        auto left = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("left"));
        need(left->get_direct(0) == 2 && r.im->get_interface_by_name("left","value")->value == 2,
             "feedback reset level");
        need(dynamic_cast<Edges*>(r.dm->get_device_by_name("watch"))->rises == 1, "feedback strobe");
        left->set_value(0,1);
        need(left->get_direct(0) == 3, "feedback port mask");
    }
    for (bool neg : {false, true}) {
        const std::string type = neg ? "latch-neg" : "latch-pos";
        const std::string open = neg ? "1" : "0", closed = neg ? "0" : "1";
        Rig r(1, false, false,
            "pass : register { type = " + type + "\n ~c = " + open + "\n ~in[0] = stim.value[0] }\n"
            "hold : register { type = " + type + "\n ~c = " + closed + "\n ~in[0] = stim.value[0] }\n"
            "gate : register { type = " + type + "\n ~c = ack.value[0]\n ~in[0] = stim.value[0] }\n"
            "ff : register { type = flip-flop-" + (neg ? "neg" : "pos") + "\n ~c = " + open + "\n ~in = 1 }\n");
        auto ack = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("ack"));
        const auto q = [&](const char *name) { return r.field(r.dm->get_device_by_name(name),"value"); };
        ack->set_value(0,!neg);
        r.stim->set_value(0,1);
        need(q("pass") == 1 && !q("hold") && !q("gate") && !q("ff"), "constant latch clock");
        ack->set_value(0,neg);
        need(q("gate") == 1, "opening latch with stable data");
        ack->set_value(0,!neg);
        r.stim->set_value(0,0);
        need(q("gate") == 1 && !q("pass") && !q("ff"), "closed latch changed");
    }
}

inline void test_static_inputs()
{
    Rig r(1, false, false,
        "whole : i8255 { control = &233\n ~CH = &240\n ~CL = 0 }\n"
        "pins : i8255 { control = &233\n ~CH[4-7] = &12\n ~CL = 0 }\n"
        "buf : register { type = buffer\n ~in[0] = 1 }\n"
        "bank : register { type = buffer\n default = 0\n ~in[0-1] = ppi.CL[2-3] }\n"
        "edge : register { type = flip-flop-neg\n ~in = 1\n ~c = 0 }\n"
        "level : speaker { ~input = 1 }\n"
        "flip : speaker { mode = flip\n ~input = 0 }\n"
        "port : port { default = 2\n ~data[0] = 1\n ~data[1] = 0\n ~data[2] = stim.value[2] }\n");
    for (const char *name : {"whole", "pins"}) {
        auto chip = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name(name));
        need(chip->get_value(2) == 0240, "CH literal input");
        chip->set_value(3,0223);
        chip->set_value(2,0120);
        need(r.im->get_interface_by_name(name,"CH")->value == 5, "CH output numbering");
        chip->set_value(3,0233);
        need(chip->get_value(2) == 0240, "CH literal after output");
    }
    for (int pass = 0; pass < 2; ++pass) {
        if (pass) r.dm->reset_devices(false);
        need(!r.field(r.dm->get_device_by_name("bank"),"value"), "undriven PPI selected RAM");
        need(r.field(r.dm->get_device_by_name("buf"),"value") == 1 &&
             r.field(r.dm->get_device_by_name("level"),"input") == 1, "static level");
        need(!r.field(r.dm->get_device_by_name("edge"),"value") &&
             !r.field(r.dm->get_device_by_name("flip"),"input"), "static edge");
        auto port = dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name("port"));
        need(port->get_value(0) == 1, "static port reset");
        r.stim->set_value(0,4);
        need(port->get_value(0) == 5, "mixed port inputs");
        port->set_value(0,012);
        need(port->get_value(0) == 011, "static port pins after write");
    }
}

inline void test_wiring()
{
    test_static_inputs();
    test_transparent_inputs();
    Rig r(1, false, false,
        "phys : ram { size = _512k\n fill = 0 }\n"
        "tied : pk11-mmu { ram = phys\n ~mode = 1\n ~ioint = 1\n ~pc[2-3] = 0 }\n"
        "pit : i8253 { ~clk[1] = 0\n ~gate[0] = !pins.value[1] }\n"
        "blocked : i8251 { ~cts = 1 }\n"
        "line : i8251 { ~cts = 0 }\n"
        "pins : port { size = _8\n default = 0\n ~value[0] = pit.clk[0]\n ~value[2] = line.txc }\n"
        "osc : generator { frequency = _2000000\n length = 2 }\n"
        "sensor : i8279 {}\n");
    auto device = [&](const char *name) {
        return dynamic_cast<AddressableDevice*>(r.dm->get_device_by_name(name));
    };
    auto mmu = device("tied"), pit = device("pit"), pins = device("pins");
    need(r.field(mmu,"active_map") && r.field(mmu,"halt_req") && r.field(mmu,"virq_req") &&
         r.field(mmu,"pb") == 7, "MMU tied inputs");
    auto clk = r.im->get_interface_by_name("pit","clk");
    need(clk->linked == 1 && clk->connected_bits() == 3, "pull consumed a link or wrong bit");
    for (unsigned n = 0; n < 3; ++n) {
        pit->set_value(3, 020 + 0100*n);
        pit->set_value(n, 5);
    }
    r.dm->clock(0, 4);
    need(!r.at(pit,"counters") && !r.at(pit,"counters",1) && r.at(pit,"counters",2) == 2,
         "reverse link, fixed clock or floating channel");
    pins->set_value(0,1);
    need(!r.at(pit,"counters"), "counted on rising CLK");
    pins->set_value(0,0);
    need(r.at(pit,"counters") == 5, "falling CLK missed reload");
    pins->set_value(0,1);
    pins->set_value(0,3); // GATE falls after the sample
    const std::string mid = r.save();
    pins->set_value(0,2);
    need(r.at(pit,"counters") == 4, "GATE changed the previous sample");
    pins->set_value(0,3); pins->set_value(0,0);
    need(r.at(pit,"counters") == 4, "GATE sampled on fall");
    r.restore(mid);
    pins->set_value(0,2);
    need(r.at(pit,"counters") == 4, "restored GATE sample");
    pins->set_value(0,0);
    pit->set_value(3,024);
    pit->set_value(0,5);
    pins->set_value(0,1); pins->set_value(0,0);
    pins->set_value(0,1); pins->set_value(0,3); pins->set_value(0,2);
    need(r.at(pit,"counters") == 4 && r.at(pit,"outputs"), "mode 2 lost sampled GATE");
    pins->set_value(0,3); pins->set_value(0,2);
    need(r.at(pit,"counters") == 4, "mode 2 counted with GATE low");
    pins->set_value(0,0); pins->set_value(0,1); pins->set_value(0,0);
    need(r.at(pit,"counters") == 5, "mode 2 missed GATE restart");
    auto osc = r.dm->get_device_by_name("osc");
    osc->system_clock(79997);
    need(r.field(osc,"pulses") == 20000, "batched generator pulses");

    auto line = device("line"), blocked = device("blocked");
    for (auto uart : {line,blocked}) {
        uart->set_value(1,0316);
        uart->set_value(1,0);
        need((uart->get_direct(1)&5) == 5 &&
             !(r.im->get_interface_by_name(uart->name,"txrdy")->value & 1), "TxRDY bit vs pin");
        uart->set_value(1,5);
        uart->set_value(0,0123);
        uart->clock(177);
        need(!r.at(uart,"traffic",1) && !r.at(uart,"shift"), "constant CTS or late TxC link");
    }
    pins->set_value(0,4);
    need(!r.at(line,"shift"), "TxC rise shifted data");
    pins->set_value(0,0);
    need(r.at(line,"shift"), "TxC fall missed data");
    for (unsigned i = 0; i < 176; ++i) { pins->set_value(0,4); pins->set_value(0,0); }
    need(r.at(line,"traffic",1) == 1, "TxC character length");
    auto sensor = device("sensor");
    for (unsigned clear : {0302u,0301u}) {
        for (unsigned v : {014u,050u,0105u}) sensor->set_value(1,v);
        need(r.at(sensor,"sensor",2) == 5, "sensor row selection");
        sensor->set_value(1,clear);
        need(!r.at(sensor,"sensor",2), "sensor address after CF/CA");
    }
}

inline bool check(std::string &message) {
    const char *stage = "PIC Poll";
    try {
        Rig frozen;
        frozen.init_pic();
        frozen.stim->set_value(0,020);
        frozen.pic->set_value(0,014);
        frozen.stim->set_value(0,022); // higher IR1 arrives between WR and RD
        const auto pending = frozen.save();
        for (bool restore : {false,true}) {
            if (restore) frozen.restore(pending);
            need(frozen.pic->get_direct(0) == 0204 && frozen.pic->get_value(0) == 0204 &&
                 frozen.field(frozen.pic,"irr") == 2 && frozen.field(frozen.pic,"isr") == 020,
                 "late request replaced Poll");
            frozen.pic->set_value(0,040);
            need(frozen.poll() == 0201, "lost IR1 during Poll");
        }
        Rig r; r.init_pic(); r.map->write_word(0161002, 0377);
        r.stim->set_value(0, 022); // IR1 and IR4 latched even while masked
        need(r.field(r.pic, "irr") == 022 && r.poll() == 0, "masked Poll");
        r.map->write_word(0161002, 0); r.map->write_word(0161000, 014);
        const std::string armed = r.save();
        need(r.map->read(0161002) == 0 && r.field(r.pic, "poll") == 1, "IMR consumed Poll");
        for (int i = 0; i < 3; ++i)
            need(r.map->get_direct(0161000) == 0201 && r.map->get_direct_word(0161000) == 0201 && r.field(r.pic, "poll") == 1 &&
                r.field(r.pic, "irr") == 022 && r.field(r.pic, "isr") == 0, "peek acknowledged Poll");
        need(r.map->read_word(0161000) == 0201 && r.field(r.pic, "poll") == 0, "IR1 Poll word");
        need(r.field(r.pic, "isr") == 2 && r.field(r.pic, "irr") == 020, "IR1 acceptance");
        need(r.poll() == 0, "lower priority passed ISR");
        r.map->write_word(0161000, 040); need(r.poll() == 0204, "IR4 after EOI");
        r.map->write_word(0161000, 0144); need(r.poll() == 0, "held input retriggered");
        r.stim->set_value(0, 022); need(r.poll() == 0, "unchanged input edge");
        r.stim->set_value(0, 0); r.stim->set_value(0, 022);
        r.map->write_word(0161000, 013); need(r.map->read(0161000) == 0, "read ISR selection");
        r.map->write_word(0161000, 012); need(r.map->read(0161000) == 022, "read IRR selection");
        r.restore(armed); need(r.map->read_word(0161000) == 0201, "armed Poll restoration");
        r.map->write_word(0161000, 040); need(r.poll() == 0204, "restored priority");
        r.map->write_word(0161000, 040);
        // Higher priority can preempt an active IR4; specific EOI removes only IR1.
        r.stim->set_value(0, 0); r.stim->set_value(0, 020); need(r.poll() == 0204, "IR4 nesting setup");
        r.stim->set_value(0, 022); need(r.poll() == 0201, "IR1 preemption");
        r.map->write_word(0161000, 0141); need(r.field(r.pic, "isr") == 020, "specific EOI");

        stage = "legacy INTA";
        Rig inta; inta.map->write_word(0161000, 0xD6); inta.map->write_word(0161002, 0x0B);
        inta.stim->set_value(0, 2);
        AddressableDevice *ack = dynamic_cast<AddressableDevice*>(inta.dm->get_device_by_name("ack"));
        ack->set_value(0, 1);
        need((inta.im->get_interface_by_name("pic", "call")->value & 0xFFFF) == 0x0BC4 &&
             (inta.im->get_interface_by_name("pic", "vector")->value & 0xFF) == 9 &&
             inta.field(inta.pic, "isr") == 2 && inta.field(inta.pic, "poll_reads") == 0, "8080 INTA/CALL changed");
        inta.stim->set_value(0, 022); ack->set_value(0, 0); ack->set_value(0, 1);
        need(inta.field(inta.pic, "isr") == 2 && inta.field(inta.pic, "irr") == 020,
             "INTA bypassed active priority");

        stage = "RTC word, C and SQW";
        Rig bulk, split;
        for (Rig *p : {&bulk, &split}) {
            p->map->write_word(0161412, 052); p->map->write_word_odd(0161413, 016);
            need(p->rtc->get_direct(10) == 052 && p->rtc->get_direct(11) == 016 &&
                p->rtc->get_direct(12) == 0 && p->field(p->rtc, "writes") == 2, "RTC double write/A0");
        }
        bulk.rtc->clock(8000000);
        unsigned int previous = 0;
        for (unsigned int t = 125; t <= 8000000; t += 125) {
            const unsigned int old = split.edges->rises; split.rtc->clock(125);
            if (split.edges->rises != old) {
                if (t != (previous == 0 ? 62500 : previous + 125000))
                    throw std::runtime_error("SQW interval at CLC=" + std::to_string(t) + ", previous=" + std::to_string(previous));
                previous = t;
            }
        }
        need(bulk.edges->rises == 64 && bulk.edges->falls == 64 && split.edges->rises == 64,
             "lost SQW edges in large clock");
        {
            const std::string a = bulk.save(), b = split.save();
            if (a != b) {
                size_t at = 0; while (at < a.size() && at < b.size() && a[at] == b[at]) ++at;
                throw std::runtime_error("large/split state at " + std::to_string(at) + ": " +
                    a.substr(at, 120) + " vs " + b.substr(at, 120));
            }
        }
        need((bulk.rtc->get_direct(10) & 0200) && bulk.rtc->get_direct(12) == 0100,
             "PF must precede UF at the second boundary");
        bulk.rtc->clock(17822); // floor(73 * 8 MHz / 32768)
        need(bulk.rtc->get_direct(10) & 0200, "UIP too short");
        bulk.rtc->clock(1);
        need(!(bulk.rtc->get_direct(10) & 0200) && bulk.rtc->get_direct(12) == 0120 && bulk.field(bulk.rtc, "reads") == 0, "C peek cleared flags");
        bulk.map->write_word_odd(0161413, 0116); // PIE, SQWE, binary, 24h
        need(bulk.rtc->get_direct(12) == 0320, "PIE did not assert IRQ");
        const unsigned int edges = bulk.edges->rises;
        need(bulk.map->get_direct(0161414) == 0320 && bulk.map->get_direct_word(0161414) == 0320 && bulk.rtc->get_direct(12) == 0320, "C mapper peek");
        need(bulk.map->read_word(0161414) == 0320 && bulk.field(bulk.rtc, "reads") == 1 &&
            bulk.rtc->get_direct(12) == 0 && bulk.edges->rises == edges, "C read strobe/SQW");
        bulk.rtc->clock(62500 - 17823); need(bulk.edges->rises == edges + 1, "C read changed SQW phase");
        const std::string halfway = bulk.save();
        bulk.rtc->clock(1234567); const std::string resumed = bulk.save();
        const unsigned int before_restore = bulk.edges->rises;
        bulk.restore(halfway); need(bulk.edges->rises == before_restore, "restore drove SQW");
        bulk.rtc->clock(1234567); need(bulk.save() == resumed, "SQW fractional restore");
        bulk.rtc->set_value(11, 6); const unsigned int off = bulk.edges->rises;
        bulk.rtc->clock(8000000); need(bulk.edges->rises == off, "SQWE clear ignored");
        bulk.rtc->set_value(10, 040); bulk.rtc->set_value(11, 016);
        bulk.rtc->clock(8000000); need(bulk.edges->rises == off, "RS=0 ignored");

        stage = "all RTC rates";
        // Independent expected frequencies from the datasheet table, not a
        // copy of the divider expression in the implementation.
        const unsigned int hz[] = {0,256,128,8192,4096,2048,1024,512,256,128,64,32,16,8,4,2};
        for (unsigned int rate = 0; rate < 16; ++rate) {
            Rig f; f.rtc->set_value(10, 040 | rate); f.rtc->set_value(11, 016);
            f.rtc->clock(8000000); need(f.edges->rises == hz[rate], "RTC rate table");
        }
        stage = "RTC tap change retains phase";
        Rig tap; tap.rtc->set_value(10, 052); tap.rtc->set_value(11, 016);
        tap.rtc->clock(31250); // 128 quartz ticks, still low at RS=10
        need(tap.edges->rises == 0, "initial half-period");
        tap.rtc->set_value(10, 051); // RS=9 selects the high half of the same phase
        need(tap.edges->rises == 1, "rate write restarted divider");
        tap.rtc->clock(31250); need(tap.field(tap.rtc, "sqw") == 0, "new rate falling edge");
        tap.rtc->clock(31250); need(tap.edges->rises == 2, "new rate rising edge");
        tap.rtc->set_value(11, 6); tap.rtc->clock(1000);
        need(tap.field(tap.rtc, "sqw") == 0, "SQWE gate");
        tap.rtc->set_value(11, 016); need(tap.edges->rises == 3, "SQWE lost divider phase");

        stage = "continuous RTC divider";
        Rig slow; slow.rtc->set_value(10, 051); slow.rtc->set_value(11, 016);
        slow.rtc->clock(62501); slow.rtc->set_value(10, 052);
        need(slow.field(slow.rtc, "sqw") == 1, "051 to 052 lost bit 8");
        slow.rtc->set_value(10, 040);
        const std::string off_phase = slow.save();
        slow.rtc->clock(62500); slow.rtc->set_value(10, 053);
        need(slow.field(slow.rtc, "sqw") == 1, "RS=0 stopped divider");
        slow.restore(off_phase); slow.rtc->clock(62498); slow.rtc->set_value(10, 053);
        need(slow.field(slow.rtc, "sqw") == 0, "restored divider early");
        slow.rtc->clock(1); need(slow.field(slow.rtc, "sqw") == 1, "fraction lost");
        Rig start(1, true);
        start.rtc->set_value(10, 052); start.rtc->set_value(11, 016);
        start.rtc->set_value(14, 0123);
        start.rtc->clock(8000000);
        need(!start.field(start.rtc, "running") && !start.edges->rises, "RTC ran before PC0");
        start.ppi->set_value(3, 0212); start.ppi->set_value(2, 015);
        start.rtc->clock(62499);
        start.ppi->set_value(3, 0); start.ppi->set_value(3, 1);
        start.rtc->clock(1);
        need(start.edges->rises == 1 && start.rtc->get_direct(14) == 0123 &&
             start.field(start.pic, "irr") == 040, "PC0 restarted clock or cleared CMOS");
        const auto running = start.save();
        start.dm->reset_devices(false);
        need(start.field(start.rtc,"running"), "warm reset stopped crystal");
        start.dm->reset_devices(true);
        need(!start.field(start.rtc,"running"), "cold reset did not release crystal latch");
        start.restore(running);
        need(start.field(start.rtc,"running") && start.rtc->get_direct(14) == 0123,
             "restored oscillator and CMOS");
        Rig divider;
        divider.rtc->set_value(10,0160); divider.rtc->clock(8000000);
        divider.rtc->set_value(10,052); divider.rtc->clock(3999999);
        need(!(divider.rtc->get_direct(10)&0200) && divider.rtc->get_direct(0) == 0, "DV reset");
        divider.rtc->clock(1);
        need(divider.rtc->get_direct(10)&0200, "first UIP after DV release");
        divider.rtc->get_value(12);
        divider.rtc->clock(17823);
        need(divider.rtc->get_value(12) == 020 && divider.rtc->get_direct(0) == 1, "UF coincides with PF");
        Rig date;
        date.rtc->set_value(10, 052); date.rtc->set_value(11, 0216);
        date.rtc->set_value(0, 59); date.rtc->set_value(2, 59); date.rtc->set_value(4, 23);
        date.rtc->set_value(7, 28); date.rtc->set_value(8, 2);
        date.rtc->clock(8000000);
        need(date.rtc->get_direct(0) == 59 && date.edges->rises == 64, "SET stopped SQW");
        date.rtc->set_value(11, 016); date.rtc->clock(8000000 + 17822);
        need(date.rtc->get_direct(10) & 0200, "UIP");
        date.rtc->clock(1);
        need(date.rtc->get_direct(7) == 29 && date.rtc->get_direct(4) == 0, "leap day");
        stage = "standalone PIT";
        test_independent_clocks();
        test_timer_intervals();
        test_gate_phase();
        stage = "shared PIT clock";
        test_shared_clock();
        stage = "wiring";
        test_wiring();
        stage = "serial loop";
        test_loop(13); test_loop(8); test_loop(13, false);

        stage = "legacy RTC and PPI";
        Rig old(2);
        old.rtc->set_value(20, 052); old.rtc->set_value(22, 6); old.rtc->set_value(23, 0377);
        need(old.rtc->get_value(23) == 0 && old.rtc->get_value_word(22) == 6 &&
            old.rtc->get_direct(20) == 052 && old.rtc->get_size() == 128, "legacy spacing");
        old.rtc->set_value(20, 040);
        old.rtc->clock(62500); old.rtc->set_value(20, 052);
        old.rtc->clock(62500);
        need(!(old.rtc->get_direct(24) & 0100), "rate change manufactured PF");
        old.rtc->clock(7875000 + 17823); need(old.rtc->get_value(0) == 1 && old.edges->rises == 0, "legacy calendar");
        r.map->write_word(0161036, 0212); r.map->write_word(0161030, 0340);
        r.map->write_word(0161034, 015); r.map->write_word(0161036, 0);
        need(r.ppi->get_value(0) == 0340 && (r.ppi->get_value(2) & 017) == 014, "PPI word/BSR");
        r.map->write_word(0161036, 1);
        need((r.ppi->get_value(2) & 017) == 015, "PPI BSR set");
        return true;
    } catch (const std::exception &e) { message = std::string(stage) + ": " + e.what(); return false; }
}
} // namespace pk11_io_checks
