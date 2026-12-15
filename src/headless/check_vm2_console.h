// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: ROM-free VM2 console, exception and unanswered IAKO invariants.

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
    struct Event { char kind; bool halt; uint16_t address, value, sp; };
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
    void event(char kind, uint16_t a, uint16_t v) {
        events.push_back({kind, map, a, v, c().R[6]});
    }
    uint16_t read_word(uint32_t a) override {
        const uint16_t v = mem[map][(a & 0177777) >> 1];
        event('R', (uint16_t)a, v);
        if (missing[map][(a & 0177777) >> 1]) m_abort = true;
        return v;
    }
    void write_word(uint32_t a, uint16_t v) override {
        event('W', (uint16_t)a, v);
        if (missing[map][(a & 0177777) >> 1] && !read_only_faults) m_abort = true;
        else mem[map][(a & 0177777) >> 1] = v;
    }
    uint8_t read_byte(uint32_t a) override { return (uint8_t)(read_word(a) >> (8 * (a & 1))); }
    void write_byte(uint32_t a, uint8_t v) override {
        const unsigned int shift = 8 * (a & 1);
        const uint16_t old = mem[map][(a & 0177777) >> 1];
        write_word(a, (uint16_t)((old & ~(0377u << shift)) | ((unsigned int)v << shift)));
    }
    void on_halt_mode(bool h) override { map = h; event('M', 0, h); }
    void on_virq_ack(uint16_t v) override { acknowledgements++; event('A', 0, v); }
    void on_trap(unsigned int v, uint16_t pc) override { event('T', (uint16_t)v, pc); }
    void on_bus_init() override { inits++; event('I', 0, 0); }
    uint16_t full_psw() const { return psw_word(); }
    void mode(uint16_t psw) { load_psw_word(psw); }
    void vector(bool halt, uint16_t v, uint16_t pc, uint16_t psw) {
        mem[halt][v / 2] = pc; mem[halt][v / 2 + 1] = psw;
    }
    void boot(bool present = true, uint16_t sel = 0) {
        sel_present = present; halt_sel = sel; una_value = sel;
        start_address = present ? (uint16_t)(sel & 0177400) : 01000;
        start_from_vector = present;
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
    const char *stage = "SEL";
    try {
        // Missing SEL keeps the old stacked HALT; explicit zero and nonzero
        // SEL enter the console without a USER frame. Legacy nonzero still works.
        for (unsigned int variant = 0; variant < 4; variant++) {
            Probe p;
            const bool present = variant == 1 || variant == 2;
            const uint16_t sel = variant >= 2 ? 0160000 : 0;
            p.boot(present, sel);
            if (present) need(p.c().R[7] == 01000 && p.map && p.full_psw() == 0600, "reset map before vector");
            p.user(0);
            p.vector(false, 4, 02200, 0);
            p.vector(true, (uint16_t)(sel | 0170), 03000, 0600);
            p.execute();
            const bool console = variant != 0;
            need(p.c().R[7] == (console ? 03000 : 02200), "HALT selected wrong vector");
            need(p.c().R[6] == (console ? 010000 : 07774), "HALT frame");
            if (console) {
                need(p.c().console_pc == 01002 && p.c().console_psw == 0, "HALT shadows");
                p.mem[1][03000 / 2] = 020; p.execute();
                need(p.c().R[0] == sel, "RSEL");
                p.set_halt(true);
                p.mem[1][03002 / 2] = 0000240; p.execute();
                need(p.c().console_pc == 01002 && p.c().R[6] == 010000, "nested held HALT");
            }
        }

        stage = "console instructions";
        for (unsigned int op = 010; op <= 037; op++) {
            Probe p; p.boot(); p.user((uint16_t)op);
            p.vector(false, 010, 02200, 0); p.execute();
            need(p.c().R[7] == 02200 && !p.map && p.writes() == 2, "console opcode in USER");
        }
        for (unsigned int op = 010; op <= 017; op++) {
            Probe p; p.boot(); p.c().console_pc = 02000; p.c().console_psw = 0;
            p.mem[1][01000 / 2] = (uint16_t)op;
            p.mem[0][02000 / 2] = 005201; // INC R1
            p.vector(true, 0170, 03000, 0600);
            p.set_halt(true); p.execute();
            need(!p.map && p.c().R[7] == 02000, "START/STEP shadows and map");
            p.execute();
            if (op < 014) need(p.map && p.c().R[1] == 0, "START must poll held HALT");
            else need(!p.map && p.c().R[1] == 1, "STEP must skip first poll");
        }
        for (unsigned int op = 022; op <= 037; op++) {
            if (op == 030 || op == 031) continue;
            Probe p; p.boot(); p.c().console_pc = 01234; p.c().console_psw = 025;
            p.c().R[0] = 05670; p.mem[1][01000 / 2] = (uint16_t)op; p.execute();
            if (op <= 023) need(p.c().R[0] == 01234, "RCPC aliases");
            else if (op <= 027) need(p.c().R[0] == 025, "RCPS aliases");
            else if (op <= 033) need(p.c().console_pc == 05670, "WCPC aliases");
            else need(p.c().console_psw == 05670, "WCPS aliases");
        }
        for (unsigned int fault = 0; fault < 2; fault++) {
            Probe p; p.boot(); p.c().R[5] = 04000; p.c().R[0] = 012345;
            p.mem[0][04000 / 2] = 065432; p.mem[1][04000 / 2] = 077777;
            p.mem[1][01000 / 2] = 021; p.mem[1][01002 / 2] = 031;
            p.vector(true, 004, 03000, 0600);
            p.missing[0][04000 / 2] = fault != 0; p.events.clear(); p.execute();
            need(p.map && p.c().halt_mode && p.c().R[5] == 04002, "MFUS map and increment");
            need(p.c().R[0] == (fault ? 012345 : 065432), "MFUS must preserve R0 on timeout");
            need(p.c().R[6] == 010000, "MFUS timeout must not stack");
            if (!fault) {
                p.c().R[0] = 012345; p.execute();
                need(p.map && p.mem[0][04000 / 2] == 012345 && p.mem[1][04000 / 2] == 077777, "MTUS map");
            }
        }
        { Probe p; p.boot(); p.c().R[5] = 04002; p.c().R[0] = 012345;
          p.mem[1][01000 / 2] = 031; p.missing[0][04000 / 2] = true;
          p.vector(true, 4, 03000, 0600); p.execute();
          need(p.map && p.c().R[5] == 04000 && p.c().R[0] == 012345 && p.c().R[6] == 010000 && p.c().R[7] == 03000, "MTUS timeout and decrement"); }
        const uint16_t norm_in[] = {0200, 0100, 0};
        const uint16_t norm_n[] = {0, 1, 0200};
        for (unsigned int i = 0; i < 3; i++) {
            Probe p; p.boot(); p.c().R[2] = norm_in[i]; p.mem[1][01000 / 2] = 030; p.execute();
            need(p.c().R[0] == norm_n[i] && (p.c().PSW & 017) == (i == 0 ? 4 : 0), "030 normalization");
            if (i == 1) need(p.c().R[2] == 0177600, "030 sign extension");
        }
        // The architectural RTI/RTT PC gate is independent of the board SEL.
        // START/STEP (above) can restore HALT at low addresses as well.
        for (unsigned int op = 2; op <= 6; op += 4)
            for (unsigned int high = 0; high < 2; high++) {
                Probe p; p.boot(); p.user((uint16_t)op); p.c().R[6] = 04000;
                p.mem[0][04000 / 2] = high ? 0160000 : 02000;
                p.mem[0][04002 / 2] = 0600; p.execute();
                need(p.map == (high != 0) && p.full_psw() == (high ? 0600 : 0200) && p.c().R[6] == 04004, "RTI/RTT mode gate with zero SEL");
            }

        stage = "trace after RTI and RTT";
        for (uint16_t op : {000002,000006}) {
            Probe p;
            p.boot(); p.user(op);
            p.vector(false,010000,01002,020);
            p.vector(false,014,03000,0);
            p.execute();
            if (op == 000006) {
                need(p.c().R[7] == 01002 && !p.writes(), "RTT did not defer trace");
                p.execute(); // NOP
            }
            need(p.c().R[7] == 03000 && p.c().R[6] == 010000 && p.writes() == 2 &&
                 p.mem[0][010000/2] == (op == 000006 ? 01004 : 01002) &&
                 p.mem[0][010002/2] == 020, "missing or late trace");
        }

        // A real timeout reading vector 010 still takes 004, even under T.
        { Probe p; p.boot(); p.user(000010); p.mode(020);
          p.missing[0][010/2] = true;
          p.vector(false,4,02200,0);
          p.execute();
          need(!p.map && p.m_trap_vector == 4 && p.c().R[7] == 02200 &&
               p.c().R[6] == 07770 && p.writes() == 4, "fault during traced exception"); }

        stage = "FIS and exceptions";
        for (unsigned int op = 075000; op <= 075037; op++) {
            Probe p; p.boot(); p.user((uint16_t)op); p.vector(true, 010, 06076, 0600); p.execute();
            need(p.map && p.c().R[7] == 06076 && p.c().console_pc == 01002 && p.writes() == 0, "software FIS");
        }
        { Probe p; p.boot(true, 0200); p.user(075000); p.vector(false, 010, 02200, 0); p.execute();
          need(!p.map && p.c().R[7] == 02200 && p.writes() == 2, "SEL FIS disabled bit"); }
        const uint16_t ops[] = {0000100, 0004000, 0000077, 3, 4, 0104000, 0104400};
        const uint16_t vec[] = {4, 4, 010, 014, 020, 030, 034};
        for (unsigned int i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
            Probe p; p.boot(); p.user(ops[i]); p.vector(false, vec[i], 02200, 0); p.execute();
            need(!p.map && p.c().R[7] == 02200 && p.c().R[6] == 07774, "USER trap vector and frame");
        }
        stage = "fault during source addressing";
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
            need(p.c().R[1] == 06000 && p.c().R[7] == 02200, "fault decoded destination");
        }
        stage = "failed effective address";
        // All common-core consumers, including the ones that bypass
        // read_operand(). Each missing address word has an answered control.
        const uint16_t address_ops[] = {
            0000100, 0000300, 0004500, 0005000, 0005200, 0006700, 0106400, 0106700, 0010000, 0020000,
            0070000, 0071000, 0072000, 0073000, 0074000
        };
        const unsigned int modes[] = {3, 5, 6, 7, 7};
        for (uint16_t opcode : address_ops)
            for (unsigned int form = 0; form < 5; ++form)
                for (bool fault : {true, false}) {
                    Probe p; p.boot();
                    p.user((uint16_t)(opcode | (modes[form] << 3) | 2));
                    p.c().R[0] = 1; p.c().R[2] = 04000; p.c().R[5] = 012345;
                    p.c().PSW = 013; // N,V,C; SXT must not clear V on a bad address
                    p.c().R[7] = 02000;
                    p.mem[0][02000 / 2] = (uint16_t)(opcode | (modes[form] << 3) | 2);
                    p.mem[0][02002 / 2] = 6;
                    p.mem[0][04000 / 2] = p.mem[0][03776 / 2] = p.mem[0][04006 / 2] = 06000;
                    p.mem[0][06000 / 2] = 7;
                    p.vector(false, 4, 02200, 0);
                    const uint16_t bad = form == 0 ? 04000 : form == 1 ? 03776 :
                                         form == 4 ? 04006 : 02002;
                    p.missing[0][bad / 2] = fault;
                    p.events.clear(); p.execute();
                    if (fault) {
                        auto e = std::find_if(p.events.begin(), p.events.end(),
                            [bad](const Probe::Event &v) { return v.kind == 'R' && v.address == bad; });
                        need(e != p.events.end() && ++e != p.events.end() && e->kind == 'T' && e->address == 4,
                             "operand access after failed effective address");
                        const uint16_t top = 010000;
                        need(p.c().R[7] == 02200 && p.c().R[6] == top - 4 && p.writes() == 2,
                             "invalid address changed control flow or added a stack frame");
                        need(p.mem[0][(top - 2) / 2] == 013 &&
                             p.mem[0][(top - 4) / 2] == (form < 2 ? 02002 : 02004),
                             "invalid address changed saved PC or flags");
                        need(p.c().R[5] == 012345 && p.mem[0][06000 / 2] == 7,
                             "invalid address committed register or memory");
                    } else {
                        need(std::none_of(p.events.begin(), p.events.end(),
                             [](const Probe::Event &e) { return e.kind == 'T'; }), "answered control trapped");
                        if (opcode == 0000100 || opcode == 0004500)
                            need(p.c().R[7] == (form == 2 ? 04006 : 06000), "answered jump target");
                        if (opcode == 0004500)
                            need(p.c().R[5] == (form < 2 ? 02002 : 02004) &&
                                 p.mem[0][07776 / 2] == 012345, "answered JSR link");
                        if (opcode == 0006700)
                            need(p.mem[0][(form == 2 ? 04006 : 06000) / 2] == 0177777 &&
                                 p.c().PSW == 011, "answered SXT data or flags");
                    }
                }
        stage = "VM2 reserved 0065xx/0066xx";
        for (unsigned op = 006500; op < 006700; ++op) {
            Probe p; p.boot(); p.user((uint16_t)op);
            p.vector(false,010,02200,0);
            p.execute();
            need(p.events.size() == 6 && p.events[1].kind == 'T' && p.events[1].address == 010 &&
                 p.c().R[7] == 02200 && p.c().R[6] == 07774 && p.mem[0][07774/2] == 01002,
                 "reserved opcode accessed an operand or saved the wrong frame");
        }
        stage = "legacy MOV source timeout";
        for (bool fault : {false,true}) {
            Probe p; p.boot(); p.user(011414); // MOV (R4),(R4), DVK-3 KMD
            p.c().R[4] = 0160000;
            p.missing[0][0160000/2] = fault;
            p.vector(false,4,01070,0);
            need(p.execute() == (fault ? 82u : 39u), "legacy source timing");
            need(p.events[1].address == 0160000 && p.events[1].kind == 'R' &&
                 p.events[2].kind == (fault ? 'T' : 'W') && p.writes() == (fault ? 2u : 1u),
                 "legacy destination access after timeout");
        }
        stage = "RTI/RTT stack timeouts";
        for (uint16_t opcode : {000002, 000006})
            for (bool halt : {false, true})
                for (unsigned int fault = 0; fault < 3; ++fault) {
                    Probe p; p.boot(); p.user(opcode); if (halt) p.mode(0400);
                    // Fail a read only: USER's trap frame can reuse this RAM.
                    p.read_only_faults = true;
                    p.mem[halt][01000 / 2] = opcode;
                    p.c().R[6] = 04000;
                    p.mem[halt][04000 / 2] = 0162000;
                    p.mem[halt][04002 / 2] = halt ? 0 : 0600; // would switch map
                    if (fault) p.missing[halt][(fault == 1 ? 04000 : 04002) / 2] = true;
                    p.vector(halt, 4, 03000, halt ? 0600 : 0);
                    p.events.clear(); p.execute();
                    if (fault) {
                        const uint16_t bad = fault == 1 ? 04000 : 04002;
                        auto e = std::find_if(p.events.begin(), p.events.end(),
                            [bad](const Probe::Event &v) { return v.kind == 'R' && v.address == bad; });
                        need(e != p.events.end() && ++e != p.events.end() && e->kind == 'T' && e->address == 4,
                             "RTI/RTT continued after failed pop");
                        need(p.map == halt && p.c().R[7] == 03000, "failed return changed map");
                        // Keep the existing per-pop increment and a successfully read PC.
                        const uint16_t saved_pc = fault == 1 ? 01002 : 0162000;
                        if (halt) need(p.c().console_pc == saved_pc && p.c().console_psw == 0400,
                                       "failed console return published invalid PC or PSW");
                        else need(p.mem[0][(p.c().R[6] + 2) / 2] == 0 &&
                                  p.mem[0][p.c().R[6] / 2] == saved_pc, "failed USER return frame");
                    } else need(p.c().R[7] == 0162000 && p.c().R[6] == 04004 && p.map != halt,
                                "answered RTI/RTT return");
                }
        stage = "bus errors";
        for (unsigned int halt = 0; halt < 2; halt++) {
            Probe p; p.boot(); if (!halt) p.user();
            p.mem[halt][01000 / 2] = 005737; p.mem[halt][01002 / 2] = 06000; // TST @#6000
            p.missing[halt][06000 / 2] = true;
            p.vector(halt != 0, 4, 02200, halt ? 0600 : 0); p.execute();
            need(p.map == (halt != 0) && p.c().R[7] == 02200, "004 selected wrong map");
            need(p.c().R[6] == (halt ? 010000 : 07774), "004 frame");
            p.vector(true, 0174, 03000, 0600); p.missing[halt][02200 / 2] = true;
            // Save/restore the timeout latch before the first opcode fetch.
            pdp11core::saved_latches s; p.get_latches(s);
            need(s.vm2_timeout, "timeout latch absent from saved state");
            p.set_latches(s); p.execute();
            need(p.map && p.c().R[7] == 03000 && p.m_trap_vector == 0174, "double timeout 174");
            need(p.c().R[6] == (halt ? 010000 : 07774), "double timeout added another frame");
        }
        { Probe p; p.boot(); p.user(005737); p.mem[0][01002 / 2] = 06000;
          p.missing[0][06000 / 2] = p.missing[0][07774 / 2] = p.missing[0][07776 / 2] = true;
          p.vector(true, 0174, 03000, 0600); p.execute();
          need(!p.c().stop && p.c().R[7] == 03000 && p.c().R[6] == 07774, "double timeout on USER stack"); }

        { Probe p; p.boot(); p.user(3); // BPT entry itself has a bad stack.
          p.vector(false, 4, 02200, 0); p.vector(true, 0174, 03000, 0600);
          for (unsigned int a = 07770; a < 010000; a += 2) p.missing[0][a / 2] = true;
          p.execute(); need(p.map && !p.c().stop && p.c().R[7] == 03000 && p.c().R[6] == 07770, "timeout during interrupt entry"); }
        { Probe p; p.boot(); p.user(005737); p.mem[0][01002 / 2] = 06000;
          p.missing[0][06000 / 2] = true; p.vector(false, 4, 02200, 0);
          p.mem[0][02200 / 2] = 005737; p.mem[0][02202 / 2] = 06000;
          p.execute(); p.execute(); need(!p.map && p.m_trap_vector == 4 && p.c().R[6] == 07770, "successful opcode clears double-timeout latch"); }
        { Probe p; p.boot(); p.user(005737); p.mem[0][01002 / 2] = 06000;
          p.missing[0][06000 / 2] = p.missing[0][6 / 2] = true;
          p.vector(true, 0174, 03000, 0600); p.execute();
          need(p.map && p.c().R[7] == 03000 && p.c().R[6] == 07774, "timeout reading USER vector"); }

        stage = "unanswered IAKO";
        { Probe p; p.boot(); p.user(); p.virq_no_reply = true;
          p.vector(true, 0274, 02000, 0600); p.set_virq(true, 0);
          p.execute(); need(p.m_iako_count == 0, "VIRQ one-instruction delay");
          p.execute();
          need(p.map && p.c().R[7] == 02000 && p.full_psw() == 0600, "274 vector and map");
          need(p.c().R[6] == 07774 && p.mem[0][07776 / 2] == 0 && p.mem[0][07774 / 2] == 01002, "IAKO USER frame");
          need(p.c().console_pc == 01002 && p.c().console_psw == 0, "IAKO console shadows");
          need(p.writes() == 2 && p.m_iako_count == 1 && p.m_iako_timeouts == 1 && p.acknowledgements == 0, "IAKO timeout must not acknowledge a device");
          p.mem[1][02000 / 2] = p.mem[1][02002 / 2] = p.mem[1][02004 / 2] = 0000240;
          p.execute(); p.execute(); p.execute();
          need(p.m_iako_count == 1 && p.c().R[6] == 07774, "negative: repeated entry while masked in HALT");
          // Synthetic firmware dispatches the saved frame to a USER RTI.
          p.set_virq(false, 0); p.c().console_pc = 04000; p.c().console_psw = 0;
          p.mem[1][02006 / 2] = 016; p.mem[0][04000 / 2] = 2;
          p.execute(); p.execute();
          need(!p.map && p.c().R[7] == 01002 && p.c().R[6] == 010000, "RTI must remove the original frame only");
          p.execute(); need(p.m_iako_count == 1, "negative: spurious re-entry after RTI"); }
        { Probe p; p.boot(); p.user(1); p.virq_no_reply = true; p.mode(0200);
          p.vector(true, 0274, 02000, 0600); p.set_virq(true, 01234);
          p.execute(); p.execute(); need(p.m_iako_count == 0, "VIRQ mask");
          pdp11core::saved_latches s; p.get_latches(s); p.set_virq(false, 0); p.set_latches(s);
          p.mode(0); p.execute(); need(p.m_iako_timeouts == 1, "held VIRQ after unmask/restore without a new edge"); }
        { Probe p; p.boot(); p.user(); p.vector(false, 0, 03000, 0); p.set_virq(true, 0);
          p.execute(); p.execute();
          need(!p.map && p.c().R[7] == 03000 && p.acknowledgements == 1 && p.m_iako_timeouts == 0, "answered vector zero"); }
        stage = "INIT and restart";
        { Probe p; p.boot(); p.user(5); p.c().R[0] = 012345; p.mem[0][04000 / 2] = 065432;
          p.execute(); need(p.inits == 1 && p.c().R[0] == 012345 && p.mem[0][04000 / 2] == 065432 && !p.map, "RESET must only generate INIT");
          p.reset(); need(p.map && p.c().R[7] == 01000 && p.full_psw() == 0600 && p.mem[0][04000 / 2] == 065432, "hardware restart"); }
    } catch (const std::exception &e) {
        message = std::string(stage) + ": " + e.what(); return false;
    }
    return true;
}
} // namespace vm2_checks
