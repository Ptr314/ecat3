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
    explicit Rig(unsigned int step = 1, bool kick = false, bool speaker = true) {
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
            "serial : i8251 { buffered_tx = 1\n low_byte = 1\n ~c = snd.output[1]\n"
            " ~rxd = serial.txd\n ~cts = stim.value[6] }\n"
            "pic : i8259 { ~ir[0-1] = stim.value[0-1]\n ~ir[4] = stim.value[4]\n"
            " ~ir[2] = serial.rxrdy\n ~ir[3] = serial.txrdy\n ~ir[5] = rtc.sqw\n ~inta = ack.value[0] }\n"
            "ppi : i8255 {}\nrtc : mc146818 {" +
            (kick ? std::string(" ~kick = ppi.CL[0]\n") : std::string()) +
            (step == 2 ? std::string() : " continuous_divider = 1\n register_step = _" + std::to_string(step)) + " }\n"
            "edges : edge-probe { ~in = rtc.sqw }\nmapper : memory-mapper {\n";
        for (unsigned int a = 0; a < 8; ++a)
            text += "@memory[&" + std::to_string(161000 + a) + "-&" + std::to_string(161000 + a) +
                "] = pic[_" + std::to_string((a / 2) & 1) + "]\n";
        for (unsigned int a = 0; a < 8; ++a)
            text += "@memory[&" + std::to_string(161030 + a) + "-&" + std::to_string(161030 + a) +
                "] = ppi[_" + std::to_string(a / 2) + "]\n";
        text += "@memory[&161400-&161577] = rtc\n@memory[&000000-&177777] = ram\n}\n";
        good(config.load_from_text(text));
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
                d->name != "solo") continue;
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
    // As on the Junior, only rising edges on CLK2 advance this channel.
    for (unsigned i = 0; i < 7500; ++i) {
        bulk.stim->set_value(0, 0200);
        bulk.stim->set_value(0, 0);
    }
    for (const char *field : {"counters", "outputs", "rises"})
        need(bulk.at(pit, field, 1) == bulk.at(pit, field, 2), "external vs divided clock");
}

inline void test_shared_clock()
{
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
    need(h.snd->get_direct(2) == 0377 && h.snd->get_value_word(2) == 0377, "latch LSB");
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
    r.dm->clock(0, divisor*4);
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
    need(r.serial->get_value_word(0) == 0123 && !(r.serial->get_direct(1)&2), "RxRDY read");
    r.serial->set_value(1, 025);
    need(!(r.serial->get_direct(1)&020), "error reset");
}

inline bool check(std::string &message) {
    const char *stage = "PIC Poll";
    try {
        Rig r; r.init_pic(); r.map->write_word(0161002, 0377);
        r.stim->set_value(0, 022); // IR1 and IR4 latched even while masked
        need(r.field(r.pic, "irr") == 022 && r.poll() == 0, "masked Poll");
        r.map->write_word(0161002, 0); r.map->write_word(0161000, 014);
        const std::string armed = r.save();
        need(r.map->read(0161002) == 0 && r.field(r.pic, "poll") == 1, "IMR consumed Poll");
        for (int i = 0; i < 3; ++i)
            need(r.map->get_direct(0161000) == 0201 && r.field(r.pic, "poll") == 1 &&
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
        need(bulk.rtc->get_direct(12) == 0120 && bulk.field(bulk.rtc, "reads") == 0, "C peek cleared flags");
        bulk.map->write_word_odd(0161413, 0116); // PIE, SQWE, binary, 24h
        need(bulk.rtc->get_direct(12) == 0320, "PIE did not assert IRQ");
        const unsigned int edges = bulk.edges->rises;
        need(bulk.map->get_direct(0161414) == 0320 && bulk.rtc->get_direct(12) == 0320, "C mapper peek");
        need(bulk.map->read_word(0161414) == 0320 && bulk.field(bulk.rtc, "reads") == 1 &&
            bulk.rtc->get_direct(12) == 0 && bulk.edges->rises == edges, "C read strobe/SQW");
        bulk.rtc->clock(62500); need(bulk.edges->rises == edges + 1, "C read changed SQW phase");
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
        Rig date;
        date.rtc->set_value(10, 052); date.rtc->set_value(11, 0216);
        date.rtc->set_value(0, 59); date.rtc->set_value(2, 59); date.rtc->set_value(4, 23);
        date.rtc->set_value(7, 28); date.rtc->set_value(8, 2);
        date.rtc->clock(8000000);
        need(date.rtc->get_direct(0) == 59 && date.edges->rises == 64, "SET stopped SQW");
        date.rtc->set_value(11, 016); date.rtc->clock(7999999);
        need(date.rtc->get_direct(10) & 0200, "UIP");
        date.rtc->clock(1);
        need(date.rtc->get_direct(7) == 29 && date.rtc->get_direct(4) == 0, "leap day");
        stage = "standalone PIT";
        test_independent_clocks();
        stage = "shared PIT clock";
        test_shared_clock();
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
        need(!(old.rtc->get_direct(24) & 0100), "legacy RS=0 phase changed");
        old.rtc->clock(7875000); need(old.rtc->get_value(0) == 1 && old.edges->rises == 0, "legacy calendar");
        r.map->write_word(0161036, 0212); r.map->write_word(0161030, 0340);
        r.map->write_word(0161034, 015); r.map->write_word(0161036, 0);
        need(r.ppi->get_value(0) == 0340 && (r.ppi->get_value(2) & 017) == 014, "PPI word/BSR");
        r.map->write_word(0161036, 1);
        need((r.ppi->get_value(2) & 017) == 015, "PPI BSR set");
        return true;
    } catch (const std::exception &e) { message = std::string(stage) + ": " + e.what(); return false; }
}
} // namespace pk11_io_checks
