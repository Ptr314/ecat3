// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11/16 DRAM slots vs PLM vectors and live VM2 strobes.

#pragma once

#include "headless/check_pk11_halt.h"
#include "headless/pk11_dram_vectors.h"
#include <algorithm>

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
    unsigned init_ticks = 0, init_end = 0;
    AddressableDevice *ram = nullptr;
    unsigned now = 0, edge = 0, at = 0, reads = 0, first = 0, last = 0;
    Sampler(InterfaceManager *im, EmulatorConfigDevice *cd) : AddressableDevice(im, cd), init(this, im, 1, "init", MODE_R) {
        m_clocked = can_read = true;
        addresable_size = 2;
    }
    void clock(unsigned n) override {
        if (ram && now <= edge && now+n > edge) last = ram->get_value_word(2);
        if (ram && now < edge && now+n >= edge) first = ram->get_value_word(2);
        if (init.value & 1) {
            init_ticks += n;
            init_end = now+n;
        }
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
            released = e.release;
            if (e.role == Timing::R_NONE && !e.width) continue; // no addressed RPLY
            const unsigned p = unsigned((e.strobe/T) & 15);
            const bool ram = e.address < 0160000 && !(rom && e.halt && e.address < 040000);
            const unsigned data = ram ? pk11_dram[p].data : e.address >= 0160000 ? 6 : 0;
            const unsigned poll = ram ? pk11_dram[p].poll : e.address >= 0160000 ? 8 : 0;
            if (e.timeout || e.data != e.strobe + data*T || e.poll != e.strobe + poll*T ||
                e.release != e.poll + (e.write ? 3 : 4)*CLC)
                throw std::runtime_error("RPLY VA=" + std::to_string(e.address)
                    + " p=" + std::to_string(p) + " strobe T=" + std::to_string(e.strobe/T)
                    + " expected T=" + std::to_string(e.strobe/T+data)
                    + " actual T=" + std::to_string(e.data/T));
        }
    }
};

const char sync_options[] = "timing = vm2\nbus_sync = 1\n";

// Straight-line mixes. BR .+2 and SOB R5,0 still exercise discarded
// prefetch, including the last iteration. Batch VM2 checks architectural
// state. Its older inter-instruction timing cannot serve as a bus oracle.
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
        auto &ta = *a.cpu->timing();
        const auto initial = Rig::values(a.cpu,"bus_accesses");
        unsigned reads = 0, writes = 0, sob = 0, index = 0;
        bool after_write = false;
        for (auto item : code) {
            log.events.clear();
            const uint64_t start = ta.m_now;
            // This mix ends data reads with a four-CLC tail and writes
            // with one CLC. Both leave exactly three CLC to the next SYNC.
            const uint64_t first = start + 3*CLC;
            const unsigned dt = a.step(), control = b.step();
            if (item.op == 077500 && ++sob == 2) --item.reads;
            reads += item.reads;
            writes += item.writes;
            try {
                need(log.events.size() == item.reads + item.writes, "cycle count");
                const auto &last = log.events.back();
                uint64_t ready = last.strobe + 4*CLC;
                if (item.writes) ready = last.release + CLC;
                else if (item.op == 0240 || item.op == 0241 || (item.op == 077500 && item.reads == 1))
                    ready += ((item.op == 077500 ? 8 : 4) - (after_write ? 2 : 0))*CLC;
                else if (item.reads == 2 && item.op != 0400 && item.op != 077500)
                    ready = last.release + 4*CLC;
                need(ta.m_start == last.release && ta.m_s0 == ready && ta.m_now == start + dt*CLC &&
                     ta.m_now == std::max(ready,last.release), "queue mismatch");
                need(log.events.front().address == 02004 + 2*index && log.events.front().sync == first, "first A+2");
                need(log.events.front().strobe == log.events.front().sync + CLC, "stream strobe");
                if (item.op == 010011)
                    need(last.strobe == std::max(first + (after_write ? 13 : 15)*CLC,
                         log.events.front().release + 8*CLC), "MOV DOUT anchor");
                if (item.op == 077500 && item.reads == 2)
                    need(last.sync == std::max(first + (after_write ? 14 : 16)*CLC,
                         log.events.front().release + 3*CLC), "SOB target after A+2");
                after_write = item.writes != 0;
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
        need(v.size() == 7 && v[0].role == Timing::R_NONE && !v[0].timeout &&
             v[1].write && v[2].write && !v[1].halt && !v[2].halt &&
             v[1].address == 07776 && v[2].address == 07774 && v[2].value == 02002 &&
             v[3].role == Timing::R_NONE && v[3].timeout &&
             v[3].sync == v[2].release+4*CLC && v[3].strobe == v[3].sync+2*CLC &&
             v[3].release == v[3].sync+123*CLC &&
             v[4].sync == v[3].release+13*CLC && v[4].halt && v[4].address == 0274 &&
             v[5].halt && v[5].address == 0276 && v[6].address == 01446 &&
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
        need(v.size() == 8 && v[0].address == 02002 && v[1].address == 0162000 && v[1].timeout &&
             v[1].release == v[1].strobe + 110*CLC && v[2].role == Timing::R_NONE &&
             v[2].sync == v[1].release+8*CLC && v[2].release == v[2].sync+4*CLC &&
             v[3].sync == v[2].release+9*CLC && v[3].address == 07776 && v[4].address == 07774 &&
             v[5].address == 4 && v[6].address == 6 && v[7].address == 06000 &&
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
        if (dt != 1034 || s.now != previous+1034 || s.init_ticks-init != 104 ||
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

// Replace a prefetched NOP via R1 (late collision) or PC (immediate).
// A PC edit after NOP exercises the same decode with an empty queue.
inline void idle_fetch(const BusReply &dram)
{
    for (unsigned delay : {2u,5u}) for (unsigned op : {000005u,000001u})
    for (unsigned first : {010011u,010017u,000240u}) {
        const bool empty = first == 000240, reset = op == 000005;
        Rig r(std::string(sync_options)+"reply_delay = _"+std::to_string(delay)+"\n",
              Sampler::create, {first,empty ? op : 000240u,000240,000240}, false, true);
        r.mmu->bus_reply = &dram;
        r.pic->set_value(1,0377);
        r.cpu->set_context_value("R0",op);
        r.cpu->set_context_value("R1",02002);
        r.step();
        if (empty) r.cpu->set_context_value("PC",02002);
        auto &s = *static_cast<Sampler*>(r.device("sampler"));
        const unsigned begin = s.now;
        std::string state;
        if (first == 010011) r.state(false,state);
        Trace trace(r);
        const auto &v = trace.events;
        const unsigned dt = r.step();
        const unsigned i = empty ? 1 : first == 010011 ? 2 : 0;
        need(v.size() == i+1 && (i < 2 || v.front().address == 02004) &&
             (!i || (v[i-1].address == 02002 && v[i-1].value == op &&
                     v[i].sync == v[i-1].release+3*CLC)) &&
             v[i].address == 02004 && v[i].role == Timing::R_PREFETCH, "idle opcode fetch");
        trace.verify(begin*CLC,(begin+dt)*CLC,false);
        const unsigned data = i ? unsigned(v[i-1].data/CLC)-begin : 0;
        const unsigned sync = unsigned(v[i].sync/CLC);
        const unsigned expected = reset ? sync+1031-begin :
            std::max(std::max(7+delay,data)+8, unsigned(v[i].release/CLC)-begin);
        need(dt == expected && s.init_ticks == (reset ? 104u : 0u) && !(s.init.value & 1) &&
             (!reset || s.init_end == sync+107), "late RESET/WAIT timing");
        need(s.now == begin+dt && r.c("bus_clocks") == s.now &&
             Rig::field(r.dm->get_device_by_name("display"),"time") == 2*s.now &&
             r.cpu->waiting() == !reset && Rig::field(r.pic,"irr") == unsigned(reset), "idle clocks or IR0");
        trace.events.clear();
        const unsigned next = r.step();
        if (reset)
            need(!v.empty() && v.front().address == 02004 && v.front().sync == (sync+1034)*CLC,
                 "next SYNC after RESET");
        else need(next == 8 && v.empty(), "WAIT issued a fetch");
        if (!state.empty()) {
            r.state(true,state);
            trace.events.clear();
            need(r.step() == dt && v.size() == 3 && v[1].data == (begin+data)*CLC &&
                 v[2].sync == sync*CLC &&
                 r.step() == next && r.c("bus_clocks") == begin+dt+next, "restored idle refetch");
        }
    }
}

// RTT into HALT or software FIS. A+2 can be a destructive read, even though the CPU
// discards the word. Observe the device clocks during each transfer.
inline void traced_halt(const BusReply &dram)
{
    struct Edges : Trace {
        Sampler &s;
        ComputerDevice *display;
        explicit Edges(Rig &r) : Trace(r), s(*static_cast<Sampler*>(r.device("sampler"))),
                                 display(r.dm->get_device_by_name("display")) {}
        void event(const Event &e) override {
            need(e.data == s.now*CLC && e.data == Rig::field(display,"time")*T, "console data edge");
            Trace::event(e);
        }
    };
    BusReply io;
    io.window_ns = 125;
    io.reply_ns = 375;
    for (unsigned ps : {020u,0u}) for (unsigned pc : {0161002u,02002u,0157776u}) {
        Rig r(sync_options, Sampler::create, {000006,000000,000240}, false, true);
        r.mmu->bus_reply = &dram;
        r.pic->bus_reply = &io;
        Rig::put(r.ram,010000,{pc,ps});
        r.step();
        r.pic->set_value(0,014);
        Edges trace(r);
        const auto begin = r.cpu->timing()->m_now;
        r.step();
        const auto &v = trace.events;
        need(v.size() == 4 && !v[0].halt && v[0].address == pc+2 && v[0].role == Timing::R_PREFETCH &&
             v[0].sync >= begin && v[0].timeout == (pc == 0157776) && !r.c("timeouts"),
             "HALT discarded USER prefetch");
        if (v[0].timeout)
            need(v[0].release == v[0].strobe + 112*CLC, "HALT discarded DIN");
        need(v[1].role == Timing::R_NONE && !v[1].width && v[1].strobe == v[0].release+3*CLC &&
             v[1].release == v[1].strobe+3*CLC && v[2].sync == v[1].release+13*CLC &&
             v[2].halt && v[2].address == 0170 && v[3].halt && v[3].address == 0172 &&
             v[3].sync == v[2].release+9*CLC && v[3].release+12*CLC == r.cpu->timing()->m_now,
             "HALT SEL and vector");
        need(r.cpu->get_pc() == 01550 && r.sp() == 010004 && r.c("cpc") == pc+2 &&
             r.c("cpsw") == ps && r.field(r.pic,"poll_reads") == unsigned(pc == 0161002),
             "HALT trace priority, shadows or Poll");
    }

    // cpu11, SEL=0: two unaddressed DINs before the FIS vector.
    for (unsigned ps : {020u,0u}) for (unsigned pc : {02006u,0157776u,02012u}) {
        const bool late = pc == 02012;
        const bool missing = pc == 0157776;
        // MOV R0,(R1) replaces an already fetched NOP in the late case.
        const std::initializer_list<unsigned> replace = {012700,075017,012701,pc,010011,000240,000240};
        const std::initializer_list<unsigned> rtt = {012706,040100,000006,075000,000240};
        Rig r(sync_options, Sampler::create, late ? replace : rtt, false, true);
        r.mmu->bus_reply = &dram;
        Rig::put(r.rom,010,{01550,0600});
        if (!late) {
            Rig::put(r.ram,017776,{075000});
            Rig::put(r.ram,0100,{pc,ps});
        }
        r.until(pc,false);
        if (late) r.cpu->set_context_value("PSW",ps);
        Edges trace(r);
        const auto &bus = *r.cpu->timing();
        const auto begin = bus.m_now;
        const unsigned sp = r.sp(), reads = r.c("bus_accesses");
        r.step();
        const auto &v = trace.events;
        const unsigned i = late ? 2 : 0;
        need(v.size() == i+5 && !v[i].halt && v[i].address == pc+2 &&
             v[i].role == Timing::R_PREFETCH && v[i].timeout == missing &&
             v[i].strobe == v[i].sync+CLC && !r.c("timeouts"), "FIS discarded USER prefetch");
        if (late)
            need(v[0].address == pc+2 && v[1].address == pc && v[1].value == 075017 &&
                 v[i].sync == v[1].release+3*CLC, "FIS refetch");
        else need(v[i].sync == begin+3*CLC, "FIS first SYNC");
        if (missing)
            need(v[i].release == v[i].strobe+112*CLC, "FIS discarded DIN");
        for (unsigned j : {i+1,i+2})
            need(v[j].role == Timing::R_NONE && !v[j].width && !v[j].write &&
                 v[j].strobe == v[j-1].release+(j == i+1 ? 3 : 14)*CLC &&
                 v[j].release == v[j].strobe+(j == i+1 ? 3 : 4)*CLC, "FIS SEL");
        need(v[i+3].halt && v[i+3].address == 010 && v[i+3].sync == v[i+2].release+13*CLC &&
             v[i+4].halt && v[i+4].address == 012 && v[i+4].sync == v[i+3].release+9*CLC &&
             v.back().release+12*CLC == bus.m_now && bus.m_start == bus.m_now && bus.m_s0 == bus.m_now,
             "FIS vector and queues");
        need(r.cpu->get_pc() == 01550 && r.sp() == sp && r.c("cpc") == pc+2 &&
             r.c("cpsw") == ps && r.c("bus_accesses") == reads+i+3-missing, "FIS context or reads");
    }
    Rig disabled(sync_options,nullptr,{075000,000240},false,false,0200);
    Rig::put(disabled.ram,010,{06000,0});
    Trace trap(disabled);
    disabled.step();
    need(!disabled.c("halt_mode") && disabled.sp() == 07774 &&
         disabled.cpu->get_pc() == 06000, "SEL bit 7 must reserve FIS");
    need(trap.events.size() == 7 && !trap.events[1].width, "reserved FIS trap DIN");
    for (const auto &e : trap.events) need(!e.halt, "console entry on reserved FIS");
}

// cpu11: on immediate trace the RTI target never appears on the bus.
// Poll makes even a discarded fetch observable. A missing reply would
// delay the stack frame without incrementing the timeout counter.
inline void traced_rti(const BusReply &dram)
{
    BusReply io;
    io.window_ns = 125;
    io.reply_ns = 375;
    for (unsigned pc : {0161000u,0160000u}) for (unsigned old_ps : {0u,020u}) for (unsigned ps : {020u,0u}) {
        const bool trap = old_ps || ps;
        if (!trap && pc == 0160000) continue;
        Rig r(sync_options, Sampler::create, {012706,040100,000006,000002,000240}, false, true);
        r.mmu->bus_reply = &dram;
        r.pic->bus_reply = &io;
        Rig::put(r.ram,0100,{02006,old_ps,pc,ps});
        Rig::put(r.ram,014,{03000,0});
        r.until(02006,false);
        r.pic->set_value(0,014);
        Trace trace(r);
        const auto begin = r.cpu->timing()->m_now;
        r.step();
        const auto &v = trace.events;
        need(r.field(r.pic,"poll") == unsigned(trap) && r.field(r.pic,"poll_reads") == unsigned(!trap),
             "wrong PIC Poll count at RTI target");
        need(v.size() == (trap ? 9u : 4u) && v[0].role == Timing::R_PREFETCH && v[0].address == 02010 &&
             v[1].address == 040104 && v[2].address == 040106, "RTI prefetch and stack reads");
        if (trap)
            need(v[3].role == Timing::R_NONE && !v[3].width && v[3].strobe == v[2].release + 14*CLC &&
                 v[3].release == v[3].strobe + 4*CLC && v[4].sync == v[2].release + 27*CLC &&
                 v[4].write && v[4].address == 040106 && v[4].value == ps &&
                 v[5].write && v[5].address == 040104 && v[5].value == pc &&
                 v[6].address == 014 && v[7].address == 016 && v[8].address == 03000 &&
                 r.cpu->get_pc() == 03000 && r.sp() == 040104, "immediate trace after RTI");
        else
            need(v[3].role == Timing::R_PREFETCH && v[3].address == pc &&
                 r.cpu->get_pc() == pc && r.sp() == 040110, "ordinary RTI target");
        trace.verify(begin,r.cpu->timing()->m_now,false);
    }
}

// cpu11, USER after RTT. Check the stream before SEL separately from
// the discarded target. Poll detects a read even if its value is ignored.
inline void traced_transfer(const BusReply &dram)
{
    struct Case { unsigned op, second, gap, width, sp, psw; };
    const Case forms[] = {
        {000137,0,      14,4,040100,020}, // JMP @#addr
        {000207,040104,  6,4,040102,020}, // RTS PC
        {012707,02012,   3,3,040100,030}, // MOV #addr,PC
        {012607,040104,  6,4,040102,030}, // MOV (SP)+,PC
        {004737,040102,  4,3,040076,020}, // JSR PC,@#addr
        {000401,0,       3,3,040100,020}, // BR
        {000240,0,       3,3,040100,020}  // NOP, A+2 is not a target
    };
    BusReply io;
    io.window_ns = 125;
    io.reply_ns = 375;
    for (const auto &f : forms) for (unsigned ps : {020u,0u}) for (unsigned addr : {0161000u,0160000u}) {
        if (addr == 0160000 && (!ps || f.op == 000401 || f.op == 000240)) continue;
        Rig r(sync_options, Sampler::create, {012706,040100,000006,f.op,addr}, false, true);
        r.mmu->bus_reply = &dram;
        r.pic->bus_reply = &io;
        Rig::put(r.ram,0100,{02006,ps,addr});
        Rig::put(r.ram,014,{03000,0});
        r.until(02006,false);
        r.pic->set_value(0,014);
        Trace trace(r);
        const auto begin = r.cpu->timing()->m_now;
        r.step();
        const auto &v = trace.events;
        const unsigned i = f.second ? 2 : 1;
        const unsigned target = f.op == 000401 ? 02012 : f.op == 000240 ? 02010 : addr;
        const unsigned poll = !ps && target == 0161000;
        need(r.field(r.pic,"poll") == 1-poll && r.field(r.pic,"poll_reads") == poll,
             "wrong Poll at VM2 transfer target");
        need(v.size() >= i && v[0].address == 02010 && !v[0].write &&
             (!f.second || (v[1].address == f.second && v[1].write == (f.op == 004737))),
             "VM2 transfer lost prefix");
        if (ps) {
            const unsigned pc = f.op == 004737 ? 02012 : target;
            need(v.size() == i+6 && !v[i].width && v[i].role == Timing::R_NONE &&
                 v[i].strobe == v[i-1].release + f.gap*CLC &&
                 v[i].release == v[i].strobe + f.width*CLC && v[i+1].sync == v[i].release + 9*CLC &&
                 v[i+1].write && v[i+1].address == f.sp+2 && v[i+1].value == f.psw &&
                 v[i+2].write && v[i+2].address == f.sp && v[i+2].value == pc &&
                 v[i+3].address == 014 && v[i+4].address == 016 && v[i+5].address == 03000 &&
                 r.cpu->get_pc() == 03000 && r.sp() == f.sp, "VM2 transfer trace frame");
        } else
            need(v.size() == i + (f.op != 000240) && v.back().address == target &&
                 v.back().role == Timing::R_PREFETCH && r.cpu->get_pc() == target,
                 "ordinary VM2 transfer target");
        trace.verify(begin,r.cpu->timing()->m_now,false);
    }

    // Sweep the link push across the one DOUT duration at which the
    // trace frame still sees the link. Use a different link register.
    for (unsigned delay : {0u,2u,4u,6u}) {
        BusReply reply;
        reply.window_ns = 125;
        reply.reply_ns = delay*125;
        Rig r(sync_options, Sampler::create, {012706,040100,000006,004537,04000}, false, true);
        r.mmu->bus_reply = &reply;
        Rig::put(r.ram,0100,{02006,020});
        Rig::put(r.ram,014,{03000,0});
        r.until(02006,false);
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        need(v.size() == 8 && v[1].write && v[1].release-v[1].strobe == (delay+3)*CLC &&
             v[2].strobe == v[1].release + (delay ? 4 : 5)*CLC &&
             v[2].release == v[2].strobe + (delay ? 3 : 4)*CLC &&
             v[4].write && v[4].address == 040076 && v[4].value == (delay == 2 ? 02012 : 04000),
             "JSR trace PC vs link DOUT");
    }
}

// Two consecutive RTTs in USER. Only the PSW restored by the second
// return can cause a trace, and only after the NOP at 002010.
inline void traced_rtt(const BusReply &dram)
{
    for (unsigned old_ps : {020u,0u}) for (unsigned ps : {0u,020u}) {
        Rig r(sync_options, Sampler::create, {012706,040100,000006,000006,000240}, false, true);
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0100,{02006,old_ps,02010,ps});
        Rig::put(r.ram,014,{03000,0});
        r.until(02006,false);
        Trace trace(r);
        const auto begin = r.cpu->timing()->m_now;
        const auto &v = trace.events;
        need(r.step() == 80 && r.cpu->get_pc() == 02010 && r.sp() == 040110 &&
             v.size() == 4 && v[0].address == 02010 && v[1].address == 040104 &&
             v[2].address == 040106 && v[3].address == 02010, "early trace on VM2 RTT");
        r.step();
        need(v.size() == (ps ? 11u : 5u) && v[4].role == Timing::R_PREFETCH &&
             v[4].address == 02012 && v[4].sync == v[3].release + 3*CLC,
             "missing NOP prefetch after VM2 RTT");
        if (ps)
            need(!v[5].width && v[5].role == Timing::R_NONE &&
                 v[6].write && v[6].address == 040106 && v[6].value == ps &&
                 v[7].write && v[7].address == 040104 && v[7].value == 02012 &&
                 v[8].address == 014 && v[9].address == 016 && r.cpu->get_pc() == 03000,
                 "wrong trace frame after VM2 RTT and NOP");
        else
            need(r.cpu->get_pc() == 02012 && r.sp() == 040110, "stale T after VM2 RTT");
        trace.verify(begin,r.cpu->timing()->m_now,false);
    }
}

// cpu11, USER after RTT: a synchronous 004/010 takes priority over T.
inline void traced_exceptions(const BusReply &dram)
{
    for (unsigned ps : {020u,0u}) for (unsigned op : {0100u,04000u,010u,014u,017u,006510u,006610u,0106500u,0106600u}) {
        Rig r(sync_options, Sampler::create, {012706,040100,000006,op,000240}, false, true);
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0100,{02006,ps});
        Rig::put(r.ram,4,{01600,0,01550,0,03000,0});
        r.until(02006,false);
        const unsigned vector = op == 0100 || op == 04000 ? 4 : 010;
        const unsigned target = vector == 4 ? 01600 : 01550;
        Trace trace(r);
        const auto begin = r.cpu->timing()->m_now;
        const unsigned dt = r.step();
        const auto &v = trace.events;
        need(v.size() == 7 && v[0].address == 02010 &&
             v[1].role == Timing::R_NONE && !v[1].width && v[1].sync == v[0].release+3*CLC &&
             v[1].release == v[1].sync+3*CLC && v[2].sync == v[1].release+9*CLC &&
             v[2].write && v[2].address == 040102 && v[2].value == ps &&
             v[3].write && v[3].address == 040100 && v[3].value == 02010 &&
             v[4].address == vector && v[5].address == vector+2 &&
             v[6].role == Timing::R_PREFETCH && v[6].address == target &&
             v[6].sync == v[5].release+15*CLC, "extra trace frame after VM2 exception");
        need(dt == 120 && r.cpu->get_pc() == target && r.sp() == 040100 && !r.c("timeouts"),
             "VM2 exception duration or context under T");
        trace.verify(begin,r.cpu->timing()->m_now,false);
    }
}

// cpu11: WAIT after RTT stays asleep even with T set. EVNT saves T
// in the interrupt frame without an intervening trace through 014.
inline void traced_wait(const BusReply &dram)
{
    for (unsigned delay : {2u,5u}) for (unsigned ps : {020u,0u}) {
        Rig r(std::string(sync_options)+"~irq2 = !stim.value[0]\nreply_delay = _"+std::to_string(delay)+"\n",
              Sampler::create, {012706,040200,000006,000001,000240}, false, true);
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0200,{02006,ps});
        Rig::put(r.ram,014,{03000,0});
        Rig::put(r.ram,0100,{04000,0});
        r.until(02006,false);
        Trace trace(r);
        const auto &v = trace.events;
        const auto begin = r.cpu->timing()->m_now;
        const unsigned dt = r.step();
        need(r.cpu->waiting() && r.cpu->get_pc() == 02010 && r.sp() == 040204,
             "VM2 WAIT left before EVNT");
        auto &s = *static_cast<Sampler*>(r.device("sampler"));
        auto *display = r.dm->get_device_by_name("display");
        need(dt == 8+7+delay && !s.init_ticks && !Rig::field(r.pic,"irr"), "VM2 WAIT duration or INIT");
        const auto idle = v.size();
        for (unsigned i = 0; i < 10; ++i) need(r.step() == 8, "VM2 WAIT idle under T");
        r.stim->set_value(0,1);
        const unsigned to_poll = 4 - dt%4;
        need(r.step() == to_poll && r.cpu->waiting() && v.size() == idle, "VM2 EVNT poll");
        need(s.now == begin/CLC+dt+10*8+to_poll && r.c("bus_clocks") == s.now &&
             Rig::field(display,"time") == 2*s.now, "VM2 WAIT CPU, sampler and beam clocks");
        r.step();
        need(!r.cpu->waiting() && r.cpu->get_pc() == 04000 && r.sp() == 040200 &&
             v.size() == idle+6 && v[idle].role == Timing::R_NONE &&
             v[idle].sync == begin + (dt+10*8+to_poll+6)*CLC &&
             v[idle+1].write && v[idle+1].address == 040202 && v[idle+1].value == ps &&
             v[idle+2].write && v[idle+2].address == 040200 && v[idle+2].value == 02010 &&
             v[idle+3].address == 0100 && v[idle+4].address == 0102 && v[idle+5].address == 04000,
             "VM2 WAIT EVNT frame");
        trace.verify(begin,r.cpu->timing()->m_now,false);
    }
}

// RTT to the IMR, so A+2 is the destructive Poll alias. Read it
// before and after INIT rises, and let an unanswered DIN span both edges.
inline void idle_poll(const BusReply &dram)
{
    for (unsigned ns : {0u,375u}) for (unsigned ps : {0u,020u})
    for (unsigned op : {1u,5u}) for (unsigned pc : {0161002u,0157776u}) {
        const bool reset = op == 5, port = pc == 0161002;
        BusReply io;
        io.window_ns = 125;
        io.reply_ns = ns;
        Rig r(sync_options, Sampler::create, {012706,040100,000006}, false, true);
        r.mmu->bus_reply = &dram;
        r.pic->bus_reply = &io;
        Rig::put(r.ram,0100,{pc,ps});
        Rig::put(r.ram,014,{03000,0});
        Rig::put(r.ram,017776,{op});
        r.pic->set_value(1,op);
        r.until(pc,false);
        r.pic->set_value(0,014);
        auto &s = *static_cast<Sampler*>(r.device("sampler"));
        const unsigned begin = s.now;
        Trace trace(r);
        const auto &v = trace.events;
        r.step();
        need(v.size() == (reset && ps ? 7u : 1u) && v[0].role == Timing::R_PREFETCH &&
             v[0].address == pc+2 && v[0].sync == (begin+3)*CLC && v[0].strobe == (begin+4)*CLC &&
             v[0].timeout == !port && !r.c("timeouts"), "WAIT/RESET discarded DIN");
        need(v[0].data == v[0].strobe+(port ? ns/125 : 112)*CLC &&
             r.field(r.pic,"poll_reads") == unsigned(port) && r.field(r.pic,"poll") == unsigned(!port),
             "WAIT/RESET Poll alias or timeout");
        need(s.init_ticks == (reset ? 104u : 0u) && (!reset || s.init_end == begin+110) &&
             !(s.init.value & 1) && Rig::field(r.pic,"irr") == unsigned(reset) &&
             s.now*CLC >= v.back().release && s.now == r.c("bus_clocks"), "INIT during DIN");
    }
}

inline void traced_reset(const BusReply &dram)
{
    for (unsigned delay : {2u, 5u}) {
        Rig r(std::string(sync_options)+"reply_delay = _"+std::to_string(delay)+"\n",
              Sampler::create, {000006,000005,000240}, false, true);
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,010000,{02002,020});
        Rig::put(r.ram,014,{03000,0});
        Rig::put(r.ram,03000,{000240});
        // HALT 170: Poll, EOI, RESET, Poll.
        Rig::put(r.rom,01550,{012737,014,0161000,013703,0161000,012737,040,0161000,
                             000005,012737,014,0161000,013704,0161000,000777});
        auto &s = *static_cast<Sampler*>(r.device("sampler"));
        auto *display = r.dm->get_device_by_name("display");
        r.step();
        const unsigned begin = s.now;
        Trace trace(r);
        const unsigned dt = r.step();
        need(s.init_ticks == 104 && s.init_end == begin+110 && !(s.init.value & 1), "trace INIT pulse");
        const auto &v = trace.events;
        need(v.size() == 6 && v[0].address == 02004 && v[0].role == Timing::R_PREFETCH &&
             !v[1].width && v[1].role == Timing::R_NONE &&
             v[2].write && v[2].address == 010002 && v[3].write && v[3].address == 010000 &&
             v[4].address == 014 && v[5].address == 016 && (r.c("bus_poll") & 8),
             "trace frame: IR0 replaces target DIN");
        need(v[1].strobe == (begin+1036)*CLC && v[1].release == (begin+1040)*CLC &&
             v[2].sync == (begin+1049)*CLC, "trace entry time");
        trace.verify(begin*CLC, (begin+dt)*CLC, false);
        need(s.now == begin+dt && r.c("bus_clocks") == s.now && Rig::field(display,"time") == 2*s.now,
             "trace CPU, sampler and beam clocks");
        need(!r.cpu->waiting() && r.cpu->get_pc() == 03000 && r.sp() == 010000 &&
             r.ram->get_value_word(010000) == 02004 && r.ram->get_value_word(010002) == 020,
             "trace saved PC/PSW");
        need(Rig::field(r.pic,"irr") == 1, "trace IR0");
        r.until(01550,true);
        for (unsigned i = 0; i < 3; ++i) r.step();
        need(Rig::field(r.pic,"poll_reads") == 1 && !Rig::field(r.pic,"irr") &&
             !Rig::field(r.pic,"isr"), "first Poll and EOI");
        for (unsigned i = 0; i < 3; ++i) r.step();
        need(s.init_ticks == 2*104 && !(s.init.value & 1) &&
             Rig::field(r.pic,"poll_reads") == 2 && Rig::field(r.pic,"isr") == 1 &&
             s.now == r.c("bus_clocks") && Rig::field(display,"time") == 2*s.now,
             "second RESET after trace and EOI");
    }

    // A second stack fault ends the trace via HALT 174 without a template.
    // Its fallback must not count the retired RESET again.
    Rig r(sync_options, Sampler::create, {000006,000005});
    Rig::put(r.ram,010000,{02002,020});
    Rig::put(r.rom,0174,{01446,0601});
    r.step();
    r.cpu->set_context_value("SP",0160006);
    Trace trace(r);
    auto &s = *static_cast<Sampler*>(r.device("sampler"));
    r.step();
    need(r.cpu->get_pc() == 01446 && r.c("timeouts") == 2 && s.init_ticks == 104 &&
         !(s.init.value & 1) && s.now == r.c("bus_clocks") && !trace.events.empty() &&
         trace.events.back().release+12*CLC == s.now*CLC, "trace double fault clock");
}

// Assert IR4 on the clock call crossing the selected CLC (default T244).
struct IR4Pulse : Sampler {
    using Sampler::Sampler;
    AddressableDevice *stim = nullptr;
    unsigned trigger = 122;
    void clock(unsigned n) override {
        if (stim && now < trigger && now+n >= trigger) stim->set_value(0,020);
        Sampler::clock(n);
    }
    static ComputerDevice *create(InterfaceManager *im, EmulatorConfigDevice *cd) { return new IR4Pulse(im,cd); }
};

// Independent cpu11 edges, in CLC relative to opcode DIN release.
inline void pc_queue(const BusReply &dram)
{
    for (unsigned op : {011702u,0111703u,05717u}) {
        Rig r(sync_options, nullptr, {012700,040300,012701,040500,05202,0240,0240,op,010011,0240},true);
        r.mmu->bus_reply = &dram;
        r.until(02016,true);
        const auto a = r.cpu->timing()->m_start;
        Trace trace(r);
        r.step(); r.step();
        const auto &v = trace.events;
        need(v.size() == 5 && v[4].address == 040500 && v[4].write &&
             v[4].sync == a+43*CLC && v[4].strobe == a+50*CLC &&
             v[4].data == a+58*CLC && v[4].release == a+61*CLC, "ROM reread DOUT");
    }
    for (bool slow : {false,true}) {
        Rig r(sync_options, IR4Pulse::create, {012700,slow ? 040300u : 0161000u,012701,040500,012706,040100,6});
        Rig::put(r.ram,0100,{02016,0});
        if (slow) Rig::put(r.ram,02016,{011702,0240,010011,010110,0240});
        else Rig::put(r.ram,02016,{011702,072001,0111001,0240});
        r.mmu->bus_reply = &dram;
        r.until(02016,false);
        BusReply io; io.window_ns = 125; io.reply_ns = slow ? 625 : 375;
        if (slow) r.mmu->bus_reply = &io;
        else r.pic->bus_reply = &io;
        auto &s = *static_cast<IR4Pulse*>(r.device("sampler"));
        const auto a = s.now;
        if (!slow) {
            s.trigger = a+88;
            s.stim = r.stim;
            r.pic->set_value(0,014);
        }
        r.step();
        if (slow) r.step();
        const unsigned buffered = r.c("fetch_buffered");
        std::string state;
        r.state(false,state);
        r.state(true,state);
        need(r.c("fetch_buffered") == buffered, "second VM2 word lost on restore");
        Trace trace(r);
        r.step(); r.step();
        const auto &v = trace.events;
        if (slow)
            need(v.size() == 3 && v[1].sync == (a+77)*CLC && v[1].address == 02026 &&
                 v[2].write && v[2].address == 040300 && v[2].value == 040500, "late BREG reload");
        else
            need(v.size() == 3 && v[1].sync == (a+73)*CLC && v[1].address == 02024 &&
                 v[2].address == 0161000 && v[2].data == (a+87)*CLC && !v[2].value &&
                 r.field(r.pic,"poll_reads") == 1 && r.field(r.pic,"irr") == 020, "ASH after PC source");
    }
}

inline void sampled_requests(const BusReply &dram)
{
    struct Pulse : IR4Pulse {
        using IR4Pulse::IR4Pulse;
        AddressableDevice *ppi = nullptr;
        void clock(unsigned n) override {
            if (ppi && now < trigger && now+n >= trigger) ppi->set_value(2,004);
            IR4Pulse::clock(n);
        }
        static ComputerDevice *create(InterfaceManager *im, EmulatorConfigDevice *cd) { return new Pulse(im,cd); }
    };
    // Mask INIT -> IR0 to match cpu11. The final priority test of RESET
    // either replaces the refill or lets exactly one NOP through.
    for (unsigned d : {1050u,1051u}) {
        Rig r(sync_options,Pulse::create,{012700,040300,012701,040500,012706,040200,6});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0200,{02016,0});
        Rig::put(r.ram,02016,{010011,5,0240,0240});
        r.pic->set_value(1,1);
        r.until(02016,false);
        auto &s = *static_cast<Pulse*>(r.device("sampler"));
        const unsigned a = s.now;
        s.trigger = a+d;
        s.ppi = r.ppi;
        Trace t(r);
        r.until(01446,true);
        const auto &v = t.events;
        const bool early = d == 1050;
        need(v.size() == (early ? 10u : 12u) && v[3].sync == (a+(early ? 1056 : 1057))*CLC &&
             (v[3].role == Timing::R_NONE) == early &&
             v[v.size()-3].sync == (a+(early ? 1235 : 1267))*CLC &&
             r.ram->get_value_word(0200) == (early ? 02022 : 02024), "RESET refill poll");
    }
    // cpu11, USER after RTT. Last accepted edge and the next CLC.
    // A+2 can already be on the bus, but an indexed destination or
    // taken branch can still lose its terminal fetch to SEL.
    const struct { unsigned op, edge, sel, late_sel; } edges[] = {
        {010002,4,19,51}, {005002,4,19,51}, {005011,10,35,67}, {010011,12,35,67},
        {011011,40,59,91}, {012711,30,51,67}, {062711,30,67,83}, {0112711,46,83,99},
        {010061,20,35,83}, {005261,20,51,99}, {000401,4,19,67}
    };
    for (const auto &c : edges) for (bool halt : {false,true}) for (bool late : {false,true}) {
        Rig r(sync_options,Pulse::create,{012700,040300,012701,040500,012706,040200,6});
        r.mmu->bus_reply = &dram;
        const bool indexed = c.op == 010061 || c.op == 005261;
        const bool target = indexed || c.op == 000401;
        const bool literal = (c.op & 07700) == 02700;
        Rig::put(r.ram,0200,{02016,0});
        Rig::put(r.ram,02016,{c.op,target || literal ? 0240u : 010011u,target ? 010010u : 0240u,0240});
        Rig::put(r.ram,0300,{040730});
        Rig::put(r.ram,0500,{040750});
        r.until(02016,false);
        auto &s = *static_cast<Pulse*>(r.device("sampler"));
        const unsigned a = s.now;
        s.trigger = a+c.edge+late;
        if (halt) s.stim = r.stim;
        else s.ppi = r.ppi;
        Trace trace(r);
        r.step();
        need(r.c("bus_poll") == (16u | (late ? 0u : halt ? 8u : 4u)), "VM2 priority edge");
        std::string saved;
        r.state(false,saved);
        r.state(true,saved);
        r.until(halt ? 01550 : 01446,true);
        const unsigned pc = (target || literal ? 02022 : 02020) + 2*late;
        const unsigned sel = late ? c.late_sel : c.sel;
        const auto &v = trace.events;
        const unsigned suffix = halt ? 3 : 7;
        need(v.size() >= suffix && v[v.size()-suffix].role == Timing::R_NONE &&
             v[v.size()-suffix].sync == (a+sel)*CLC &&
             v[v.size()-(halt ? 2 : 3)].sync == (a+sel+(halt ? 16 : 184))*CLC &&
             r.c("cpc") == pc && (halt || r.ram->get_value_word(0200) == pc), "VM2 SEL and frame");
        if (target)
            need(r.ram->get_value_word(0300) == (late ? 040300u : 040730u), "VM2 target DOUT");
        if (c.op == 005011 || c.op == 011011 || c.op == 010002)
            need(r.ram->get_value_word(0500) == (late ? 040300u : c.op == 005011 ? 0u :
                 c.op == 011011 ? 040730u : 040750u), "VM2 sequential DOUT");
    }
    {
        // The indexed SYNC itself raises EF one CLC after the poll.
        Rig r(sync_options,Sampler::create,{012700,040300,012701,0177320,012706,040200,6});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0200,{02016,0});
        Rig::put(r.ram,02016,{010061,0240,010010,0240});
        Rig::put(r.ram,0300,{040730});
        r.until(02016,false);
        Trace trace(r);
        r.until(01550,true);
        const auto &v = trace.events;
        need(v.size() == 8 && v[1].sync == 552*T && r.values(r.mmu,"hr")[0] == 0177560 &&
             v[3].address == 02024 && v[3].sync == 612*T && v[4].write && v[4].data == 662*T &&
             r.ram->get_value_word(0300) == 040300 && v[6].sync == 708*T && r.c("cpc") == 02024,
             "VM2 indexed EF before HALT");
    }
    const struct { unsigned op, next, edge, pc, vector; } cases[] = {
        {0240,010011,8,02020,203}, {0240,010011,9,02022,235},
        {0240,010011,30,02024,251}, {1,0240,12,02020,203}, {1,0240,13,02020,203},
        {010011,5,5,02020,219}
    };
    for (const auto &c : cases) for (bool halt : {false,true}) {
        Rig r(sync_options, Pulse::create, {012700,040300,012701,040500,012706,040200,6});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0200,{02016,0});
        Rig::put(r.ram,02016,{c.op,c.next,0240,0240});
        Rig::put(r.ram,0500,{040750});
        r.until(02016,false);
        auto &s = *static_cast<Pulse*>(r.device("sampler"));
        const unsigned a = s.now;
        s.trigger = a+c.edge;
        if (halt) s.stim = r.stim;
        else s.ppi = r.ppi;
        s.init_ticks = 0;
        Trace t(r);
        r.step();
        std::string state;
        r.state(false,state);
        r.state(true,state);
        r.until(halt ? 01550 : 01446,true);
        const auto &v = t.events;
        const bool wrote = c.op == 010011 || (c.op == 0240 && c.edge > 8);
        need(!s.init_ticks && r.c("cpc") == c.pc && r.ram->get_value_word(0500) == (wrote ? 040300u : 040750u),
             "sampled request PC, write or INIT");
        if (halt) {
            const unsigned at = c.op == 1 && c.edge == 13 ? 39 :
                c.op == 010011 ? 51 : c.pc == 02020 ? 35 : c.pc == 02022 ? 67 : 83;
            need(v.size() >= 4 && v[v.size()-2].sync == (a+at)*CLC &&
                 v.back().sync == (a+at+14)*CLC, "HALT vector timing");
        } else {
            need(v.size() >= 7 && r.ram->get_value_word(0200) == c.pc &&
                 v[v.size()-3].sync == (a+c.vector)*CLC && v.back().sync == (a+c.vector+34)*CLC,
                 "VIRQ frame and vector");
            if (c.op == 1) need(v[2].sync == (a+(c.edge == 12 ? 31 : 35))*CLC, "WAIT poll");
        }
    }
}

// cpu11, USER after RTT. The first two DINs see RESET. Vary the
// third word and its RPLY, keeping the D35 delay on A+2.
// cpu11, DRAM, USER after RTT. Check the first cycle that can be
// replaced, including the new priority test after an intervening vector.
inline void priority_windows(const BusReply &dram)
{
    struct Pins : Sampler {
        using Sampler::Sampler;
        Rig *rig = nullptr;
        unsigned on = 0, off = 0;
        bool evnt = false;
        void clock(unsigned n) override {
            if (!rig) { Sampler::clock(n); return; }
            while (n--) {
                Sampler::clock(1);
                if (now != on && now != off) continue;
                if (evnt) rig->stim->set_value(0,now == on);
                else rig->ppi->set_value(2,now == on ? 004 : 014);
            }
        }
        static ComputerDevice *create(InterfaceManager *im, EmulatorConfigDevice *cd) { return new Pins(im,cd); }
    };
    // opcode, A+2, VIRQ assertion, time of SEL, stacked PC
    const struct { unsigned op, next, edge, sel, pc; } cases[] = {
        {010037,040500,20,35,02022}, {010037,040500,21,83,02024},
        {000111,010010,20,26,040500}, {000111,010010,21,75,040502},
        {0106427,0,40,46,02022}, {0106427,0,41,91,02024},
        {005761,0240,1,38,02022}, {000003,010010,104,110,06000},
        {000002,0240,64,70,06000}, {000006,0240,64,70,06000},
        {077101,0240,12,19,02016}, {077101,0240,13,51,02016},
        {011002,077101,13,54,02020}, // SOB poll at release, after RPLY
        {010011,0136011,78,102,02024}, {010011,0136011,79,134,02026},
        {010011,010002,26,51,02022}, {010011,010002,27,83,02024},
        {010011,010010,12,35,02020}, {010011,010010,13,60,02022}
    };
    for (const auto &c : cases) {
        const bool collision = c.op == 010011 && c.next == 010010;
        const bool indexed = c.next == 0136011;
        Rig r(sync_options,Pins::create,{012700,collision ? 0240u : 040300u,
                                         012701,collision ? 02020u : indexed ? 040501u : 040500u,012706,040200,6});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0200,{02016,c.op == 0106427 ? 0200u : 0u});
        Rig::put(r.ram,0204,{06000,0});
        Rig::put(r.ram,02016,{c.op,c.next,010010,0240,000777});
        if (indexed) Rig::put(r.ram,02022,{0240,011002,0240,000777});
        Rig::put(r.ram,0500,{010010,0240});
        Rig::put(r.ram,014,{06000,0});
        r.until(02016,false);
        auto &s = *static_cast<Pins*>(r.device("sampler"));
        const unsigned a = s.now;
        s.rig = &r;
        s.on = a+c.edge;
        Trace trace(r);
        r.step();
        if (c.next == 010002) {
            std::string saved;
            r.state(false,saved);
            r.state(true,saved);
            need(r.c("fetch_poll") == (c.edge == 26 ? 20u : 16u), "DOUT priority latch");
        }
        r.until(01446,true);
        const auto &v = trace.events;
        need(v.size() >= 7 && !v[v.size()-7].width && v[v.size()-7].sync == (a+c.sel)*CLC &&
             r.c("cpc") == c.pc && r.ram->get_value_word(r.sp() & 017777) == c.pc,
             "operand, vector or refetch priority");
    }
    // MARK takes its stack word even when VIRQ replaces the target
    // fetch. An armed PIC Poll makes a spurious read irreversible.
    for (unsigned edge : {44u,45u,52u,53u}) {
        Rig r(sync_options,Pins::create,{012700,040300,012701,040500,012706,040200,6});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0200,{02016,0});
        Rig::put(r.ram,02016,{012705,0161000,006400,010010,010011,000777});
        r.until(02016,false);
        r.pic->set_value(1,1);
        r.pic->set_value(0,014);
        auto &s = *static_cast<Pins*>(r.device("sampler"));
        s.rig = &r;
        s.on = s.now + edge;
        const auto a = r.cpu->timing()->m_now;
        Trace trace(r);
        r.step();
        r.step();
        const auto &v = trace.events;
        need(v.size() == (edge <= 52 ? 4u : 5u) && v[3].address == 02024 &&
             v[3].release == a+64*CLC && r.field(r.pic,"poll_reads") == unsigned(edge > 52),
             "MARK stack read and target Poll");
        if (edge <= 52) {
            r.until(01446,true);
            need(!v[4].width && v[4].sync == a+70*CLC && r.c("cpc") == 0161000 &&
                 !r.field(r.pic,"poll_reads"), "MARK priority before target");
        }
    }
    // VIRQ is retained once sampled. EVNT must first cross an f1 edge.
    for (bool evnt : {false,true}) for (bool accepted : {false,true}) {
        Rig r(std::string(sync_options)+"~irq2 = !stim.value[0]\n",Pins::create,
              {012700,040300,012701,040500,012706,040200,6});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0200,{02016,0});
        Rig::put(r.ram,02016,{0240,010010,010011});
        Rig::put(r.ram,0100,{06000,0});
        r.until(02016,false);
        auto &s = *static_cast<Pins*>(r.device("sampler"));
        s.rig = &r;
        s.evnt = evnt;
        s.on = s.now+1;
        s.off = s.now+(evnt ? 2 : 8)+accepted;
        Trace trace(r);
        r.step();
        r.step();
        const auto &v = trace.events;
        need(v.size() >= 2 && (!v[1].width) == accepted && v[1].sync == (s.on+18)*CLC,
             "released VIRQ or short EVNT");
        if (evnt && accepted)
            need(r.cpu->get_pc() == 06000 && r.c("cpc") == 06002 && !r.c("cpsw"), "USER shadows");
    }
    // INIT clears the old EVNT latch. A level still present at
    // the first f1 after release is a new request.
    for (unsigned off : {4u,112u,113u}) {
        Rig r(std::string(sync_options)+"~irq2 = !stim.value[0]\n",Pins::create,
              {012700,040300,012701,040500,012706,040200,6});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0200,{02016,0});
        Rig::put(r.ram,02016,{5,0240,000777});
        r.pic->set_value(1,1);
        r.until(02016,false);
        auto &s = *static_cast<Pins*>(r.device("sampler"));
        s.rig = &r;
        s.evnt = true;
        s.on = s.now+1;
        s.off = s.now+off;
        r.step();
        need((r.c("bus_poll") & 1) == unsigned(off == 113), "EVNT across INIT");
    }
    for (unsigned op : {010u,014u}) {
        Rig r(sync_options,nullptr,{012700,02400,032,012700,0,034,op,0240},true);
        r.mmu->bus_reply = &dram;
        r.until(02014,true);
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        need(v.size() == 2 && v[0].halt && !v[1].halt && v[1].address == 02400 &&
             v[1].sync == v[0].release+(op == 010 ? 15 : 11)*CLC, "START or STEP refill");
    }
    for (unsigned mask : {0u,1u,0200u}) {
        Rig r(sync_options,nullptr,{012702,mask,030,0240,000777},true);
        r.until(02004,true);
        Trace trace(r);
        r.step(); r.step();
        const auto &v = trace.events;
        const unsigned gap = mask == 0 ? 3071 : mask == 1 ? 183 : 15;
        need(v.size() == 2 && v[1].sync == v[0].release+gap*CLC, "NORM final test");
    }
    for (bool halt : {false,true}) {
        // HALT during JSR PC must resume at the callee so that RTS
        // consumes the saved link. A slow JSR followed by software HALT
        // instead exercises the inhibited PC1 -> CPC transfer.
        Rig r(sync_options,IR4Pulse::create,{012700,040300,012701,040500,012706,040200,6});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0200,{02016,0});
        Rig::put(r.ram,02016,{halt ? 004737u : 004746u,040500});
        Rig::put(r.ram,0500,{0207});
        r.until(02016,false);
        auto &s = *static_cast<IR4Pulse*>(r.device("sampler"));
        if (halt) { s.stim = r.stim; s.trigger = s.now+36; }
        r.step();
        std::string saved;
        r.state(false,saved);
        r.state(true,saved);
        need(r.c("fetch_hold_cpc") == unsigned(!halt), "JSR target CPC inhibit");
        r.until(01550,true);
        need(r.c("cpc") == (halt ? 040500u : 040202u) &&
             (!halt || r.ram->get_value_word(0202) == 02022), "JSR interrupted return address");
    }
    {
        Rig r(sync_options,Sampler::create,{012700,040300,012701,040500,012706,040200,6});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0200,{02016,0});
        Rig::put(r.ram,02016,{014701,0240,010010,000777});
        r.until(02016,false);
        Trace trace(r);
        const auto a = r.cpu->timing()->m_now;
        for (int i = 0; i < 4; ++i) r.step();
        const auto &v = trace.events;
        need(v.size() >= 7 && v[4].address == 02022 && v[4].sync == a+67*CLC &&
             v[6].write && v[6].strobe == a+104*CLC, "slow -(PC) restarted the wrong word");
    }
}

inline void write_completion(const BusReply &dram)
{
    for (unsigned op : {005011u,006711u}) for (bool missing : {false,true}) {
        Rig r(sync_options,Sampler::create,{012700,0,012701,missing ? 0160000u : 040500u,012706,040200,6});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0200,{02016,0});
        Rig::put(r.ram,02016,{op,0240});
        Rig::put(r.ram,0500,{012345});
        r.until(02016,false);
        const auto a = r.cpu->timing()->m_now;
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        if (missing)
            need(v.size() == 8 && v[1].write && v[1].timeout && v[1].release == a+133*CLC &&
                 v[3].write && v[3].address == 040202 && v[3].strobe == a+160*CLC &&
                 !v[3].value && r.ram->get_value_word(0200) == 02020 &&
                 r.cpu->get_pc() == 06000, "CLR/SXT 004 frame after missing DOUT");
        else
            need(!r.ram->get_value_word(0500) && r.c("psw") == 4, "CLR/SXT completed DOUT");
    }
    // Guest BSR 6 asserts VIRQ. The 274 handler releases PC3 and uses
    // STEP to enter RTI in USER. INC R2 counts calls through RTS Rn.
    for (unsigned reg : {5u,7u}) for (bool irq : {false,true}) {
        BusReply io;
        io.window_ns = 125;
        io.reply_ns = 375;
        Rig r(sync_options,Sampler::create,{012700,4,012701,040500,012706,040200,6});
        r.mmu->bus_reply = &dram;
        r.ppi->bus_reply = &io;
        Rig::put(r.ram,0200,{02016,0});
        Rig::put(r.ram,02016,{012737,irq ? 6u : 7u,0161036,004037u | (reg<<6),040500,1,0240});
        Rig::put(r.ram,0500,{005202,0200u | reg});
        Rig::put(r.rom,01446,{012737,7,0161036,012700,06000,032,012700,0200,034,016});
        Rig::put(r.ram,06000,{2});
        r.until(02016,false);
        const auto a = r.cpu->timing()->m_now;
        Trace trace(r);
        for (unsigned i = 0; i < 24 && !r.cpu->waiting(); ++i) r.step();
        const auto &v = trace.events;
        need(v.size() > 8 && v[5].write && v[5].address == 040202 &&
             v[5].strobe == a+98*CLC && v[5].release == a+103*CLC &&
             (!irq || (v[8].write && v[8].address == 040176 && v[8].value == 040500 &&
                       v[8].strobe == a+144*CLC)), "JSR link and VIRQ frame PC");
        unsigned calls = 0;
        for (const auto &vreg : r.cpu->get_register_values())
            if (vreg.name == "R2") calls = vreg.value;
        need(calls == 1 && r.sp() == 040204 && r.cpu->waiting() && r.cpu->get_pc() == 02032 &&
             r.c("iako_count") == unsigned(irq), "JSR return after RTI and RTS");
    }
}

inline void reset_after_pc_source(const BusReply &dram)
{
    struct Reread : Trace {
        Rig &rig;
        BusReply reply;
        const BusReply *io;
        unsigned word;
        Reread(Rig &r, const BusReply *d35, unsigned delay, unsigned w)
            : Trace(r), rig(r), io(d35), word(w) {
            reply.window_ns = 125;
            reply.reply_ns = 125*delay;
        }
        void event(const Event &e) override {
            Trace::event(e);
            if (events.size() == 2) {
                rig.mmu->bus_reply = &reply;
                Rig::put(rig.ram,02020,{word});
            } else if (events.size() == 3) rig.mmu->bus_reply = io;
        }
    };
    BusReply io;
    io.window_ns = 125;
    io.reply_ns = 375;
    // CLC from release of 002016. A zero fall denotes a discarded RESET.
    const struct { unsigned op, word, delay, rise, fall; } cases[] = {
        {011701,5,3,42,148}, {005717,5,3,46,150}, {011701,5,0,42,146},
        {011701,0240,0,0,0}, {011701,0240,1,42,148}, {011701,0240,3,42,148},
        {011701,0240,5,42,138}, {011701,0240,9,42,138}
    };
    for (const auto &c : cases) {
        Rig r(sync_options, IR4Pulse::create,
              {012700,0161000,012701,040500,012706,040100,6,c.op,5,0111001,0240},false,true);
        r.mmu->bus_reply = &dram;
        r.pic->bus_reply = &io;
        Rig::put(r.ram,0100,{02016,0});
        r.pic->set_value(1,1);
        r.until(02016,false);
        r.mmu->bus_reply = &io;
        auto &s = *static_cast<IR4Pulse*>(r.device("sampler"));
        const unsigned a = s.now;
        s.trigger = a+c.fall+956; // one CLC after the expected Poll
        s.stim = r.stim;
        r.pic->set_value(0,014);
        Reread trace(r,&io,c.delay,c.word);
        const auto &v = trace.events;
        r.step();
        need(v.size() == 3 && v[0].value == 5 && v[1].value == 5 && v[2].value == c.word &&
             v[2].strobe == (a+32)*CLC && v[2].data == (a+32+c.delay)*CLC, "PC source DINs");
        std::string state;
        r.state(false,state);
        const unsigned now = s.now, ticks = s.init_ticks;
        for (bool replay : {false,true}) {
            if (replay) {
                r.state(true,state);
                s.now = now;
                s.init_ticks = ticks;
            }
            need(r.c("fetch_init_delay") == (c.fall == 148 ? a+c.rise-now : 0),
                 "pending INIT after PC source");
            const auto start = v.size();
            r.step();
            if (!c.fall) {
                need(!s.init_ticks && !r.field(r.pic,"irr"), "fast reread discarded RESET");
                continue;
            }
            need(s.init_end == a+c.fall && s.init_ticks == c.fall-c.rise && !(s.init.value & 1),
                 "INIT after delayed PC source reread");
            r.step();
            need(v.size() == start+4 && v[start].sync == (now+3)*CLC &&
                 v[start+1].sync == (a+c.fall+927)*CLC &&
                 v.back().address == 0161000 && v.back().data == (s.trigger-1)*CLC &&
                 !v.back().value && r.field(r.pic,"poll_reads") == 1 &&
                 r.field(r.pic,"irr") == 021 && !r.field(r.pic,"isr"), "PC source RESET Poll");
        }
    }
}

// cpu11, SEL=0, USER after RTT. The RESET microprogram can start
// while the preceding DOUT is still waiting for the RAM reply.
inline void reset_after_write(const BusReply &dram)
{
    BusReply io;
    io.window_ns = 125;
    io.reply_ns = 375;
    for (unsigned op : {010011u,005211u,0110011u}) {
        const bool rmw = op != 010011;
        const unsigned rise = rmw ? 594 : 566, poll = rmw ? 2716 : 2684;
        for (bool armed : {false,true}) for (unsigned edge : {poll, poll+16}) {
            Rig r(sync_options, IR4Pulse::create,
                  {012700,0161000,012701,040500,012706,040100,6,op,5,0111001,0240,0240},false,true);
            r.mmu->bus_reply = &dram;
            r.pic->bus_reply = &io;
            Rig::put(r.ram,0100,{02016,0});
            Rig::put(r.ram,0500,{040750});
            r.pic->set_value(1,1);
            r.until(02016,false);
            auto &s = *static_cast<IR4Pulse*>(r.device("sampler"));
            s.trigger = edge/2;
            s.stim = r.stim;
            if (armed) r.pic->set_value(0,014);
            Trace trace(r);
            r.step();
            need((s.init.value & 1) && 2*(s.now-s.init_ticks) == rise, "INIT during final DOUT");
            std::string state;
            r.state(false,state);
            const unsigned now = s.now, ticks = s.init_ticks;
            for (bool replay : {false,true}) {
                if (replay) {
                    r.state(true,state);
                    s.now = now;
                    s.init_ticks = ticks;
                }
                trace.events.clear();
                r.step();
                r.step();
                trace.verify(now*CLC,r.cpu->timing()->m_now,false);
                if (s.now < s.trigger) s.clock(s.trigger-s.now);
                const auto &v = trace.events;
                const unsigned data = armed ? 0 : (edge == poll ? 021 : 1);
                need(!(s.init.value & 1) && s.init_ticks == 102 && 2*s.init_end == rise+204 &&
                     v.size() == 4 && v[0].address == 02022 && v[0].sync == (rmw ? 612 : 580)*T &&
                     v[1].address == 02022 && v[1].sync == (rmw ? 2652 : 2624)*T &&
                     v[3].address == 0161000 && v[3].data == poll*T && v[3].value == data &&
                     r.field(r.pic,"poll_reads") == unsigned(armed) && r.field(r.pic,"irr") == 021 &&
                     r.field(r.pic,"isr") == 0, "RESET refill or Poll after DOUT");
            }
        }
    }
    // The same prefetched word loses to a collision, trace or pending EVNT.
    for (unsigned mode : {0u,1u,2u}) {
        Rig r(std::string(sync_options)+"~irq2 = !stim.value[0]\n",Sampler::create,{010011,5,0240});
        r.mmu->bus_reply = &dram;
        r.cpu->set_context_value("R0",0240);
        r.cpu->set_context_value("R1",mode ? 040500 : 02002);
        Rig::put(r.ram,014,{03000,0});
        Rig::put(r.ram,0100,{04000,0});
        if (mode == 1) r.cpu->set_context_value("PSW",020);
        if (mode == 2) r.stim->set_value(0,1);
        r.step();
        if (mode != 1) r.step();
        auto &s = *static_cast<Sampler*>(r.device("sampler"));
        need(!s.init_ticks && !(s.init.value & 1) && r.cpu->get_pc() == (mode == 2 ? 04000u : mode ? 03000u : 02004u),
             "discarded RESET raised INIT");
    }
    // With no RPLY the pulse completes before the timeout. The 004
    // frame still points to RESET. No A+2 or second INIT intervenes.
    Rig r(sync_options,Sampler::create,{012700,040300,012701,0160000,012706,040100,6,010011,5,0240});
    r.mmu->bus_reply = &dram;
    Rig::put(r.ram,0100,{02016,0});
    r.pic->set_value(1,1);
    r.until(02016,false);
    Trace trace(r);
    const auto a = r.cpu->timing()->m_now;
    r.step();
    const auto &v = trace.events;
    auto &s = *static_cast<Sampler*>(r.device("sampler"));
    need(s.init_ticks == 102 && s.init_end*CLC == a+130*CLC && v.size() == 8 &&
         v[1].timeout && v[1].strobe == a+24*CLC && v[1].release == a+1157*CLC &&
         !v[2].width && v[2].data == a+1166*CLC && v[3].sync == a+1179*CLC &&
         v[4].value == 02020 && v[5].address == 4 && v[5].sync == a+1211*CLC &&
         r.cpu->get_pc() == 06000 && s.now*CLC == r.cpu->timing()->m_now, "RESET during unanswered DOUT");
}

// cpu11 pairs, relative to the RTT target release (USER) or the release
// of 002010 (HALT). IRR probes the instant of DIN, including
// a coincident edge. Poll instead returns the decision at the earlier WR.
inline void instruction_pairs(const BusReply &dram)
{
    BusReply io;
    io.window_ns = 125;
    io.reply_ns = 375;
    for (bool rom : {false,true}) {
        const unsigned read = rom ? 256 : 604;
        for (bool armed : {false,true}) for (unsigned edge : {read-8, read, read+2}) {
            Rig r(sync_options, IR4Pulse::create,
                  {012700,040300,012701,0161000,012706,040100,
                   rom ? 0240u : 6u, rom ? 0240u : 072001u,0110011,0120,0140,0240}, rom);
            r.mmu->bus_reply = &dram;
            r.pic->bus_reply = &io;
            Rig::put(r.ram,0100,{02016,0});
            r.until(02016,rom);
            auto &pulse = *static_cast<IR4Pulse*>(r.device("sampler"));
            pulse.trigger = edge/2;
            pulse.stim = r.stim;
            if (armed) r.pic->set_value(0,014);
            Trace trace(r);
            const auto start = r.cpu->timing()->m_now;
            r.step();
            r.step();
            trace.verify(start,r.cpu->timing()->m_now,rom);
            const auto &v = trace.events;
            const unsigned data = !armed && edge <= read ? 020 : 0;
            need(v.size() == 4 && v[1].address == 02022 && v[1].sync == (rom ? 232 : 564)*T &&
                 v[2].address == 0161000 && v[2].data == read*T && v[2].value == data &&
                 v[3].continuation && v[3].data == (read+28)*T && v[3].value == 0300 &&
                 r.field(r.pic,"poll_reads") == unsigned(armed) && r.field(r.pic,"irr") == 020 &&
                 r.field(r.pic,"isr") == 0, "early A+2 changed MOVB Poll");
        }
    }

    // Fast code, D35 writes. INC R0, MOV R0,(R1) twice, then NOP.
    Rig r(sync_options, Sampler::create,
          {012700,040300,012701,0161000,012706,040100,0240,005200,010011,010011,0240,0120,0140}, true);
    r.pic->bus_reply = &io;
    r.until(02016,true);
    Trace trace(r);
    for (unsigned i = 0; i < 5; ++i) r.step();
    const auto &v = trace.events;
    need(v.size() >= 7 && v[2].address == 0161000 && v[2].sync == 240*T && v[2].strobe == 254*T &&
         v[4].write && v[4].strobe == v[2].release + 17*CLC &&
         v[6].sync == v[5].release + 5*CLC, "DOUT overlap at instruction boundary");
}

inline void predecrement_cycles(const BusReply &dram)
{
    // cpu11 after RTT. A+2 is discarded. A supplies the operand (or
    // pointer), then comes back as opcode or destination extension.
    for (unsigned ps : {0u,020u}) for (unsigned op : {014716u,015716u,014737u,015767u,014700u}) {
        Rig r(sync_options, Sampler::create, {012706,040100,000006,op,040120});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0100,{02006,ps,040120});
        Rig::put(r.ram,014,{03000,0});
        r.until(02006,false);
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        const bool indirect = (op & 01000) != 0;
        const bool extension = op == 014737 || op == 015767;
        const unsigned j = indirect ? 3 : 2;
        const unsigned t = indirect ? 492 : 460;
        need(v.size() > j && v[0].address == 02010 && v[0].role == Timing::R_PREFETCH &&
             v[1].address == 02006 && v[1].role == Timing::R_DATA &&
             (!indirect || (v[2].address == op && v[2].role == Timing::R_DATA)) &&
             v[j].address == 02006 && !v[j].write && v[j].value == op &&
             v[j].role == (extension ? Timing::R_STREAM : Timing::R_PREFETCH) &&
             v[j].sync == t*T && v[j].strobe == (t+2)*T && v[j].data == (t+10)*T &&
             v[j].release == (t+18)*T, "PC predecrement stream restart");
        unsigned next = j+1;
        if (op != 014700) {
            const unsigned dest = op == 014737 ? op : op == 015767 ? 017777 : 040104;
            const unsigned start = t + (extension ? 28 : 24);
            need(v.size() > next && v[next].write && v[next].address == dest &&
                 v[next].value == (indirect ? 0 : op) && v[next].sync == start*T &&
                 v[next].strobe == (start+10)*T && v[next].data == (t+42)*T &&
                 v[next].release == (t+48)*T, "PC predecrement write slot");
            ++next;
        }
        const unsigned pc = extension ? 02010 : 02006;
        if (ps) {
            need(v.size() == next+6 && v[next].role == Timing::R_NONE &&
                 v[next].sync == (op == 014700 ? 484 : t+56)*T &&
                 r.ram->get_value_word(0100) == pc, "PC predecrement trace");
        } else {
            need(v.size() == next+extension && r.cpu->get_pc() == pc &&
                 (!extension || (v[next].address == pc && v[next].role == Timing::R_PREFETCH)),
                 "PC predecrement next opcode");
        }
    }

    // CMPB reads the literal twice. ADD instead takes its operand
    // from the DIN of a real DATIO at that same decremented PC.
    for (unsigned op : {0124727u,064727u}) {
        Rig r(sync_options, Sampler::create, {012706,040100,000006,op,040120});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0100,{02006,0});
        r.until(02006,false);
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        const bool add = op == 064727;
        need(v.size() == (add ? 6 : 5) && v[2].address == 02006 && v[2].role == Timing::R_STREAM &&
             v[3].address == 02006 && v[3].role == (add ? Timing::R_DATA : Timing::R_STREAM) &&
             v[3].sync == 484*T && v[3].release == 510*T &&
             (!add || (v[4].continuation && v[4].strobe == 522*T && v[4].value == 2*op)) &&
             v.back().address == 02010 && v.back().role == Timing::R_PREFETCH &&
             v.back().sync == (add ? 548 : 524)*T, "PC predecrement immediate destination");
    }

    for (unsigned delay : {0u,2u,4u,8u}) {
        BusReply reply;
        reply.window_ns = 125;
        reply.reply_ns = delay*125;
        Rig r(sync_options, Sampler::create, {012706,040100,000006,010746,040120});
        r.mmu->bus_reply = &reply;
        Rig::put(r.ram,0100,{02006,0});
        r.until(02006,false);
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        need(v.size() == 2 && v[1].write && v[1].address == 040102 &&
             v[1].sync == v[0].release + (delay ? 3 : 5)*CLC &&
             v[1].strobe == v[1].sync+5*CLC, "MOV to -(SP) after A+2");
    }

    BusReply io;
    io.window_ns = 125;
    io.reply_ns = 375;
    Rig r(sync_options, Sampler::create, {012701,0161002,012706,040100,000006,010741,040120}, false, true);
    r.mmu->bus_reply = &dram;
    r.pic->bus_reply = &io;
    Rig::put(r.ram,0100,{02012,0});
    r.until(02012,false);
    Trace trace(r);
    r.step();
    const auto &v = trace.events;
    need(v.size() == 2 && v[0].release == 478*T && v[1].address == 0161000 &&
         v[1].write && v[1].value == 02014 && v[1].sync == 484*T && v[1].strobe == 494*T &&
         v[1].data == 500*T && v[1].release == 508*T && Rig::field(r.pic,"poll"),
         "MOV PC,-(R1) OCW3 timing");

    // XOR SP,-(R1). IRR samples IR4 before the write half of DATIO.
    for (bool armed : {false,true}) for (unsigned edge : {492u,494u,496u}) {
        Rig x(sync_options, IR4Pulse::create, {012701,0161002,012706,040100,6,074641,040120}, false, true);
        x.mmu->bus_reply = &dram;
        x.pic->bus_reply = &io;
        Rig::put(x.ram,0100,{02012,0});
        x.until(02012,false);
        auto &pulse = *static_cast<IR4Pulse*>(x.device("sampler"));
        pulse.trigger = edge/2;
        pulse.stim = x.stim;
        if (armed) x.pic->set_value(0,014);
        Trace poll(x);
        x.step();
        const auto &e = poll.events;
        const unsigned data = !armed && edge <= 492 ? 020 : 0;
        need(e.size() == 3 && e[1].address == 0161000 && e[1].sync == 484*T &&
             e[1].data == 492*T && e[1].value == data &&
             e[2].continuation && e[2].data == 520*T && e[2].value == (040104u ^ data) &&
             Rig::field(x.pic,"poll_reads") == unsigned(armed) && Rig::field(x.pic,"irr") == (data ? 0u : 020u),
             "XOR Poll acknowledged a late IR4");
    }
}

inline void jump_cycles(const BusReply &dram)
{
    // cpu11, USER after RTT. The effective address can itself change SP.
    struct Link { unsigned op, push, target, pc; };
    const Link links[] = {
        {004637,040102,040120,02012}, {004616,040102,040104,02010},
        {004626,040104,040104,02010}, {004646,040100,040102,02010},
        {004636,040104,040120,02010}, {004656,040100,0,02010}
    };
    for (const auto &l : links) {
        Rig r(sync_options, Sampler::create, {012706,040100,000006,l.op,040120});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0100,{02006,0,040120});
        r.until(02006,false);
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        need(v.size() >= 3 && v.back().address == l.target && r.sp() == l.pc &&
             r.cpu->get_pc() == l.target, "JSR SP target or return address");
        const auto &push = v[v.size()-2];
        need(push.write && push.address == l.push && push.value == l.push &&
             r.ram->get_value_word(l.push & 037777) == l.push, "JSR SP pushed old SP");
    }

    // Static and delayed responses. Check SYNC even when DRAM would
    // hide a late request by granting both strobes the same slot.
    for (unsigned delay : {0u,2u,4u,8u}) for (unsigned op : {000116u,004716u,004737u,004756u}) {
        BusReply reply;
        reply.window_ns = 125;
        reply.reply_ns = delay*125;
        Rig r(sync_options, Sampler::create, {012706,040100,000006,op,040120});
        r.mmu->bus_reply = &reply;
        Rig::put(r.ram,0100,{02006,0,040120});
        r.until(02006,false);
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        const unsigned gap = op == 000116 ? (delay ? 11 : 13) :
                             op == 004716 ? (delay ? 9 : 11) : op == 004756 ? 3 : 13;
        need(v.size() == (op == 000116 ? 2 : op == 004756 ? 4 : 3) &&
             v[1].sync == v[0].release + gap*CLC, "JMP/JSR after A+2");
        if (op != 000116) {
            const auto &push = v[v.size()-2];
            need(push.write && push.strobe == push.sync+5*CLC &&
                 v.back().sync == push.release + (delay ? 4 : 6)*CLC, "JSR target after DOUT");
        }
    }

    BusReply io;
    io.window_ns = 125;
    io.reply_ns = 375;
    for (bool armed : {false,true}) for (unsigned edge : {474u,476u,478u,480u,482u}) {
        Rig r(sync_options, IR4Pulse::create, {012706,040100,000006,004737,0161000}, false, true);
        r.mmu->bus_reply = &dram;
        r.pic->bus_reply = &io;
        Rig::put(r.ram,0100,{02006,0});
        r.until(02006,false);
        auto &s = *static_cast<IR4Pulse*>(r.device("sampler"));
        s.trigger = edge/2;
        s.stim = r.stim;
        if (armed) r.pic->set_value(0,014);
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        const unsigned data = !armed && edge <= 476 ? 020 : 0;
        need(v.size() == 3 && v[1].value == 02012 && v[1].release == 460*T &&
             v[2].address == 0161000 && v[2].sync == 468*T && v[2].strobe == 470*T &&
             v[2].data == 476*T && v[2].release == 486*T && s.now*CLC == v[2].release &&
             v[2].value == data && r.field(r.pic,"poll_reads") == unsigned(armed) &&
             r.field(r.pic,"irr") == 020 && r.field(r.pic,"isr") == 0,
             "JSR Poll sampled IR4 at wrong edge");
        trace.verify(382*T,r.cpu->timing()->m_now,false);
    }
}

inline void stack_faults(const BusReply &dram)
{
    // cpu11: a PSW timeout suppresses the PC DOUT but consumes its SP
    // decrement. IR4 during the abort replaces the 004 target (PIC IRR).
    for (unsigned op : {000003u,000240u}) {
        Rig r(sync_options, IR4Pulse::create, {op,000240});
        BusReply io; io.window_ns = 125; io.reply_ns = 375;
        r.mmu->bus_reply = &dram;
        r.pic->bus_reply = &io;
        Rig::put(r.ram,4,{0161000,0});
        r.cpu->set_context_value("SP",0160002);
        if (op == 000240) { r.ppi->set_value(2,004); r.step(); }
        auto &s = *static_cast<IR4Pulse*>(r.device("sampler"));
        s.stim = r.stim;
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        const unsigned i = op == 000003 ? 2 : 1; // SEL, preceded by A+2 for BPT
        need(v.size() == i+6 && v[i].timeout && v[i].address == 0160000 &&
             v[i].release == v[i].strobe+109*CLC && !v[i+1].width &&
             v[i+1].sync == v[i].release+9*CLC && v[i+1].release == v[i+1].sync+4*CLC &&
             v[i+2].sync == v[i+1].release+9*CLC, "PSW timeout and abort SEL");
        for (unsigned j : {0u,2u,3u}) {
            const auto &e = v[i+j];
            need(e.write && !e.halt && e.address == 0160000-2*j &&
                 e.strobe == e.sync+5*CLC, "stack DOUT consumed a DIN step");
        }
        need(v[i+4].address == 4 && v[i+5].address == 6 &&
             r.cpu->get_pc() == 0161000 && r.sp() == 0157772 && (r.c("bus_poll") & 8) &&
             !r.c("iako_count") && r.c("timeouts") == 1 && s.now*CLC == r.cpu->timing()->m_now,
             "004 vector after failed stack");
        for (unsigned j = i+4; j < v.size(); ++j)
            need(!v[j].write && !v[j].halt && v[j].strobe == v[j].sync+CLC &&
                 v[j].sync > v[j-1].release, "004 DIN timing");
        r.step();
        for (const auto &e : v) need(e.address != 0161000, "IR4 did not cancel target DIN");
        need(r.c("halt_mode") && r.c("cpc") == 0161000 && !r.field(r.pic,"poll_reads") &&
             r.field(r.pic,"irr") == 020, "IR4 failed to cancel DIN after 004");
    }

    // Fail either PC or PSW, then the first push of 004.
    for (unsigned sp : {0161602u,0160006u}) {
        Rig r(sync_options, Sampler::create, {000003,000240});
        Rig::put(r.rom,0174,{01446,0601});
        r.cpu->set_context_value("SP",sp);
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        const unsigned i = sp == 0161602 ? 3 : 2;
        need(v.size() == i+6 && v[2].timeout == (i == 2) && v[i].timeout &&
             v[i].address == sp-2*(i-1) && !v[i+1].width && v[i+1].sync == v[i].release+9*CLC &&
             v[i+2].timeout && v[i+2].address == sp-6 && !v[i+3].width &&
             v[i+3].sync == v[i+2].release+9*CLC && v[i+4].halt && v[i+4].address == 0174 &&
             v[i+5].halt && v[i+5].address == 0176 && r.cpu->get_pc() == 01446 &&
             r.sp() == sp-8 && r.c("timeouts") == 2, "stack timeout, 004 and HALT 174");
    }
}

inline void missing_words(const BusReply &dram)
{
    for (unsigned op : {011061u,0112700u,000777u}) for (unsigned edge : {122u,124u}) {
        Rig r(sync_options, IR4Pulse::create, {000137,0157776});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,017776,{op});
        r.step();
        r.cpu->set_context_value("R0",0161000);
        static_cast<IR4Pulse*>(r.device("sampler"))->stim = r.stim;
        static_cast<IR4Pulse*>(r.device("sampler"))->trigger = edge;
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        need(!v.empty() && v[0].address == 0160000 && v[0].timeout &&
             v[0].sync == 244*T && v[0].strobe == 246*T, "missing A+2");
        if (op == 000777) {
            const bool early = edge == 122;
            need(v.size() == (early ? 1u : 2u) && v[0].release == 470*T &&
                 (early || (v[1].address == 0157776 && v[1].sync == 476*T)) &&
                 !r.c("timeouts") && r.cpu->get_pc() == 0157776, "BR discarded prefetch");
            r.step();
            need(v[1].sync == 476*T && (v[1].role == Timing::R_NONE) == early &&
                 r.c("halt_mode") == early, "BR SEL after unanswered A+2");
        } else {
            // MOV (R0),X(R1) needs X before IRR. MOVB #n,R0 must not repeat a failed DIN.
            need(v[0].role == Timing::R_STREAM && v[0].release == 466*T &&
                 v.size() == 6 && !v[1].width && v[1].sync == 482*T &&
                 v[2].address == 07776 && v[2].sync == 508*T &&
                 r.c("timeouts") == 1 && r.c("timeout_address") == 0160000 &&
                 r.cpu->get_pc() == 06000, "missing extension did not abort at DIN+110");
        }
        for (const auto &e : v) need(e.address != 0161000, "missing extension read IRR");
        need(!r.field(r.pic,"poll_reads") &&
             r.field(r.pic,"irr") == 020 && !r.field(r.pic,"isr") && r.m("halt_req"),
             "missing extension acknowledged IR4");
    }

    // Empty queue, NOP, ASH and ASHC. A literal shift defers the
    // unanswered fetch. The stack starts only after its full timeout.
    for (unsigned op : {0u,000240u,0072027u,0073027u}) {
        const unsigned target = op == 000240 ? 0157776 : 0157774;
        Rig r(sync_options, Sampler::create, {000137,target});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,target & 017777,{op,037});
        r.step();
        Trace trace(r);
        if (!op) r.cpu->set_context_value("PC",0160000);
        else {
            r.step();
            need(!r.c("timeouts") && r.cpu->get_pc() == 0160000, "premature opcode fault");
        }
        const uint64_t ready = r.cpu->timing()->m_now;
        r.step();
        const auto &v = trace.events;
        const unsigned i = op > 000240 ? 1 : 0;
        // A cold demand read has an abort SEL. A deferred sequential
        // word may already have spent the whole window on the bus.
        const unsigned next = i + (op ? 1 : 2);
        need(v.size() == next+5 && v[i].address == 0160000 && v[i].timeout &&
             v[i].release == v[i].strobe + (op ? 118 : 110)*CLC &&
             (op || (!v[i+1].width && v[i+1].sync == v[i].release+8*CLC)) &&
             v[next].sync == std::max(ready,v[i].release) + (op ? 16 : 21)*CLC &&
             r.c("timeouts") == 1 && r.cpu->get_pc() == 06000 &&
             static_cast<Sampler*>(r.device("sampler"))->now*CLC == r.cpu->timing()->m_now,
             "missing opcode retried, charged twice or overlapped the ALU tail");
    }
}

inline void refetched_branch(const BusReply &dram)
{
    // MOV R0,(R1) changes the last prefetched NOP in RAM. The first
    // A+2 is always discarded. The second depends on the new opcode.
    struct Case { unsigned op, r2; bool taken; };
    const Case cases[] = {
        {000777,0,true}, {001377,0,true}, {001777,0,false}, // BR, BNE, BEQ (Z clear)
        {077201,2,true}, {077201,1,false},                 // SOB R2,.
        {012700,0,false}                                   // MOV #n,R0 needs n
    };
    for (const Case &c : cases) {
        Rig r(sync_options, Sampler::create, {000137,0157774});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,017774,{010011,000240});
        r.cpu->set_context_value("R0",c.op);
        r.cpu->set_context_value("R1",0157776);
        r.cpu->set_context_value("R2",c.r2);
        r.step();
        r.step();
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        need(v.size() >= 3 && v[0].address == 0160000 && v[0].timeout &&
             v[0].release == 534*T && v[1].address == 0157776 && v[1].value == c.op &&
             v[1].data == 582*T && v[2].sync == v[1].release+3*CLC &&
             v[2].address == 0160000 && v[2].timeout && v[2].strobe == 598*T,
             "late branch refetch sequence");
        const bool literal = c.op == 012700;
        need(v[2].role == (literal ? Timing::R_STREAM : Timing::R_PREFETCH) &&
             v[2].release == (c.taken ? 822 : literal ? 818 : 834)*T, "late branch A+2 timeout");
        if (c.taken)
            need(v.size() == 4 && v[3].address == 0157776 && v[3].value == c.op &&
                 v[3].sync == 828*T &&
                 r.cpu->get_pc() == 0157776 && !r.c("timeouts"), "late branch target");
        else {
            if (!literal) {
                need(v.size() == 3 && !r.c("timeouts") && r.cpu->get_pc() == 0160000,
                     "premature fall-through fault");
                r.step();
            }
            need(r.c("timeouts") == 1 && r.c("timeout_address") == 0160000 &&
                 r.cpu->get_pc() == 06000, "missing word after refetch did not trap");
        }
    }
}

inline void refetched_immediate(const BusReply &dram)
{
    // MOV R0,(R1) replaces the prefetched NOP with MOVB #7,@#040002.
    Rig r(sync_options,Sampler::create,{012700,0112737,012701,02012,010011,000240,7,040002,005203});
    r.mmu->bus_reply = &dram;
    r.until(02012,false);
    auto &s = *static_cast<Sampler*>(r.device("sampler"));
    s.ram = r.ram;
    s.edge = 291; // T582, the write half of DATIOB
    Trace trace(r);
    const auto begin = r.cpu->timing()->m_now;
    r.step();
    const auto &v = trace.events;
    need(v.size() == 8 && v[0].address == 02014 && v[1].address == 02012 &&
         v[2].address == 02014 && v[3].address == 02014 && v[3].release == 494*T &&
         v[4].role == Timing::R_STREAM && v[4].address == 02016 &&
         v[4].sync == v[3].release+7*CLC, "late MOVB address after repeated immediate");
    trace.verify(begin,r.cpu->timing()->m_now,false);
    need(v[5].address == 040002 && !v[5].write && v[6].continuation && v[6].write &&
         v[6].width == 8 && v[6].data == 582*T && s.first == 0 && s.last == 7 &&
         v[7].role == Timing::R_PREFETCH && v[7].address == 02020, "late MOVB write and prefetch");
}

inline void rsel_prefetch(const BusReply &dram)
{
    // Execute RSEL from IMR. Poll supplies RTS R0 once, then HALT.
    // RESET latches IR0, OCW3 arms Poll before the jump to the PIC.
    BusReply io;
    io.window_ns = 125;
    io.reply_ns = 375;
    Rig r(sync_options, nullptr, {012706,040100,012737,020,0161002,
                                  000005,012737,014,0161000,000137,0161002},true);
    r.pic->bus_reply = &io;
    r.mmu->bus_reply = &dram;
    Rig::put(r.ram,0100,{04321});
    r.until(0161002,true);
    r.cpu->set_context_value("R0",01234);
    Trace trace(r);
    const auto &v = trace.events;
    r.step();
    need(!v.empty() && v[0].address == 0161004 && v[0].role == Timing::R_PREFETCH &&
         v[0].value == 0200 && r.field(r.pic,"poll_reads") == 1 && !r.pic->get_direct(0),
         "RSEL Poll setup");
    need(v.size() == 2 && v[1].role == Timing::R_NONE && !v[1].width && v[1].halt &&
         v[1].sync == v[0].release + 3*CLC && v[1].data == v[1].strobe &&
         v[1].release == v[1].data + 3*CLC, "RSEL unaddressed read");
    trace.events.clear();
    r.step();
    need(!v.empty() && v[0].address == 0161006 && r.cpu->get_pc() == 0 &&
         r.sp() == 040102, "RSEL lost RTS from Poll");

    // A missing A+2 is also a completed fetch. Restore between RSEL
    // and its consumption: the next addressed cycle must read vector 004.
    Rig edge(sync_options, nullptr, {000137,0157776},true);
    edge.mmu->bus_reply = &dram;
    Rig::put(edge.ram,017776,{000020});
    edge.until(0157776,true);
    Trace fault(edge);
    edge.step();
    const auto &f = fault.events;
    need(f.size() == 2 && f[0].address == 0160000 && f[0].timeout &&
         f[1].role == Timing::R_NONE && f[1].sync > f[0].release &&
         !edge.c("timeouts"), "RSEL premature prefetch fault");
    std::string saved;
    edge.state(false,saved);
    edge.state(true,saved);
    fault.events.clear();
    edge.step();
    need(f.size() == 2 && f[0].address == 4 && f[1].address == 6 &&
         edge.c("timeouts") == 1 && edge.c("timeout_address") == 0160000 &&
         edge.cpu->get_pc() == 03000, "RSEL repeated missing opcode");
}

inline void refetched_trap(const BusReply &dram)
{
    // MOV R0,(R1) replaces NOP with an illegal JMP/JSR or a reserved
    // opcode. Only the trap callback identifies their bus template.
    for (unsigned op : {000100u,004000u,000007u,000010u,000021u}) {
        Rig r(sync_options, nullptr, {012700,op,012701,02012,010011,000240,000240});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,010,{06000,0});
        r.until(02012,false);
        Trace trace(r);
        const auto begin = r.cpu->timing()->m_now;
        const unsigned dt = r.step();
        const auto &v = trace.events;
        need(v.size() == 9 && v[0].address == 02014 && v[1].address == 02012 &&
             v[1].value == op && v[1].release == 430*T && v[2].address == 02014 &&
             v[2].sync == v[1].release+3*CLC && v[2].data == 454*T,
             "late trap A+2 after opcode release");
        trace.verify(begin,r.cpu->timing()->m_now,false);
        need(v[3].role == Timing::R_NONE && !v[3].width && v[3].strobe == v[2].release+3*CLC &&
             v[3].release == v[3].strobe+3*CLC, "late trap SEL");
        need(v[4].write && v[4].address == 07776 && v[4].data == 518*T &&
             v[5].write && v[5].address == 07774 && v[5].value == 02014 &&
             v[6].address == (op < 000040 ? 010u : 004u) &&
             r.cpu->get_pc() == 06000 && dt == 160, "late trap frame");
    }

    // In USER even START/STEP are reserved. Neither A+2 fetch at
    // the RAM boundary supplies an operand or supersedes vector 010.
    for (unsigned op = 000010; op <= 000037; ++op) {
        Rig r(sync_options, nullptr, {000137,0157774});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,010,{03000,0});
        Rig::put(r.ram,017774,{010011,000240});
        r.cpu->set_context_value("R0",op);
        r.cpu->set_context_value("R1",0157776);
        r.until(0157776,false);
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        need(v.size() == 9 && v[0].address == 0160000 && v[0].timeout &&
             v[1].address == 0157776 && v[1].value == op &&
             v[2].address == 0160000 && v[2].timeout && v[2].role == Timing::R_PREFETCH &&
             v[2].strobe == 598*T && v[2].release == 822*T, "USER console code A+2");
        need(v[4].write && v[4].address == 07776 && v[4].strobe == v[4].sync+5*CLC &&
             v[5].write && v[5].address == 07774 && v[5].value == 0160000 &&
             v[6].address == 010 && v[7].address == 012 && v[8].address == 03000 &&
             !r.c("timeouts") && r.cpu->get_pc() == 03000, "USER console code trap");
    }
}

// cpu11, RTT to USER. Compare the same instruction with and without T.
// Count real DINs, including the intermediate (PC) source fetch.
inline void traced_operands(const BusReply &dram)
{
    struct Case { unsigned op, arg, next, reads, writes, gap, width; };
    const Case forms[] = {
        {005717, 005037,02010,2,0,6,4}, // TST (PC)
        {0105717,005037,02010,2,0,6,4}, // TSTB (PC)
        {021717, 005037,02010,4,0,6,4}, // CMP (PC),(PC)
        {011700, 005037,02010,3,0,3,3}, // MOV (PC),R0 keeps the source fetch
        {012737, 005037,02014,2,1,4,3}, // MOV #005037,@#040106
        {005737, 040106,02012,2,0,6,4}, // TST @#040106
        {005727, 040106,02012,1,0,10,4}, // TST #040106
        {070027, 040106,02012,1,0,98,4}, // MUL #040106,R0
        {005237, 040106,02012,2,1,4,3}, // INC @#040106
        {021727, 040106,02012,3,0,10,4}, // CMP (PC),#040106
        {072037, 040106,02012,2,0,34,4}  // ASH @#040106,R0 with count +3
    };
    for (const auto &f : forms) for (unsigned ps : {0u,020u}) {
        Rig r(sync_options, Sampler::create, {012706,040100,000006,f.op,f.arg,040106,005037}, false, true);
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0100,{02006,ps});
        Rig::put(r.ram,014,{03000,0});
        Rig::put(r.ram,0106,{3});
        r.until(02006,false);
        const auto begin = r.cpu->timing()->m_now;
        const auto reads = r.c("bus_accesses");
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        const unsigned i = f.reads + f.writes;
        const unsigned refill = f.op != 011700;
        need(v.size() == i + (ps ? 6 : refill) &&
             r.c("bus_accesses")-reads == f.reads + (ps ? 3 : refill),
             "VM2 terminal fetch count");
        need(v[0].address == 02010 && v[0].value == f.arg &&
             v[i-1].write == bool(f.writes), "VM2 operand prefix");
        if (f.reads >= 3)
            need(v[2].role == Timing::R_PREFETCH && v[2].address == 02010,
                 "lost (PC) source fetch");
        if (f.op == 012737)
            need(v[1].address == 02012 && v[1].value == 040106 &&
                 v[2].address == 040106 && v[2].value == 005037, "MOV absolute DOUT");
        if (ps)
            need(v[i].role == Timing::R_NONE && !v[i].width &&
                 v[i].strobe == v[i-1].release + f.gap*CLC &&
                 v[i].release == v[i].strobe + f.width*CLC &&
                 v[i+1].sync == v[i].release + 9*CLC && v[i+1].address == 040102 &&
                 v[i+2].address == 040100 && v[i+2].value == f.next &&
                 v[i+3].address == 014 && v[i+4].address == 016 &&
                 v[i+5].address == 03000 && r.cpu->get_pc() == 03000,
                 "VM2 operand trace frame");
        else need(v.back().role == Timing::R_PREFETCH && v.back().address == f.next &&
                  r.cpu->get_pc() == f.next, "missing terminal prefetch");
        trace.verify(begin,r.cpu->timing()->m_now,false);
    }
}

// cpu11 after RTT. The sequential fetch can precede or follow the
// operand. Only a separate PC target disappears on entry to vector 014.
inline void traced_prefix(const BusReply &dram)
{
    struct Case { unsigned op, cycles, fetch, gap, width; };
    const Case forms[] = {
        {013700,3,2,3,3}, {013707,3,2,3,3}, // MOV @#addr,R0 / PC
        {016700,3,2,3,3}, {016707,3,2,3,3},
        {017700,4,3,3,3}, {017707,4,3,3,3},
        {023700,3,2,3,3}, {0123700,3,2,3,3},
        {011707,3,2,3,3}, // MOV (PC),PC
        {012700,2,1,3,3}, {010700,1,0,3,3},
        {005716,2,0,6,4}, {010716,2,0,4,3}, // TST (SP), MOV PC,(SP)
        {005216,3,0,4,3}, {0110716,3,0,4,3}, // DATIO
        {070006,1,0,82,4}, {070016,2,0,94,4}, // MUL SP / (SP),R0
        {072006,1,0,26,4}, {073016,2,0,94,4}  // counts +4 and +16
    };
    for (const auto &f : forms) for (unsigned ps : {0u,020u}) {
        Rig r(sync_options,Sampler::create,{012706,040100,000006,f.op,040120,005037,0177700},false,true);
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0100,{02006,ps,040120});
        Rig::put(r.ram,014,{03000,0});
        r.until(02006,false);
        const auto begin = r.cpu->timing()->m_now;
        const auto reads = r.c("bus_accesses");
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        const unsigned i = f.cycles;
        const bool target = (f.op & 077) == 7;
        const unsigned next = f.fetch && f.op != 011707 ? 02012 : 02010;
        need(begin == 382*T && v.size() == i + (ps ? 6 : target) &&
             v[f.fetch].role == Timing::R_PREFETCH && v[f.fetch].address == next &&
             r.c("bus_accesses")-reads == i - v[i-1].write + (ps ? 3 : target),
             "VM2 lost sequential fetch before SEL");
        if (ps) {
            need(!v[i].width && v[i].role == Timing::R_NONE &&
                 v[i].strobe == v[i-1].release + f.gap*CLC &&
                 v[i].release == v[i].strobe + f.width*CLC &&
                 v[i+1].sync == v[i].release + 9*CLC && v[i+1].address == 040102 &&
                 v[i+2].address == 040100 && (target || v[i+2].value == next) &&
                 v[i+3].address == 014 && v[i+4].address == 016 && v[i+5].address == 03000,
                 "VM2 trace after completed operand");
            if (f.op == 013700)
                need(v[2].sync == 460*T && v[2].release == 478*T && v[i+1].value == 024 &&
                     v.back().release == 686*T, "MOV absolute trace timing");
            if (f.op == 005716 || f.op == 010716 || f.op == 005216 || f.op == 0110716) {
                const unsigned offset = i == 3 ? 32 : 0;
                need(v[i+4].strobe == (594+offset)*T && v[i+4].data == (598+offset)*T &&
                     v.back().release == (654+offset)*T, "VM2 missed vector DRAM slot");
            }
        } else if (target)
            need(v.back().role == Timing::R_PREFETCH && v.back().address == r.cpu->get_pc(),
                 "VM2 lost PC target");
        trace.verify(begin,r.cpu->timing()->m_now,false);
    }
}

inline void collisions(const BusReply &dram)
{
    // cpu11: MOV #005037,(PC) overwrites the prefetched NOP. Under T
    // the old word was read, but SEL replaces the read of the new one.
    for (unsigned ps : {0u,020u}) {
        Rig r(sync_options, Sampler::create, {012706,040100,000006,012717,005037,000240,0177700}, false, true);
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0100,{02006,ps});
        Rig::put(r.ram,014,{03000,0});
        r.until(02006,false);
        const auto begin = r.cpu->timing()->m_now;
        const auto reads = r.c("bus_accesses");
        Trace trace(r);
        r.step();
        const auto &v = trace.events;
        need(v.size() == (ps ? 9u : 4u) && v[1].address == 02012 && v[1].value == 000240 &&
             v[2].write && v[2].address == 02012 && v[2].value == 005037 &&
             r.ram->get_value_word(02012) == 005037 && v[3].sync == v[2].release+4*CLC &&
             r.c("bus_accesses")-reads == (ps ? 5u : 3u), "MOV to (PC) collision");
        if (ps)
            need(!v[3].width && v[3].role == Timing::R_NONE && v[3].release == v[3].sync+3*CLC &&
                 v[4].sync == v[3].release+9*CLC && v[4].address == 040102 && v[4].value == ps &&
                 v[5].address == 040100 && v[5].value == 02012 && v[6].address == 014 &&
                 r.cpu->get_pc() == 03000, "trace replaces (PC) reread");
        else need(v[3].role == Timing::R_PREFETCH && v[3].address == 02012 &&
                  v[3].value == 005037 && r.cpu->get_pc() == 02012, "missing (PC) reread");
        trace.verify(begin,r.cpu->timing()->m_now,false);
    }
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

// cpu11 USER, times from release of the opcode fetched by RTT.
// Compare through the first SYNC of the next step, including refills
// whose address can equal the sequential PC even after an EIS write.
inline void operand_streams(const BusReply &dram)
{
    struct Case { unsigned op, ps, count, index, address, sync; };
    const Case cases[] = {
        {074641,0,3,1,040476,19}, {070041,0,2,1,040476,19}, // delayed A+2
        {0120027,0,3,1,02020,19}, {020027,0,2,1,02022,27}, // CMPB vs CMP
        {074121,0,3,2,040500,19}, // XOR R1,(R1)+
        {040707,0,2,1,0,19}, {0142707,0,4,2,02022,39},
        {070600,0,1,1,031400,99}, {073601,0,1,1,02020,35},
        {072027,0,2,1,02022,107}, {073027,0,2,1,02022,115},
        {072061,0,3,2,02022,83}, // count -8
        {073017,0,2,2,02020,127}, {0106407,0,1,1,02020,19},
        {0106417,0,2,2,02020,47}, {0106417,020,8,8,03002,147}
    };
    for (const auto &c : cases) {
        Rig r(sync_options, nullptr, {012700,040300,012701,040500,012706,040100,6,c.op,0120,0140});
        r.mmu->bus_reply = &dram;
        Rig::put(r.ram,0100,{02016,c.ps});
        Rig::put(r.ram,0476,{040740,040750});
        Rig::put(r.ram,0620,{040770});
        Rig::put(r.ram,014,{03000,0});
        Rig::put(r.ram,03000,{0240});
        r.until(02016,false);
        Trace trace(r);
        const auto begin = r.cpu->timing()->m_now;
        r.step();
        const auto &v = trace.events;
        need(v.size() == c.count && v[0].address == 02020 && v[0].sync == begin+3*CLC,
             "VM2 operand stream prefix");
        trace.verify(begin,r.cpu->timing()->m_now,false);
        if (c.index == c.count) r.step();
        need(v.size() > c.index && v[c.index].address == c.address &&
             v[c.index].sync == begin+c.sync*CLC, "VM2 operand or refill SYNC");
        if (c.op == 074121)
            need(v[2].continuation && v[2].write && v[2].value == 0250, "XOR source after increment");
        if (c.op == 0142707)
            need(v[1].address == 02020 && v[1].sync == begin+19*CLC &&
                 v[3].address == 02002 && v[3].sync == begin+51*CLC, "byte immediate to PC");
        if (c.ps) need(!v[2].width && v[2].sync == begin+46*CLC, "MTPS trace SEL");
    }
}

inline void long_tail(const BusReply &dram)
{
    // Opposite ordering: a slow last cycle outlives the ALU. Preserve
    // the bus gap even when the queue timestamps cross a 32-bit epoch.
    Timing t(8000000, Timing::CHIP_VM2);
    t.m_start = t.m_now = (uint64_t(1) << 32) + CLC;
    t.m_s0 = t.m_start - 8*CLC;
    t.m_kind2 = Timing::K_WRITE;
    need(t.serial_sync_vm2() == 4*CLC, "refill after DOUT");
    t.m_kind2 = Timing::K_READ;
    t.m_flags2 = Timing::F2_LAST_DATA_READ;
    need(t.serial_sync_vm2() == 7*CLC, "refill after data DIN");

    // USER ASH R0,R0. Only the register form overlaps the shift
    // with A+2 here. ALU ready at DIN + 4 + 16 + 31*4 CLC.
    for (bool refill : {false, true}) {
        Rig r(sync_options, Sampler::create, {0072000,refill ? 010211u : 0u,000240});
        r.cpu->set_context_value("R0",037);
        r.mmu->bus_reply = &dram;
        r.cpu->set_context_value("R1",040002);
        r.cpu->set_context_value("R2",7);
        r.step();
        const auto &bus = *r.cpu->timing();
        const auto begin = bus.m_now;
        need(begin == 233*CLC && bus.m_s0 == begin && bus.m_start == 95*CLC, "ASH queues");
        auto &s = *static_cast<Sampler*>(r.device("sampler"));
        Trace trace(r);
        if (refill) {
            r.cpu->set_context_value("PC",02002); // discard the prefetched MOV R2,(R1)
            s.ram = r.ram;
            s.edge = 275; // DOUT T542, RAS T547, data T550
        }
        r.step();
        const auto &v = trace.events;
        need(!v.empty() && v[0].sync == begin+3*CLC, "SYNC after ASH tail");
        trace.verify(begin,bus.m_now,!refill);
        need(s.now*CLC == bus.m_now, "double clock after ASH");
        if (refill)
            need(v.size() == 3 && v[0].address == 02002 && v[1].address == 02004 &&
                 v[2].write && v[2].address == 040002 && v[2].data == s.edge*CLC &&
                 s.first == 0 && s.last == 7, "refill or RAM latch after ASH");
        else
            need(v.size() == 4 && v[0].address == 02004 && v[1].role == Timing::R_NONE &&
                 v[2].address == 0170 && v[3].address == 0172 && r.cpu->get_pc() == 01550,
                 "HALT vector after ASH");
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
        need(r.cpu->get_pc() == 03000 && trace.events.size() == 8 &&
             trace.events[1].write && trace.events[2].role == Timing::R_NONE &&
             trace.events[3].address == 07776, "trace trap order");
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

// The timing backend must not choose VM2 instruction semantics.
inline void bus_semantics()
{
    for (const char *options : {"timing = vm2\n", sync_options}) {
        Rig jsr(options, nullptr, {004610,000240});
        jsr.cpu->set_context_value("R0", 03000);
        jsr.cpu->set_context_value("SP", 04000);
        jsr.step();
        need(jsr.ram->get_value_word(03776) == 03776 && jsr.sp() == 02002 &&
             jsr.cpu->get_pc() == 03000, "VM2 JSR SP link");
        for (unsigned op : {005037u,006737u,010037u}) {
            Rig r(options, nullptr, {op,0160000,000777});
            r.cpu->set_context_value("R0", 0);
            r.cpu->set_context_value("PSW", 3);
            r.cpu->set_context_value("SP", 04000);
            r.step();
            need(r.c("timeouts") == 1 && r.cpu->get_pc() == 06000 &&
                 r.ram->get_value_word(03774) == 02004 && r.ram->get_value_word(03776) == 3,
                 "VM2 failed DOUT committed PSW");
        }
        Rig r(options, nullptr, {012737,012345,04000,013700,04000,000777}, false, false, 0,
              "@memory[&004000-&004001] = ram[&100000] {through = 1, or_read = 1}\n");
        r.step();
        need(r.ram->get_value_word(0100000) == 012345 && r.ram->get_value_word(04000) == 012345,
             "DOUT lost through range");
        Rig::put(r.ram, 0100000, {0100000});
        r.step();
        unsigned result = 0;
        for (auto v : r.cpu->get_register_values()) if (v.name == "R0") result = v.value;
        need(result == 0112345, "DIN lost or_read range");

        // Independently decoded byte addresses can map to the same
        // low lane or to successive lanes. A dense range may be biased.
        for (unsigned base : {0u, 2u, 3u}) {
            const std::string map =
                "@memory[&004000-&004000] = ram[" + std::to_string(base & ~1u) + "]\n"
                "@memory[&004001-&004001] = ram[" + std::to_string(base) + "]\n";
            Rig m(options, nullptr, {012737,012345,04001,013700,04001,000777}, false, false, 0, map);
            const unsigned low = base & ~1u;
            m.step();
            need(m.ram->get_value(low) == 0345 && m.ram->get_value(low+1) == 024,
                 "mirrored word DOUT");
            Rig::put(m.ram, low, {065432});
            m.step();
            result = 0;
            for (auto v : m.cpu->get_register_values()) if (v.name == "R0") result = v.value;
            need(result == 065432 && !m.c("timeouts"), "mirrored word DIN");
        }
        for (const char *end : {"004001", "004777"}) {
            Rig m(options, nullptr, {012737,012345,04001,013700,04000,000777}, false, false, 0,
                  std::string("@memory[&004000-&") + end + "] = ram[&100001]\n");
            m.step();
            need(m.ram->get_value_word(0100001) == 012345, "odd base DOUT");
            m.step();
            result = 0;
            for (auto v : m.cpu->get_register_values()) if (v.name == "R0") result = v.value;
            need(result == 012345 && !m.c("timeouts"), "odd base DIN");
        }

        // An odd MOV uses AD0..7 at the odd register and all 16 bits
        // at the aligned RAM word, regardless of which device is first.
        struct ByteTap : Sampler {
            unsigned writes = 0;
            ByteTap(InterfaceManager *im, EmulatorConfigDevice *cd) : Sampler(im, cd) {
                can_write = true;
                addresable_size = 01000;
            }
            static ComputerDevice *create(InterfaceManager *im, EmulatorConfigDevice *cd) {
                return new ByteTap(im, cd);
            }
            bool byte_wide() const override { return true; }
            void set_value(unsigned a, unsigned v, bool) override {
                ++writes;
                at = a;
                last = v;
            }
            unsigned get_value(unsigned a) override {
                ++reads;
                at = a;
                return last;
            }
        };
        for (bool ram_first : {false, true}) {
            const std::string range = "@memory[&004000-&004001] = ";
            const std::string both = " {through = 1, or_read = 1}\n";
            const std::string mem = "ram[&100000]", port = "sampler[&20]";
            Rig m(options, ByteTap::create, {012737,012345,04001,013700,04001,000777},
                  false, false, 0, range + (ram_first ? mem : port) + both +
                  range + (ram_first ? port : mem) + "\n");
            auto &tap = *static_cast<ByteTap*>(m.device("sampler"));
            m.step();
            need(tap.writes == 1 && tap.at == 021 && tap.last == 0345 &&
                 m.ram->get_value_word(0100000) == 012345, "odd MOV mixed DOUT");
            Rig::put(m.ram, 0100000, {012000});
            m.step();
            result = 0;
            for (auto v : m.cpu->get_register_values()) if (v.name == "R0") result = v.value;
            need(tap.reads == 1 && tap.at == 021 && result == 012345 && !m.c("timeouts"),
                 "odd MOV mixed DIN");
        }

        struct Listener : Sampler {
            Listener(InterfaceManager *im, EmulatorConfigDevice *cd) : Sampler(im,cd) {
                can_write = true;
                addresable_size = 01000;
            }
            static ComputerDevice *create(InterfaceManager *im, EmulatorConfigDevice *cd) {
                return new Listener(im,cd);
            }
            bool byte_wide() const override { return true; }
            unsigned route(unsigned, unsigned mode) override {
                return mode == MODE_W ? ROUTE_SNOOP : ROUTE_PASS;
            }
            void set_value(unsigned a, unsigned v, bool) override {
                ++writes;
                at = a;
                last = v;
            }
            unsigned writes = 0;
        };
        for (const char *listener : {"@memory[&004000-&004777] = sampler {routed = 1}\n",
                                      "@memory[&004000-&004017] = sampler {routed = 1}\n"}) {
            Rig w(options, Listener::create, {0112737,0123,04003,012737,012345,04003,000777}, false, false, 0,
                  std::string(listener) + "@memory[&004000-&004777] = ram[&100000]\n");
            auto &tap = *static_cast<Listener*>(w.device("sampler"));
            w.step();
            need(tap.writes == 1 && tap.at == 3 && tap.last == 0123 &&
                 w.ram->get_value(0100003) == 0123 && !w.c("timeouts"), "DOUT lost snoop");
            w.step();
            need(tap.writes == 2 && tap.at == 3 && tap.last == 0345 &&
                 w.ram->get_value_word(0100002) == 012345 && !w.c("timeouts"), "odd MOV snoop");
        }
    }
}

inline bool check(std::string &message)
{
    try {
        BusReply dram;
        dram.window_ns = 1000;
        dram.phase_ns = dram.reply_ns = 188;
        bus_semantics();
        slots(dram);
        guest(dram);
        phases(dram);
        instruction_pairs(dram);
        pc_queue(dram);
        sampled_requests(dram);
        priority_windows(dram);
        write_completion(dram);
        reset_after_pc_source(dram);
        reset_after_write(dram);
        mixes(dram);
        exceptions(dram);
        idle_fetch(dram);
        traced_wait(dram);
        idle_poll(dram);
        traced_reset(dram);
        traced_halt(dram);
        traced_rti(dram);
        traced_transfer(dram);
        jump_cycles(dram);
        predecrement_cycles(dram);
        traced_rtt(dram);
        traced_exceptions(dram);
        stack_faults(dram);
        missing_words(dram);
        refetched_branch(dram);
        refetched_immediate(dram);
        refetched_trap(dram);
        rsel_prefetch(dram);
        traced_prefix(dram);
        traced_operands(dram);
        collisions(dram);
        operand_streams(dram);
        long_tail(dram);
        boundaries(dram);
        message = "16 phases, 16 x 320 instructions, ACLO/IAKO, DATIO, state, refetch, RESET/WAIT. " + effects(dram);
        return true;
    } catch (const std::exception &e) { message = e.what(); return false; }
}
}
