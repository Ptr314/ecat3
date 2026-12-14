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

// Sampling at the data edge itself must still see the previous word.
struct Sampler : AddressableDevice {
    Interface init;
    unsigned init_ticks = 0;
    AddressableDevice *ram = nullptr;
    unsigned now = 0, edge = 0, at = 0, reads = 0, first = 0, last = 0;
    Sampler(InterfaceManager *im, EmulatorConfigDevice *cd) : AddressableDevice(im, cd), init(this, im, 1, "init", MODE_R) {
        m_clocked = can_read = true;
        addresable_size = 2;
    }
    void clock(unsigned n) override {
        if (ram && now <= edge && now+n > edge) last = ram->get_value_word(2);
        if (ram && now < edge && now+n >= edge) first = ram->get_value_word(2);
        if (init.value & 1) init_ticks += n;
        now += n;
    }
    unsigned get_direct(unsigned) override { return now >= 4 ? 1 : 0; }
    unsigned get_value(unsigned a) override { ++reads; at = now; return get_direct(a); }
    unsigned get_value_word(unsigned a) override { return get_value(a); }
    void set_value(unsigned, unsigned, bool) override {}
    static ComputerDevice *create(InterfaceManager *im, EmulatorConfigDevice *cd) { return new Sampler(im, cd); }
};

inline std::string effects(const BusReply &dram)
{
    Rig r("timing = vm2\nbus_sync = 1\n", Sampler::create, {011100,010211,000240});
    auto &s = *static_cast<Sampler*>(r.device("sampler"));
    BusReply io; io.window_ns = 125; io.reply_ns = 375;
    s.bus_reply = &io;
    r.mmu->bus_reply = &dram;
    r.cpu->set_context_value("R1", 0161600);
    r.cpu->set_context_value("R2", 7);
    s.now = 0;
    const unsigned rd = r.step();
    unsigned value = ~0u;
    for (auto v : r.cpu->get_register_values()) if (v.name == "R0") value = v.value;
    need(s.reads == 1 && s.now == rd, "status read count or double clock");
    r.cpu->set_context_value("R1", 040002);
    s.ram = r.ram;
    s.now = 0;
    s.edge = 28;
    const unsigned wr = r.step();
    need(s.now == wr, "write double clock");
    std::string trace = "DIN +" + std::to_string(s.at) + " R0=" + std::to_string(value)
        + " end=" + std::to_string(rd) + " RAM +" + std::to_string(s.edge) + "/+"
        + std::to_string(s.edge+1) + "=" + std::to_string(s.first) + "/" + std::to_string(s.last)
        + " end=" + std::to_string(wr);
    if (s.at != 17 || rd != 26 || wr != 32 || value != 1 || s.first != 0 || s.last != 7) throw std::runtime_error(trace);
    return trace;
}

struct Trace : k1801vm1::BusSink {
    using Event = k1801vm1::BusEvent;
    std::vector<Event> events;
    void event(const Event &e) override { events.push_back(e); }
    explicit Trace(Rig &r) { r.cpu->bus_sink = this; }
    void verify(uint64_t begin, uint64_t end, bool rom) const {
        uint64_t released = begin;
        for (const Event &e : events) {
            need((e.continuation ? e.strobe : e.sync) >= released &&
                 e.sync <= e.strobe && e.strobe <= e.data && e.data <= e.poll &&
                 e.poll <= e.release && e.release <= end, "time reversed or beyond tail");
            const unsigned p = unsigned((e.strobe/T) & 15);
            const bool ram = e.address < 0160000 && !(rom && e.address < 040000);
            const unsigned data = ram ? pk11_dram[p].data : e.address >= 0160000 ? 6 : 0;
            const unsigned poll = ram ? pk11_dram[p].poll : e.address >= 0160000 ? 8 : 0;
            if (e.timeout || e.data != e.strobe + data*T || e.poll != e.strobe + poll*T ||
                e.release != e.poll + (e.write ? 3 : 4)*CLC)
                throw std::runtime_error("RPLY VA=" + std::to_string(e.address)
                    + " p=" + std::to_string(p) + " strobe T=" + std::to_string(e.strobe/T)
                    + " expected T=" + std::to_string(e.strobe/T+data)
                    + " actual T=" + std::to_string(e.data/T));
            released = e.release;
        }
    }
};

const char sync_options[] = "timing = vm2\nbus_sync = 1\n";

// Straight-line mixes. BR .+2 and SOB R5,0 still exercise discarded
// prefetch, including the last iteration. The control is the batch VM2.
inline void mixes(const BusReply &dram)
{
    struct Item { unsigned op, reads, writes; };
    const Item ops[] = {
        {010001,1,0}, {011100,2,0}, {010011,1,1}, {011112,2,1},
        {0110012,2,1}, {005212,2,1}, {060012,2,1}, {020012,2,0},
        {000400,2,0}, {000240,1,0}, {011304,2,0}, {005712,2,0},
        {0111204,2,0}, {000241,1,0}, {005704,1,0}, {077500,2,0}
    };
    BusReply io; io.window_ns = 125; io.reply_ns = 375;
    for (bool rom : {false,true}) for (unsigned phase = 0; phase < 8; ++phase) {
        Rig a(sync_options, Sampler::create, {000240}, rom);
        Rig b("timing = vm2\n", Sampler::create, {000240}, rom);
        unsigned seed = 0x11a60000u + phase;
        Item code[320];
        for (Item &item : code) {
            seed = 1664525u * seed + 1013904223u;
            item = ops[seed >> 28];
        }
        for (Rig *r : {&a,&b}) {
            r->mmu->bus_reply = &dram;
            r->device("sampler")->bus_reply = &io;
            r->cpu->set_context_value("R0",040002);
            r->cpu->set_context_value("R1",040002);
            r->cpu->set_context_value("R2",040005);
            r->cpu->set_context_value("R3",0161601);
            r->cpu->set_context_value("R5",2);
            Rig::put(r->ram,2,{040002,2});
            unsigned pc = 02002;
            for (auto item : code) {
                (rom ? r->rom : r->ram)->set_value_word(pc,item.op,true);
                pc += 2;
            }
            r->cpu->timing()->idle(16 + phase);
            r->dm->clock(0,16 + phase);
            r->step();
        }
        Trace log(a);
        auto &ta = *a.cpu->timing(), &tb = *b.cpu->timing();
        const auto initial = Rig::values(a.cpu,"bus_accesses");
        unsigned reads = 0, writes = 0, sob = 0, index = 0;
        for (auto item : code) {
            log.events.clear();
            const uint64_t start = ta.m_now;
            const unsigned dt = a.step(), control = b.step();
            if (item.op == 077500 && ++sob == 2) --item.reads;
            reads += item.reads;
            writes += item.writes;
            try {
                need(dt == control && ta.m_start == tb.m_start && ta.m_s0 == tb.m_s0 &&
                     ta.m_now == tb.m_now && ta.m_now == start + dt*CLC, "queue mismatch");
                need(log.events.size() == item.reads + item.writes, "cycle count");
                need(log.events.front().address == 02004 + 2*index, "first A+2");
                need(log.events.front().strobe == log.events.front().sync + CLC, "stream strobe");
                if (item.op == 0110012 || item.op == 005212 || item.op == 060012) {
                    const auto &rd = log.events[1], &wr = log.events[2];
                    need(wr.continuation && wr.write && !rd.write && rd.sync == wr.sync &&
                         wr.address == 040005 && rd.width == (item.op == 0110012 ? 8u : 16u)
                         && wr.strobe == rd.release + 6*CLC, "DATIO linkage");
                }
                log.verify(start,ta.m_now,rom);
            } catch (const std::exception &e) {
                throw std::runtime_error(std::string(rom ? "HALT " : "USER ") + "phase " +
                    std::to_string(phase) + " index " + std::to_string(index) + " op " +
                    std::to_string(item.op) + " CLC " + std::to_string(dt) + "/" +
                    std::to_string(control) + " " + e.what());
            }
            ++index;
        }
        const auto counts = Rig::values(a.cpu,"bus_accesses");
        need(counts[0]-initial[0] == reads && counts[1]-initial[1] == writes &&
             !a.c("timeouts") && a.cpu->get_registers() == b.cpu->get_registers() &&
             a.ram->get_value_word(4) == b.ram->get_value_word(4), "mix totals");
    }
}

inline void exceptions(const BusReply &dram)
{
    {
        Rig r(sync_options, nullptr, {000240,000240,000240});
        r.mmu->bus_reply = &dram;
        r.ppi->set_value(2,004);
        r.step();
        need(r.cpu->get_pc() == 02002 && !r.c("iako_count"), "VIRQ early");
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        need(v.size() == 6 && v[0].write && v[1].write && !v[0].halt && !v[1].halt &&
             v[0].address == 07776 && v[1].address == 07774 && v[1].value == 02002 &&
             v[2].role == Timing::R_NONE && v[2].timeout &&
             v[2].sync == v[1].release+4*CLC && v[2].release == v[2].sync+128*CLC &&
             v[3].sync == v[2].release+5*CLC && v[3].halt && v[3].address == 0274 &&
             v[4].halt && v[4].address == 0276 && v[5].address == 01446 &&
             r.c("iako_timeouts") == 1 && !r.c("timeouts"), "USER pushes, IAKO and HALT 274");
    }
    {
        Rig r(sync_options, nullptr, {000021,000031,000240}, true);
        r.cpu->set_context_value("R5",0100);
        Rig::put(r.ram,0100,{012345});
        Trace trace(r);
        r.step(); r.step();
        const auto &v = trace.events;
        need(v.size() == 4 && v[0].halt && v[0].address == 02002 && !v[1].halt &&
             v[1].address == 0100 && v[1].value == 012345 && v[2].halt && v[2].address == 02004 &&
             !v[3].halt && v[3].address == 0100 && v[3].write && v[3].value == 012345,
             "MFUS/MTUS remapped the stream");
    }
    {
        Rig r(sync_options, nullptr, {013737,0162000,0161000});
        r.mmu->bus_reply = &dram;
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        need(v.size() == 7 && v[0].address == 02002 && v[1].address == 0162000 && v[1].timeout &&
             v[1].release == v[1].strobe + Timing::VM2_BUS_TIMEOUT*CLC &&
             v[2].sync > v[1].release && v[2].address == 07776 && v[3].address == 07774 &&
             v[4].address == 4 && v[5].address == 6 && v[6].address == 06000 &&
             r.cpu->get_pc() == 06000 && r.c("timeouts") == 1, "aborted source or 004 pipeline");
        trace.events.clear();
        r.step();
        need(trace.events.size() == 2 && trace.events[0].address == 06002, "004 refill");
    }
    {
        Rig r(sync_options);
        r.cpu->set_context_value("PC",0157776);
        Rig::put(r.ram,017776,{000401});
        r.step();
        need(!r.c("timeouts") && r.cpu->get_pc() == 0160002, "discarded prefetch fault");
        r.step();
        need(r.c("timeouts") == 1 && r.c("timeout_address") == 0160002 &&
             r.cpu->get_pc() == 06000, "missing demanded opcode fault");
    }
    {
        Rig r(std::string(sync_options)+"~aclo = !stim.value[0]\n",Sampler::create,{000005,000001});
        auto &s = *static_cast<Sampler*>(r.device("sampler"));
        r.pic->set_value(1,1);
        Rig::put(r.ram,024,{04000,0200});
        Trace trace(r);
        const auto previous = s.now;
        const auto init = s.init_ticks;
        const auto dt = r.step();
        if (dt != 1039 || s.now != previous+1039 || s.init_ticks-init != 1039 ||
            Rig::field(r.pic,"irr") != 1 || (s.init.value & 1))
            throw std::runtime_error("RESET " + std::to_string(dt) + " clock " + std::to_string(s.now-previous)
                + " INIT " + std::to_string(s.init_ticks-init) + " IRR " + std::to_string(Rig::field(r.pic,"irr"))
                + " pin " + std::to_string(s.init.value));
        r.step();
        need(r.cpu->waiting(), "WAIT not entered");
        trace.events.clear();
        const auto idle = s.now;
        for (unsigned i = 0; i < 10; ++i) need(r.step() == 8, "idle clocks");
        need(s.now == idle+80 && trace.events.empty(), "idle clocking or extra fetch");
        r.stim->set_value(0,1);
        r.step();
        need(!r.cpu->waiting() && r.cpu->get_pc() == 04000 && trace.events.size() == 5,
             "WAIT ACLO entry");
    }
}

inline void collisions(const BusReply &dram)
{
    for (unsigned mode : {0u,1u,2u,3u}) {
        // Write INC R3 over the prefetched NOP, through (PC), one
        // word further ahead, or into the target of the next BR.
        Rig r(sync_options, nullptr, {mode == 1 ? 010017u : 010011u,
             mode == 3 ? 000401u : 000240u,000240,000240,000240});
        r.mmu->bus_reply = &dram;
        r.cpu->set_context_value("R0",005203);
        r.cpu->set_context_value("R1",mode == 3 ? 02006 : mode == 2 ? 02004 : 02002);
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        need(v.size() == (mode == 1 ? 3u : 2u) && v[0].address == 02002 &&
             v[1].write && (mode != 1 || v[2].value == 005203), "write after prefetch");
        std::string state;
        r.state(false,state);
        const auto before = r.cpu->timing()->m_now;
        trace.events.clear();
        r.step();
        if (mode == 0) {
            need(v.size() == 3 && v[0].address == 02004 && v[1].address == 02002 &&
                 v[1].value == 005203 && v[2].address == 02004 &&
                 v[1].sync == v[0].release+17*CLC && v[2].sync == v[1].release+3*CLC,
                 "refetch sequence");
            trace.verify(before,r.cpu->timing()->m_now,false);
        } else need(v.size() == (mode == 3 ? 2u : 1u), "spurious refetch");
        if (mode >= 2) r.step();
        std::string after, replay;
        r.state(false,after);
        r.state(true,state);
        r.step();
        if (mode >= 2) r.step();
        r.state(false,replay);
        need(after == replay, "restore with pending opcode");
        for (auto v : r.cpu->get_register_values())
            if (v.name == "R3") need(v.value == 1, "modified opcode lost");
    }
}

inline void boundaries(const BusReply &dram)
{
    {
        // MOVB #7,@#040002 reads the immediate twice, never the word
        // after the address as a third extension. INC (PC)+ has a real
        // read half even though its destination is in the stream.
        Rig r(sync_options,nullptr,{0112737,7,040002,005227,3,000240});
        r.mmu->bus_reply = &dram;
        Trace trace(r);
        const auto start = r.cpu->timing()->m_now;
        r.step(); r.step();
        const auto &v = trace.events;
        need(v.size() == 10 && v[0].address == 02002 && v[1].address == 02002 &&
             v[2].address == 02004 && v[3].address == 040002 && v[4].continuation &&
             v[5].address == 02006 && v[6].address == 02010 && v[7].address == 02010 &&
             v[8].continuation && v[8].address == 02010 && v[8].value == 4 &&
             v[9].address == 02012, "immediate address / DATIO");
        trace.verify(start,r.cpu->timing()->m_now,false);
    }
    {
        Rig r(sync_options,nullptr,{006402,000240,0,01234});
        r.mmu->bus_reply = &dram;
        r.cpu->set_context_value("R5",03000);
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        need(v.size() == 3 && v[0].address == 02002 && v[1].address == 02006 &&
             v[1].role == Timing::R_DATA && v[2].address == 03000 &&
             v[1].strobe >= v[0].strobe + 16*CLC, "MARK stack overlap");
    }
    for (unsigned divisor : {0u,2u}) {
        Rig r(sync_options,nullptr,{0071027,divisor,000240});
        Rig b("timing = vm2\n",nullptr,{0071027,divisor,000240});
        Trace trace(r);
        need(r.step() == b.step() && trace.events.size() == 2 &&
             trace.events[1].sync-trace.events[0].release == (divisor ? 127 : 131)*CLC,
             "DIV outcome before final prefetch");
    }
    {
        // A T trap starts after the instruction. A write whose release
        // outlasts the ALU is never moved behind the first stack push.
        Rig r(sync_options,nullptr,{010011,000240});
        r.mmu->bus_reply = &dram;
        r.cpu->set_context_value("R1",040002);
        r.cpu->set_context_value("PSW",020);
        Rig::put(r.ram,014,{03000,0200});
        Trace trace(r);
        const auto begin = r.cpu->timing()->m_now;
        r.step();
        need(r.cpu->get_pc() == 03000 && trace.events.size() == 7 &&
             trace.events[1].write && trace.events[2].address == 07776, "trace trap order");
        trace.verify(begin,r.cpu->timing()->m_now,false);
    }
    {
        // A dependent WaitSource sees its own clock plus the remaining
        // distance to the strobe. The preceding SYNC must not count twice.
        struct Relative : WaitSource {
            Sampler *sampler;
            std::vector<unsigned> strobes;
            unsigned wait_states(unsigned, bool, unsigned offset) override {
                strobes.push_back(sampler->now + offset);
                return 3;
            }
        } wait;
        Rig r(sync_options,Sampler::create,{005211,000240});
        r.cpu->set_context_value("R1",040002);
        auto &s = *static_cast<Sampler*>(r.device("sampler"));
        s.now = 0;
        wait.sampler = &s;
        r.mmu->wait_source = &wait;
        r.mmu->bus_reply = &dram;
        Trace trace(r);
        const auto begin = r.cpu->timing()->m_now;
        r.step();
        need(trace.events.size() == 3 && wait.strobes.size() == 3, "WaitSource calls");
        for (unsigned i = 0; i < 3; ++i) {
            const auto &e = trace.events[i];
            need(e.strobe == begin + wait.strobes[i]*CLC && e.data == e.strobe + 3*CLC,
                 "WaitSource offset or double RPLY");
        }
    }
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
        mixes(dram);
        exceptions(dram);
        collisions(dram);
        boundaries(dram);
        message = "16 phases, 16 x 320 instructions, ACLO/IAKO, DATIO, state, refetch, RESET/WAIT. " + effects(dram);
        return true;
    } catch (const std::exception &e) { message = e.what(); return false; }
}
}
