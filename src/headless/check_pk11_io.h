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
    explicit Rig(unsigned int step = 1) {
        // Per-register ranges can express A1 decoding without a new adapter.
        // Both byte addresses alias the same physical low-byte register.
        std::string text = "system { radix = 8 }\n"
            "cpu : 1801vm2 { clock = _8000000\n stopped = 1 }\n"
            "ram : ram { size = _64k\n fill = 0 }\n"
            "stim : port { size = _8 }\nack : port { size = _8\n default = 0 }\n"
            "pic : i8259 { ~ir[0-4] = stim.value[0-4]\n ~ir[5] = rtc.sqw\n ~inta = ack.value[0] }\n"
            "ppi : i8255 {}\nrtc : mc146818 {" +
            (step == 2 ? std::string() : " register_step = _" + std::to_string(step)) + " }\n"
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
        good(dm->load_devices_config(&sd)); dm->reset_devices(true);
        map = dynamic_cast<MemoryMapper*>(dm->get_device_by_name("mapper"));
        rtc = dynamic_cast<MC146818*>(dm->get_device_by_name("rtc"));
        pic = dynamic_cast<I8259*>(dm->get_device_by_name("pic"));
        ppi = dynamic_cast<AddressableDevice*>(dm->get_device_by_name("ppi"));
        stim = dynamic_cast<AddressableDevice*>(dm->get_device_by_name("stim"));
        edges = dynamic_cast<Edges*>(dm->get_device_by_name("edges"));
        stim->set_value(0, 0); edges->rises = edges->falls = 0;
    }
    unsigned int field(ComputerDevice *d, const char *name) {
        DeviceFieldValue v; need(d->get_field(name, 0, 0, v) && v.values.size() == 1, name);
        return v.values[0];
    }
    void init_pic() { map->write_word(0161000, 022); map->write_word(0161002, 0); }
    unsigned int poll() { map->write_word(0161000, 014); return map->read_word(0161000); }
    std::string save() {
        StateWriter w(8);
        for (unsigned int i = 0; i < dm->device_count; ++i) {
            ComputerDevice *d = dm->get_device(i)->device.get();
            // This fixture never executes its CPU. Save only the peripheral
            // owners under test, not the CPU's as-yet-uninitialised context.
            if (d != pic && d != rtc && d != ppi && d != stim) continue;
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

        stage = "legacy RTC and PPI";
        Rig old(2);
        old.rtc->set_value(20, 052); old.rtc->set_value(22, 6); old.rtc->set_value(23, 0377);
        need(old.rtc->get_value(23) == 0 && old.rtc->get_value_word(22) == 6 &&
            old.rtc->get_direct(20) == 052 && old.rtc->get_size() == 128, "legacy spacing");
        old.rtc->clock(8000000); need(old.rtc->get_value(0) == 1 && old.edges->rises == 0, "legacy calendar");
        r.map->write_word(0161036, 0212); r.map->write_word(0161030, 0340);
        r.map->write_word(0161034, 015); r.map->write_word(0161036, 0);
        need(r.ppi->get_value(0) == 0340 && (r.ppi->get_value(2) & 017) == 014, "PPI word/BSR");
        r.map->write_word(0161036, 1);
        need((r.ppi->get_value(2) & 017) == 015, "PPI BSR set");
        return true;
    } catch (const std::exception &e) { message = std::string(stage) + ": " + e.what(); return false; }
}
} // namespace pk11_io_checks
