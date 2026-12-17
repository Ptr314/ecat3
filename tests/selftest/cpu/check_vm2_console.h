// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: VM2 bus transaction ordering and direct core callbacks.

#pragma once

#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>
#include "emulator/devices/cpu/pdp11core.h"

namespace vm2_checks {

// Only the bus is a test double. Instructions, traps and latches are the real
// core. Separate arrays make a vector fetched before the map switch fail.
class Probe : public pdp11core {
public:
    struct Event { char kind; bool halt; uint16_t address, sp; };
    std::vector<uint16_t> mem[2];
    std::vector<bool> missing[2];
    bool map = false;
    bool read_only_faults = false;
    unsigned int acknowledgements = 0, inits = 0;
    std::vector<Event> events;

    Probe() : pdp11core(PDP11_FAMILY_1801VM2) {
        set_reply_delay(2);
        for (unsigned int i = 0; i < 2; i++) { mem[i].resize(32768); missing[i].resize(32768); }
    }
    pdp11context & c() { return *get_context(); }
    void event(char kind, uint16_t a = 0) {
        events.push_back({kind, map, a, c().R[6]});
    }
    uint16_t read_word(uint32_t a) override {
        const uint16_t v = mem[map][(a & 0177777) >> 1];
        event('R', (uint16_t)a);
        if (missing[map][(a & 0177777) >> 1]) m_abort = true;
        return v;
    }
    void write_word(uint32_t a, uint16_t v) override {
        event('W', (uint16_t)a);
        if (missing[map][(a & 0177777) >> 1] && !read_only_faults) m_abort = true;
        else mem[map][(a & 0177777) >> 1] = v;
    }
    uint8_t read_byte(uint32_t a) override { return (uint8_t)(read_word(a) >> (8 * (a & 1))); }
    void write_byte(uint32_t a, uint8_t v) override {
        const unsigned int shift = 8 * (a & 1);
        const uint16_t old = mem[map][(a & 0177777) >> 1];
        write_word(a, (uint16_t)((old & ~(0377u << shift)) | ((unsigned int)v << shift)));
    }
    void on_halt_mode(bool h) override { map = h; event('M'); }
    void on_virq_ack(uint16_t) override { acknowledgements++; event('A'); }
    void on_trap(unsigned int v, uint16_t) override { event('T', (uint16_t)v); }
    void on_bus_init() override { inits++; event('I'); }
    void mode(uint16_t psw) { load_psw_word(psw); }
    void vector(bool halt, uint16_t v, uint16_t pc, uint16_t psw) {
        mem[halt][v / 2] = pc; mem[halt][v / 2 + 1] = psw;
    }
    void boot() {
        sel_present = start_from_vector = true;
        halt_sel = una_value = start_address = 0;
        vector(true, start_address, 01000, 0600);
        reset(); c().R[6] = 010000;
    }
    void user(uint16_t opcode = 0000240) {
        mode(0); c().R[7] = 01000; c().R[6] = 010000;
        mem[0][01000 / 2] = opcode;
        mem[0][01002 / 2] = 0000240;
        events.clear();
    }
    unsigned int writes() const {
        return (unsigned int)std::count_if(events.begin(), events.end(),
            [](const Event &e) { return e.kind == 'W'; });
    }
};

inline void need(bool ok, const char *why) { if (!ok) throw std::runtime_error(why); }

inline bool check(std::string &message)
{
    // check_headless.py verifies both answered and missing operands, frames,
    // latches across a snapshot and visible interrupt state. Only the core
    // probe can observe every transaction between two instruction boundaries.
    const char *stage = "fault during source addressing";
    try {
        // CMP @(R0)+,(R1)+ and CMPB @X(R0),(R1)+. The failed pointer
        // or displacement read must be the last access before trap 004.
        for (uint16_t op : {0023021, 0127021}) {
            Probe p; p.boot(); p.user(op); p.vector(false, 4, 02200, 0);
            p.c().R[0] = 04000; p.c().R[1] = 06000;
            const uint16_t missing = op == 0023021 ? 04000 : 01002;
            p.missing[0][missing / 2] = true;
            p.execute();
            need(p.events.size() >= 3 && p.events[1].kind == 'R' && p.events[1].address == missing &&
                 p.events[2].kind == 'T' && p.events[2].address == 4, "extra access after missing address word");
        }
        stage = "failed effective address";
        // All common-core consumers, including the ones that bypass
        // read_operand(). T must immediately follow the failed read.
        const uint16_t address_ops[] = {
            0000100, 0000300, 0004500, 0005000, 0005200, 0006700, 0106400, 0106700, 0010000, 0020000,
            0070000, 0071000, 0072000, 0073000, 0074000
        };
        const unsigned int modes[] = {3, 5, 6, 7, 7};
        for (uint16_t opcode : address_ops)
            for (unsigned int form = 0; form < 5; ++form)
            {
                Probe p; p.boot();
                p.user();
                p.c().R[0] = 1; p.c().R[2] = 04000; p.c().R[5] = 012345;
                p.c().PSW = 013;
                p.c().R[7] = 02000;
                p.mem[0][02000 / 2] = (uint16_t)(opcode | (modes[form] << 3) | 2);
                p.mem[0][02002 / 2] = 6;
                p.mem[0][04000 / 2] = p.mem[0][03776 / 2] = p.mem[0][04006 / 2] = 06000;
                p.mem[0][06000 / 2] = 7;
                p.vector(false, 4, 02200, 0);
                const uint16_t bad = form == 0 ? 04000 : form == 1 ? 03776 :
                                     form == 4 ? 04006 : 02002;
                p.missing[0][bad / 2] = true;
                p.execute();
                auto e = std::find_if(p.events.begin(), p.events.end(),
                    [bad](const Probe::Event &v) { return v.kind == 'R' && v.address == bad; });
                need(e != p.events.end() && ++e != p.events.end() && e->kind == 'T' && e->address == 4,
                     "operand access after failed effective address");
                need(p.writes() == 2, "extra write on address fault");
            }
        stage = "VM2 reserved 0065xx/0066xx";
        for (unsigned op = 006500; op < 006700; ++op) {
            Probe p; p.boot(); p.user((uint16_t)op);
            p.vector(false,010,02200,0);
            p.execute();
            need(p.events.size() == 6 && p.events[1].kind == 'T' && p.events[1].address == 010,
                 "reserved opcode accessed an operand");
        }
        stage = "legacy MOV source timeout";
        for (bool fault : {false,true}) {
            Probe p; p.boot(); p.user(011414); // MOV (R4),(R4)
            p.c().R[4] = 0160000;
            p.missing[0][0160000/2] = fault;
            p.vector(false,4,01070,0);
            p.execute();
            need(p.events.size() >= 3 && p.events[1].address == 0160000 && p.events[1].kind == 'R' &&
                 p.events[2].kind == (fault ? 'T' : 'W') && p.writes() == (fault ? 2u : 1u),
                 "legacy destination access after timeout");
        }
        stage = "RTI/RTT stack timeouts";
        for (uint16_t opcode : {000002, 000006})
            for (bool halt : {false, true})
                for (unsigned int fault = 1; fault < 3; ++fault) {
                    Probe p; p.boot(); p.user(opcode); if (halt) p.mode(0400);
                    // Fail a read only: USER's trap frame can reuse this RAM.
                    p.read_only_faults = true;
                    p.mem[halt][01000 / 2] = opcode;
                    p.c().R[6] = 04000;
                    p.mem[halt][04000 / 2] = 0162000;
                    p.mem[halt][04002 / 2] = halt ? 0 : 0600; // would switch map
                    const uint16_t bad = fault == 1 ? 04000 : 04002;
                    p.missing[halt][bad / 2] = true;
                    p.vector(halt, 4, 03000, halt ? 0600 : 0);
                    p.events.clear(); p.execute();
                    auto e = std::find_if(p.events.begin(), p.events.end(),
                        [bad](const Probe::Event &v) { return v.kind == 'R' && v.address == bad; });
                    need(e != p.events.end() && ++e != p.events.end() && e->kind == 'T' && e->address == 4,
                         "RTI/RTT continued after failed pop");
                }
        stage = "IAKO callbacks";
        for (bool missing : {false, true}) {
            Probe p; p.boot(); p.user();
            p.virq_no_reply = missing;
            p.vector(true, 0274, 02000, 0600);
            p.vector(false, 0, 03000, 0);
            p.set_virq(true, 0);
            p.execute(); p.execute();
            need(p.acknowledgements == (missing ? 0u : 1u), "wrong number of IAKO callbacks");
            if (missing) {
                need(p.writes() == 2, "IAKO timeout must write one frame");
                auto e = std::find_if(p.events.begin(), p.events.end(),
                    [](const Probe::Event &v) { return v.kind == 'M'; });
                need(e != p.events.end() && e->halt && e->sp == 07774 &&
                     ++e != p.events.end() && e->kind == 'R' && e->halt && e->address == 0274,
                     "HALT map must switch between the USER frame and the 274 fetch");
            }
        }
        stage = "INIT callback";
        Probe p; p.boot(); p.user(5);
        p.execute();
        need(p.inits == 1, "RESET must generate exactly one INIT");
    } catch (const std::exception &e) {
        message = std::string(stage) + ": " + e.what(); return false;
    }
    return true;
}
} // namespace vm2_checks
