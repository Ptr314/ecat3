// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: S11, independent p11 races and live VM2 MOV across video DMA.

#pragma once

#include <algorithm>
#include "headless/check_pk11_bus.h"
#include "headless/pk11_beam_vectors.h"
#include "headless/renderer_null.h"
#include "emulator/devices/specific/pk11_display.h"

namespace pk11_beam_checks {
using pk11_bus_checks::Rig;
using pk11_bus_checks::need;
using pk11_bus_checks::Trace;
using pk11_bus_checks::T;
using pk11_bus_checks::CLC;
const unsigned Frame = 319488, Field = 12288;

struct Test {
    NullRenderer renderer;
    Rig r;
    PK11Display *d;
    unsigned now, seed = 0x11be0001;
    bool split;

    explicit Test(bool chunks = false, bool render = true)
        : r(pk11_bus_checks::sync_options, nullptr, {010011,000001}, true, true),
          d(dynamic_cast<PK11Display*>(r.dm->get_device_by_name("display"))), split(chunks)
    {
        need(d != nullptr, "display");
        now = field("time");
        // The first nonzero PA on the video bus is 4 at T=91.
        need(now == 2*r.c("bus_clocks") && now < 91, "JMP epoch");
        // Same input as beam_reference.py. JMP used only the console ROM.
        auto ram = dynamic_cast<RAM*>(r.ram);
        std::fill_n(ram->get_buffer(), 65536, 0);
        Rig::put(ram, 4, {0x400,0,0x800,0});
        for (unsigned i = 0; i < 300; ++i) {
            Rig::put(ram, 0x2000+4*i, {0xc00,0});
            Rig::put(ram, 0x2800+4*i, {0xc40,0});
        }
        Rig::put(ram, 0x3000, {0x1000,0x1b40});
        Rig::put(ram, 0x3100, {0x1040,0x1b40});
        Rig::put(ram, 0x4000, {0xe4e4,0xe4e4,0xe4e4,0xe4e4});
        Rig::put(ram, 0x4100, {0x5555,0x5555,0x5555,0x5555});
        Rig::put(ram, 0x104c, {0x1c00,0x03e0});
        Rig::put(ram, 0x114c, {0x1800,0x07e0});
        if (render) {
            renderer.init_screen(nullptr, 832, 300, 1, 1);
            d->set_renderer(renderer);
        }
        trace();
    }

    void trace() {
        // Up to the first change in visible row 0 or 1.
        pk11_halt_checks::good(d->send_command("trace", "_850"));
    }

    unsigned page(unsigned t, unsigned pa) {
        const auto dma = Rig::values(d, "trace");
        for (unsigned i = 0; i < dma.size(); i += 6)
            if (dma[i] == t) {
                if (dma[i+1] || dma[i+2] != pa)
                    throw std::runtime_error("T=" + std::to_string(t) + " PA expected " +
                        std::to_string(pa) + " actual " + std::to_string(dma[i+2]));
                return dma[i+3];
            }
        throw std::runtime_error("missing DMA T=" + std::to_string(t));
    }

    unsigned field(const char *key) { return Rig::field(d, key); }

    void to(unsigned end) {
        need(now <= end, "time reversed");
        while (now < end) {
            seed = 1664525u*seed + 1013904223u;
            const unsigned dt = split ? std::min(end-now, 1+seed%37) : end-now;
            d->advance(dt);
            now += dt;
        }
    }

    void write(unsigned t, unsigned pa, unsigned word) {
        // advance stops BEFORE its next T. The latch wins a tie.
        to(t+1);
        r.ram->set_value_word(pa, word, true);
    }

    void mov(unsigned data, unsigned pa, unsigned word) {
        BusReply dram;
        dram.window_ns = 1000;
        dram.phase_ns = dram.reply_ns = 188;
        r.mmu->bus_reply = &dram;
        const unsigned va = 040000 + (pa & 4095);
        r.map->write_word(0161204, (pa >> 12) << 4);
        need(r.mmu->physical_address(va) == pa, "HR2");
        r.cpu->set_context_value("R0", word);
        r.cpu->set_context_value("R1", va);
        // Move both clocks to the desired instruction phase, as in S08.
        // Only the VM2 issues the write. Verify its actual data edge.
        auto &timing = *r.cpu->timing();
        const unsigned idle = (data-40-now)/2;
        timing.idle(idle);
        r.dm->clock(0, idle);
        const auto start = timing.m_now;
        Trace trace(r);
        r.step();
        r.cpu->bus_sink = nullptr;
        r.mmu->bus_reply = nullptr;
        trace.verify(start, timing.m_now, true);
        need(trace.events.size() == 2, "MOV cycle count");
        const auto &e = trace.events.back();
        need(e.write && e.address == va && e.value == word && e.width == 16, "MOV DOUT");
        if (e.data != data*T)
            throw std::runtime_error("DOUT T expected " + std::to_string(data) +
                                     " actual " + std::to_string(e.data/T));
        now = field("time");
        need(now*CLC == 2*timing.m_now && r.ram->get_value_word(pa) == word, "MOV time/RAM");
    }
};

inline void race(const PK11BeamVector &v, int delta, bool split, const std::vector<uint8_t> &base)
{
    Test test(split);
    const unsigned old = test.r.ram->get_value_word(v.pa);
    const bool guest = delta == -5 || delta == 11;
    if (guest) test.mov(v.fetch+delta, v.pa, v.word);
    else test.write(v.fetch+delta, v.pa, v.word);

    if (test.now <= v.fetch) test.to(v.fetch+1);
    const unsigned pair = test.page(v.fetch, v.pa & ~3u);
    const unsigned word = (pair >> (8*(v.pa & 2))) & 65535;
    const unsigned expected = v.delta < 0 ? v.word : old;
    if (word != expected)
        throw std::runtime_error("word expected " + std::to_string(expected) +
                                 " actual " + std::to_string(word));
    bool changed = false;
    for (unsigned frame = 0; frame < 2; ++frame) {
        const unsigned end = (frame+1)*Frame;
        if (frame && !changed) test.trace();
        if (!changed && v.first < end) {
            test.to(v.first+1);
            test.page(v.pixel_fetch, v.pixel_pa);
            const unsigned index = Rig::values(test.d, "pipeline").at(9);
            if (index != v.index)
                throw std::runtime_error("T=" + std::to_string(v.first) + " index expected " +
                                         std::to_string(v.index) + " actual " + std::to_string(index));
        }
        test.to(end);
        need(test.field("dma") == (frame+1)*18463 && test.field("cas") == (frame+1)*36926 &&
             test.d->frames_done() == frame+1, "DMA/CAS/frame count");
        if (!changed) {
            const auto pixels = test.renderer.get_screenshot();
            need(pixels.size() == base.size(), "surface");
            const auto it = std::mismatch(base.begin(), base.end(), pixels.begin()).first;
            if (it != base.end()) {
                const unsigned pos = unsigned(it-base.begin())/4;
                const unsigned t = frame*Frame + Field + pos/832*1024 + pos%832;
                if (t != v.first) throw std::runtime_error("first T expected " +
                    std::to_string(v.first) + " actual " + std::to_string(t));
                for (unsigned j = 0; j < 4; ++j)
                    need(pixels[4*pos+j] == ((v.rgba >> (8*j)) & 255), "first RGBA");
                changed = true;
            }
        }
        need(test.field("frame_crc") == v.crc[frame], "S09 frame CRC32");
    }
    need(changed, "no visible change");
}

// Observe the beam at the actual data edge, before the instruction tail.
inline void reset_phase(bool cold, unsigned delay)
{
    BusReply dram;
    dram.window_ns = 1000;
    dram.phase_ns = dram.reply_ns = 188;
    Rig r(pk11_bus_checks::sync_options, nullptr, {000240}, true, true);
    r.mmu->bus_reply = &dram;
    auto d = r.dm->get_device_by_name("display");
    Rig::put(r.rom, 01000, {012700,1,012701,040002,010011,000240});
    auto &timing = *r.cpu->timing();
    timing.idle(delay);
    r.dm->clock(0, delay);
    const unsigned t = 2*r.c("bus_clocks");
    need(Rig::field(d, "time") == t, "before reset");
    r.dm->reset_devices(cold);
    if (Rig::field(d, "time") != t || Rig::field(d, "dram_phase") != t%16)
        throw std::runtime_error("reset at T=" + std::to_string(t) +
                                 " beam T=" + std::to_string(Rig::field(d, "time")));
    r.step();
    r.step();
    struct Watch : Trace {
        ComputerDevice *display;
        unsigned beam = 0;
        Watch(Rig &r, ComputerDevice *d) : Trace(r), display(d) {}
        void event(const Event &e) override {
            Trace::event(e);
            if (e.write) beam = Rig::field(display, "time");
        }
    } watch(r, d);
    const auto start = timing.m_now;
    r.step();
    r.cpu->bus_sink = nullptr;
    watch.verify(start, timing.m_now, true);
    need(watch.events.size() == 2 && watch.events.back().address == 040002 &&
         watch.events.back().write && watch.events.back().data == watch.beam*T &&
         watch.beam%16 == 6, "MOV data and beam must coincide at p6, 5T before p11");
}

inline bool check(std::string &message)
{
    std::string stage = "setup";
    try {
        for (bool cold : {true, false}) {
            stage = cold ? "cold reset" : "soft reset";
            for (unsigned delay = 0; delay < 8; ++delay) reset_phase(cold, delay);
        }
        stage = "reference";
        Test reference;
        reference.to(Frame);
        const auto base = reference.renderer.get_screenshot();
        for (const auto &v : pk11_beam) {
            // p6 is the closest reachable DOUT in either direction.
            for (int delta : {-5, -1, 0, 1, 11}) {
                if ((delta < 0) != (v.delta < 0)) continue;
                stage = std::string(v.name) + " p11 T=" + std::to_string(v.fetch) +
                        " PA=" + std::to_string(v.pa) + " delta=" + std::to_string(delta);
                race(v, delta, false, base);
                if (delta >= -1 && delta <= 1) race(v, delta, true, base);
            }
        }
        stage = "two writes";
        Test pulse(true, false);
        pulse.write(12298, 0x4004, 0x5555);
        pulse.write(12300, 0x4004, 0xe4e4);
        pulse.to(12303);
        need(Rig::values(pulse.d, "pipeline").at(9) == 77, "p12 overwrote p11");
        pulse.to(13327);
        need(Rig::values(pulse.d, "pipeline").at(9) == 76, "next row stale");
        Test palette(false, false);
        palette.write(2859, 0x104e, 0x031c);
        palette.write(2860, 0x114e, 0x0718);
        palette.to(Frame);
        need(palette.field("frame_crc") == 0x96b00b92, "old H/new L");
        palette.to(2*Frame);
        DeviceFieldValue v;
        need(palette.d->get_field("clut", 78, 78, v) && v.values.at(0) == 0x1c18, "new H/new L");
        message = "8 cold + 8 soft reset phases, 7 targets, 21 p11 races x 2 steps, 14 VM2 MOV, pulse and split CLUT";
        return true;
    } catch (const std::exception &e) { message = stage + ": " + e.what(); return false; }
}
}
