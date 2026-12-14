// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11/16 DRAM slots vs PLM vectors and live VM2 strobes.

#pragma once

#include "headless/check_pk11_halt.h"
#include "headless/pk11_dram_vectors.h"

namespace pk11_bus_checks {
using Timing = Vm1BusTiming;
using pk11_halt_checks::need;
using pk11_halt_checks::Rig;
const unsigned CLC = Timing::TICKS_PER_CLOCK, T = CLC / 2;

inline void compare(const Timing::Vm2Cycle &c, unsigned st, unsigned data, unsigned poll,
                    unsigned release, unsigned phase, const char *name)
{
    const unsigned actual[] = {c.strobe, c.data, c.poll, c.release};
    const unsigned expected[] = {st, data, poll, release};
    const char *signals[] = {"strobe", "data", "poll", "release"};
    for (unsigned i = 0; i < 4; ++i)
        if (actual[i] != expected[i] * T)
            throw std::runtime_error(std::string(name) + " p=" + std::to_string(phase)
                + " " + signals[i] + " ticks from m_start expected " + std::to_string(expected[i]*T)
                + " actual " + std::to_string(actual[i]));
}

inline void slots(const BusReply &dram)
{
    Timing t(8000000, Timing::CHIP_VM2);
    need(t.m_start == CLC && !t.m_now, "power-on anchor");
    // Include a high absolute epoch, an even post-write anchor and odd T
    // stimuli unavailable to a whole-CLC processor.
    for (unsigned anchor : {1u, 4u, 7u}) {
        t.m_start = ((uint64_t(1) << 34) + anchor) * CLC;
        t.state_restored();
        for (unsigned p = 0; p < 16; ++p) {
            unsigned st = 16 + ((p + 16 - 2*anchor) & 15);
            const auto &v = pk11_dram[p];
            auto rd = t.cycle_vm2(st*T, Timing::K_READ, &dram, nullptr, 040002);
            compare(rd, st, st+v.data, st+v.poll, st+v.release, p, "DIN USER 040002");
            auto wr = t.cycle_vm2(st*T, Timing::K_WRITE, &dram, nullptr, 040002, WaitSource::WAIT_BYTE);
            compare(wr, st, st+v.data, st+v.poll, st+v.release-2, p, "DOUT USER 040002");
            auto rmw = t.cycle_vm2(rd.release+6*CLC, Timing::K_WRITE, &dram, nullptr, 040002,
                                   WaitSource::WAIT_RMW);
            compare(rmw, st+v.dout, st+v.write_data, st+v.write_poll, st+v.write_release, p, "DATIO USER 040002");
        }
    }
    Timing u(8000000, Timing::CHIP_VM2);
    BusReply rom, io;
    rom.window_ns = io.window_ns = 125;
    io.reply_ns = 375;
    for (unsigned st = 0; st < 16; st += 2) {
        compare(u.cycle_vm2(st*T, Timing::K_READ, &rom, nullptr, 0), st, st, st, st+8,
                (st+2)&15, "ROM HALT 000000");
        for (auto k : {Timing::K_READ, Timing::K_WRITE})
            compare(u.cycle_vm2(st*T, k, &io, nullptr, 0161200),
                    st, st+6, st+8, st+(k == Timing::K_READ ? 16 : 14), (st+2)&15, "D35 HALT 161200");
    }
    // Guard for S08: video CAS at 11T and 27T straddle this write.
    // Moving the request from 4T back to 2T changes the FIRST latch only.
    for (unsigned st : {2u, 4u, 9u}) {
        auto c = u.cycle_vm2((st-2)*T, Timing::K_WRITE, &dram, nullptr, 040002);
        const uint64_t data = u.m_start + c.data;
        need(data == (st == 2 ? 6 : 22)*T && (data < 11*T) == (st == 2) && data < 27*T, "slot shift");
    }
}

// Test-only second run: answer with PLM delays, watching the actual offsets
// of finish(), including prefetch and the second strobe of DATIO.
struct Probe : WaitSource {
    uint64_t now = 0;
    unsigned reads = 0, writes = 0, rmw = 0;
    std::vector<uint64_t> times;
    unsigned wait_states(unsigned, bool, unsigned) override { throw std::runtime_error("missing flags"); }
    unsigned wait_cycle(unsigned, unsigned flags, unsigned offset) override {
        const uint64_t at = (now + offset)*2;
        times.push_back(at);
        unsigned p = unsigned(at & 15);
        unsigned &mask = (flags & WAIT_RMW) ? rmw : (flags & WAIT_WRITE) ? writes : reads;
        mask |= 1u << p;
        return (pk11_dram[p].data + 1)/2;
    }
};

inline void guest(const BusReply &dram)
{
    // Same USER program, normal bus-timing vs an independent WaitSource.
    Probe probe;
    Rig a("timing = vm2\nreply_delay = _2\n"), b("timing = vm2\nreply_delay = _5\n");
    auto &ta = *a.cpu->timing(), &tb = *b.cpu->timing();
    a.mmu->bus_reply = &dram;
    b.mmu->wait_source = &probe;
    for (Rig *r : {&a, &b}) {
        r->pic->set_value(1, 1); // mask IR0 from RESET so WAIT can run
        Rig::put(r->ram, 02000, {012701,040002,012700,1,010011,060011,020011,000240,
                                 000240,000240,000005,000001});
    }
    std::string state;
    for (unsigned i = 0; i < 8; ++i) {
        probe.now = tb.m_now / CLC;
        probe.times.clear();
        a.step(); b.step();
        need(ta.m_now == tb.m_now && ta.m_start == tb.m_start && ta.m_s0 == tb.m_s0,
             "template vs PLM wait or reply_delay leaked into template");
        if (i == 2) a.state(false, state);
        if (i == 3) {
            need(probe.times.size() == 3 && a.m("writes") == 2, "ADD strobe count");
            const uint64_t din = probe.times[1];
            need(probe.times[2] == din + pk11_dram[din & 15].dout, "ADD r2w");
            const uint64_t end = ta.m_now, release = ta.m_start;
            a.state(true, state);
            a.step();
            need(ta.m_now == end && ta.m_start == release && a.ram->get_value_word(2) == 2,
                 "restore before DATIO");
        }
    }
    const uint64_t before = ta.m_now;
    a.step(); b.step();
    need(ta.m_now-before == 1039*CLC && tb.m_now-before == 1042*CLC, "RESET fallback");
    a.step(); b.step();
    need(a.cpu->waiting() && b.cpu->waiting() && ta.m_now-before == (1039+17)*CLC &&
         tb.m_now-before == (1042+20)*CLC, "WAIT fallback");
    const auto idle = ta.m_now;
    a.step();
    need(ta.m_now == idle+8*CLC, "WAIT idle");
    need(probe.reads == 0x4044 && probe.writes == 0x4000 && probe.rmw == 0x0400, "guest phases");
}

inline void phases(const BusReply &dram)
{
    Probe probe;
    // Isolate normal templates: interrupt entry has an internal R_NONE.
    for (unsigned f = 0; f < Timing::F2_INTERRUPT; ++f) {
        const Timing::Step *steps = nullptr;
        const unsigned n = Timing::steps2_of(f, &steps);
        if (!n) continue;
        for (unsigned clc = 1; clc < 8; clc += 2) {
            Timing a(8000000, Timing::CHIP_VM2), b(8000000, Timing::CHIP_VM2);
            a.idle(clc); b.idle(clc);
            probe.now = clc;
            probe.times.clear();
            for (unsigned i = 0; i < n; ++i) {
                const auto &s = steps[i];
                if (s.role == Timing::R_PREFETCH || s.role == Timing::R_NONE) continue;
                for (unsigned j = 0; j < (s.kind == Timing::K_RMW ? 2u : 1u); ++j) {
                    const bool write = s.kind == Timing::K_WRITE || j == 1;
                    a.record(040002, write, s.role == Timing::R_STREAM, &dram);
                    b.record(040002, write, s.role == Timing::R_STREAM, nullptr, &probe);
                }
            }
            int clocks = a.finish(f, &dram, false, nullptr, 02002);
            if (clocks != b.finish(f, nullptr, false, &probe, 02002) ||
                a.m_start != b.m_start || a.m_s0 != b.m_s0)
                throw std::runtime_error("form " + std::to_string(f) + " initial CLC " + std::to_string(clc));
        }
    }
    need(probe.reads == 0x4444 && probe.writes == 0x4444 && probe.rmw == 0x0400, "normal phases");

    // ACLO in USER: two pushes, vector 024, prefetch, then ADD (DATIO)
    // in the handler. Vary only the idle interval before the edge.
    for (unsigned i = 0; i < 8; i += 2) {
        Rig r("timing = vm2\n~aclo = !stim.value[0]\n");
        Rig::put(r.ram, 024, {04000,0200});
        Rig::put(r.ram, 04000, {060011,013702,040002,000240});
        r.cpu->set_context_value("R1", 040002);
        r.mmu->wait_source = &probe;
        auto &t = *r.cpu->timing();
        t.idle(16+i);
        r.stim->set_value(0, 1);
        probe.now = t.m_now / CLC;
        probe.times.clear();
        r.step();
        need(r.cpu->get_pc() == 04000 && probe.times.size() == 5, "ACLO vector");
        probe.now = t.m_now / CLC;
        r.step();
        need(probe.times.size() == 8 && probe.times[7] == probe.times[6] + pk11_dram[probe.times[6]&15].dout,
             "DATIO after ACLO");
        probe.now = t.m_now / CLC;
        r.step(); // MOV @#040002,R2: 6 CLC from the literal release to data DIN
        need(probe.times.size() == 11 && (probe.times[9] & 15) == 12, "absolute DIN after ACLO");
    }
    if (probe.reads != 0x5555 || probe.writes != 0x5555 || probe.rmw != 0x1400)
        throw std::runtime_error("phase masks with ACLO " + std::to_string(probe.reads) + "/" +
                                 std::to_string(probe.writes) + "/" + std::to_string(probe.rmw));
}

inline bool check(std::string &message)
{
    try {
        BusReply dram;
        dram.window_ns = 1000;
        dram.phase_ns = dram.reply_ns = 188;
        slots(dram);
        guest(dram);
        phases(dram);
        message = "16 phases, normal + ACLO, DATIO, state, RESET/WAIT";
        return true;
    } catch (const std::exception &e) { message = e.what(); return false; }
}
}
