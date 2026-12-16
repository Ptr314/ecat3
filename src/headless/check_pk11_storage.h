// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: ROM-free PK-11/16 D59/D62 pin stimuli, D61, Poll and snapshots.

#pragma once

#include "headless/check_pk11_io.h"
#include "emulator/devices/specific/pk11_storage.h"
#include <sstream>

namespace pk11_storage_checks {
using pk11_io_checks::good;
using pk11_io_checks::need;

// Exercise the real per-device snapshot boundary, without including
// host files in the small in-memory controller tests.
inline std::string save_controllers(DeviceManager &dm)
{
    StateWriter w(8);
    for (const char *name : {"s", "fdc", "hdc"}) {
        ComputerDevice *d = dm.get_device_by_name(name);
        w.begin_device(d->name, d->type);
        d->save_state(w);
        w.end_device();
    }
    return w.text();
}

inline void restore_controllers(DeviceManager &dm, SystemData &sd, const std::string &text)
{
    EmulatorConfig c;
    good(c.load_from_text(text));
    for (const char *name : {"s", "fdc", "hdc"}) {
        auto *section = c.get_device(name);
        need(section != nullptr, "missing controller section");
        good(dm.get_device_by_name(name)->load_state(StateReader(section, &sd)));
    }
    for (const char *name : {"s", "fdc", "hdc"}) dm.get_device_by_name(name)->state_restored();
}

inline bool check(std::string &message)
{
    std::ostringstream trace;
    try {
        EmulatorConfig config;
        good(config.load_from_text(
            "system { radix = 8 }\n"
            "cpu : 1801vm2 { clock = _8000000\n stopped = 1 }\n"
            "storage : pk11-storage { hdc = hd }\n"
            "hd : wd1010 {}\n"
            "pic : i8259 { ~ir[1] = storage.irq }\n"
            "edges : edge-probe { ~in = storage.irq }\n"
            "mapper : memory-mapper { @memory[&161040-&161057] = storage\n"
            "@memory[&161070-&161077] = storage[&30] }\n"));
        SystemData sd;
        sd.radix = 8;
        std::unique_ptr<DeviceManager> dm(new DeviceManager());
        InterfaceManager im(dm.get());
        register_all_devices(dm.get());
        dm->register_device("edge-probe", pk11_io_checks::create_edges);
        for (unsigned i = 0; i < config.get_devices_count(); ++i)
            if (!config.get_device(i)->type.empty()) good(dm->add_device(&im, config.get_device(i)));
        good(dm->load_devices_config(&sd));
        dm->reset_devices(true);
        auto *s = dynamic_cast<PK11Storage*>(dm->get_device_by_name("storage"));
        auto *pic = dynamic_cast<I8259*>(dm->get_device_by_name("pic"));
        auto *map = dynamic_cast<MemoryMapper*>(dm->get_device_by_name("mapper"));
        auto *edges = dynamic_cast<pk11_io_checks::Edges*>(dm->get_device_by_name("edges"));
        need(s && pic && map && edges, "storage fixture");
        auto field = [&](const char *name, unsigned i = 0) {
            DeviceFieldValue v;
            need(s->get_field(name, 0, 0, v), name);
            return v.values.at(i);
        };
        auto pos = [&]() { return field("buffer_pos"); };
        auto save = [&]() {
            StateWriter w(8);
            for (ComputerDevice *d : std::vector<ComputerDevice*>{s, pic, dm->get_device_by_name("hd")}) {
                w.begin_device(d->name, d->type);
                d->save_state(w);
                w.end_device();
            }
            return w.text();
        };
        auto restore = [&](const std::string &text) {
            EmulatorConfig state;
            good(state.load_from_text(text));
            for (unsigned i = 0; i < state.get_devices_count(); ++i) {
                auto *cd = state.get_device(i);
                good(dm->get_device_by_name(cd->name)->load_state(StateReader(cd, &sd)));
            }
            s->state_restored();
            pic->state_restored();
        };
        const unsigned buf = 0161040, sdh = 0161054, csr = 0161056, cnt = 0161076;
        const unsigned sizes[] = {256, 512, 1024, 128};
        for (unsigned v = 0; v < 256; ++v) {
            map->write_word(sdh, 0xff00 | v);
            const bool hd = v & 8;
            const unsigned unit = hd ? 2 : (v & 4 ? 1 : 0);
            need(map->get_direct(sdh + 1) == v && field("selection") == unit &&
                 field("selection",1) == (hd ? v % 8 : v % 2) &&
                 field("selection",2) == (!hd && (v & 2)) &&
                 field("selection",3) == !!(v & 16) &&
                 field("selection",4) == (hd ? sizes[(v / 32) % 4] : 0) &&
                 field("selection",5) == (hd && v >= 128), "SDH bits");
            need(im.get_interface_by_name("storage","select")->value == unit &&
                 im.get_interface_by_name("storage","side")->value == !(v & 1) &&
                 im.get_interface_by_name("storage","motor_on")->value == !(v & 16), "P11/P12 pins");
        }
        for (unsigned write = 0; write < 2; ++write) {
            for (unsigned a : {sdh, csr}) for (unsigned odd = 0; odd < 2; ++odd) {
                map->read(a == sdh ? csr : sdh);
                map->write(cnt, 2);
                if (write) map->write(a + odd, 0);
                else map->read(a + odd);
                need(field("buffer_dir") == (a == csr), "direction strobe");
                if (a == csr) map->write_word(buf, 0177777);
                else need(!map->read_word(buf), "open bus");
                need(pos() == 1024, "wrong direction moved counter");
                if (a == csr) map->read_word(buf);
                else map->write_word(buf, 0123456);
                need(pos() == 1025, "word shifted twice");
            }
        }
        uint8_t db = 0;
        map->write(cnt, 023);
        need(s->fd_drq(true, db) == PK11Storage::NoAck && pos() == 1536, "reset DACK");
        map->write(cnt, 0);
        map->write(0161074, 3);
        need(!field("tc") && !pos(), "preset generated TC or 161074 selected D65");

        // D59 read followed by write. Keep DRQ asserted across a snapshot.
        for (unsigned n = 1; n <= 4; ++n) {
            const unsigned length = n * 512, first = 2048 - length;
            for (unsigned pass = 0; pass < 2; ++pass) {
                map->read(pass ? csr : sdh);
                map->write(cnt, 4 - n);
                const unsigned physical[] = {512, 0, 1536, 1024};
                need(field("hdbufa") == physical[n - 1], "FD.CNT pin preset");
                const unsigned pulses = field("tc"), grants = field("transfers",2);
                for (unsigned i = 0; i < length; ++i) {
                    const uint8_t expected = uint8_t(37 * i + i / 256 + n);
                    db = pass ? 0 : expected;
                    const bool last = i + 1 == length;
                    if (last) need(field("hdbufa") == 1023, "A10 before TC");
                    const auto ack = s->fd_drq(true, db);
                    if (last) need(field("hdbufa") == 1024, "A10 after TC");
                    if (ack != (last ? PK11Storage::TerminalCount : PK11Storage::Dack) ||
                        pos() != (last ? 0 : first + i + 1) || db != expected ||
                        field("tc") != pulses + last) {
                        trace << " n=" << n << " pass=" << pass << " byte=" << i << " pos=" << pos();
                        throw std::runtime_error("DACK/data/TC");
                    }
                    if (last && !pass)
                        trace << " page " << 4-n << " DACK#" << i+1 << " DB=" << unsigned(db)
                              << " 2047->" << pos() << " TC+" << field("tc")-pulses << ",";
                    if (n == 4 && i == 256) {
                        auto before = save();
                        map->write(cnt, 020);
                        map->read(sdh);
                        map->write(buf, 0);
                        restore(before);
                        need(before == save(), "live DACK state");
                    }
                    db ^= 255;
                    need(s->fd_drq(true, db) == PK11Storage::NoAck &&
                         s->fd_drq(false, db) == PK11Storage::NoAck &&
                         field("transfers",2) == grants + i + 1, "duplicate DACK");
                }
                need(pos() == 0 && field("tc") == pulses + 1, "terminal count");
            }
        }
        // /BCS strobes alone wrap within a page. BDRQ between strobes
        // clocks D65 independently. Pre-increment the HD write page.
        map->write(sdh, 010);
        map->write(cnt, 2);
        for (unsigned i = 0; i < 512; ++i) map->write(buf, i / 256 + 10);
        map->read(csr);
        map->write(cnt, 1);
        for (unsigned pass = 0; pass < 2; ++pass) {
            s->hd_bdrq(true);
            need(pos() == 768, "D65.19 feedback rise");
            auto before = save();
            s->hd_bdrq(false);
            restore(before);
            s->hd_bdrq(true);
            need(pos() == 768, "repeated BDRQ");
            s->hd_bdrq(false);
            need(pos() == 1024, "D65.19 release rise");
            for (unsigned i = 0; i < 512; ++i) {
                db = pass ? i / 256 + 20 : 0;
                s->hd_byte(pass != 0, db);
                need(pos() == 1024 + (i+1)%512 && db == i / 256 + (pass ? 20 : 10), "BCS carry/data");
            }
            map->write(cnt, 1);
        }
        map->write(cnt, 2);
        map->read(csr);
        for (unsigned i = 0; i < 512; ++i) need(map->read(buf) == 20 + i / 256, "HD to CPU");
        need(field("tc") == 8 && field("transfers",3) == 1024, "HD false TC");

        // While A7 is high a BDRQ pulse cannot clock D65. Holding
        // BDRQ across falling A7 sets A8, even under /BCS.
        map->write(cnt, 3);
        for (unsigned i = 0; i < 128; ++i) s->hd_byte(true, db);
        s->hd_bdrq(true);
        s->hd_bdrq(false);
        need(pos() == 1664, "BDRQ while A7 high");
        s->hd_bdrq(true);
        for (unsigned i = 0; i < 128; ++i) s->hd_byte(true, db);
        need(pos() == 1792, "A8 with BDRQ high");
        s->hd_bdrq(false);
        need(!pos() && field("tc") == 8, "HD page wrap");
        for (unsigned i = 0; i < 384; ++i) map->write(buf, i);
        map->read(sdh);
        need(pos() == 384, "SDH read cleared D60");
        map->write(sdh, 3);
        need(pos() == 512, "SDH write with A7 high");

        pic->set_value(0, 022);
        pic->set_value(1, 0);
        auto poll = [&]() { pic->set_value(0, 014); return pic->get_value(0); };
        auto ir1 = [&]() { return (im.get_interface_by_name("pic","ir")->value >> 1) & 1; };
        edges->rises = edges->falls = 0;
        s->fd_irq(true);
        s->hd_irq(true);
        need(ir1() && poll() == 0201, "shared IRQ Poll");
        pic->set_value(0, 0141);
        auto both = save();
        DeviceFieldValue v;
        need(map->get_field("value16", buf, csr+1, v) && save() == both, "peek shifted/acknowledged");
        map->read_word(csr);
        need(field("irq_fd") && !field("irq_hd") && ir1() && !poll() &&
             edges->rises == 1 && !edges->falls, "HD ack pulsed IR1");
        trace << " IRQ FD+HD Poll=201, HD ack IR1=" << ir1() << " Poll=0";
        restore(both);
        s->fd_irq(false);
        need(!field("irq_fd") && field("irq_hd") && ir1() && !poll() &&
             edges->rises == 1 && !edges->falls, "FD ack pulsed IR1");
        map->read(csr);
        need(!ir1() && edges->falls == 1, "IR1 stuck");
        s->hd_irq(true);
        need(ir1() && edges->rises == 2 && poll() == 0201, "lost next edge");
        s->fd_irq(true);
        map->write(cnt, 020);
        need(ir1() && !field("irq_fd") && field("irq_hd"), "FD reset lost HD IRQ");
        trace << ", FD ack IR1=1 Poll=0, low-high Poll=201";
        // Even the isolated board (no drive references) must complete.
        dm->reset_devices(true);
        map->write(sdh, 050);
        map->write(csr, 040);
        dm->clock(0, 127);
        need(map->get_direct(csr)==0202 && !field("irq_hd"), "bare board BUSY");
        dm->clock(0, 1);
        need(field("irq_hd") && map->read(csr)==1 && map->read(buf+2)==4, "bare board timeout");
        message = trace.str();
        return true;
    } catch (const std::exception &e) {
        message = trace.str() + " " + e.what();
        return false;
    }
}
}
