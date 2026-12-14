// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Synchronous VM2 transfers on a single-responder bus.

#include "k1801vm1.h"

namespace {
using Timing = Vm1BusTiming;
const unsigned CLC = Timing::TICKS_PER_CLOCK;
}

void k1801vm1::live_advance(unsigned offset)
{
    const uint64_t at = m_timing->m_start + offset;
    if (at <= live.origin) return;
    const unsigned offset_clc = (unsigned)((at - live.origin) / CLC);
    if (offset_clc > live.clocked) {
        im->dm->clock_to(this, offset_clc);
        live.clocked = offset_clc;
    }
}

// SYNC selects the responder. The CPU samples the stabilized state after
// clocking through the data edge. A simultaneous RAM latch takes old data.
unsigned k1801vm1::live_cycle(unsigned address, unsigned width, bool write, unsigned value,
                             bool continuation, unsigned role, bool speculative)
{
    auto &p = live.plan;
    const bool halt = i_halt_mode.value != 0;
    live_advance(continuation ? p.strobe : p.sync);
    const auto sel = mm->select_bus(address, write);
    AddressableDevice *d = sel.device;
    const bool byte = width == 8 || ((address & 1) && d && d->byte_wide());
    // Only VA bit zero is ignored by word memory. An even VA can map
    // to an odd register index (e.g. 161036 -> PPI[3]).
    const unsigned offset = byte ? sel.offset : sel.offset - (address & 1);
    if (m_bus_observer && !(speculative && sel.timeout))
        m_bus_observer->bus_address(address, write, width, continuation, !sel.timeout);

    Timing::Vm2Cycle cycle;
    if (sel.timeout) {
        // A missing speculative word can be discarded. Charge the timeout
        // only if execution actually demands that word.
        const unsigned end = p.strobe + (speculative ? 4 : Timing::VM2_BUS_TIMEOUT) * CLC;
        cycle = {p.strobe, end, end, end};
    } else {
        const unsigned flags = (width == 8 ? WaitSource::WAIT_BYTE : 0)
                             | (continuation ? WaitSource::WAIT_RMW : 0);
        cycle = m_timing->cycle_vm2(p.strobe, write ? Timing::K_WRITE : Timing::K_READ,
                                    d ? d->bus_reply : nullptr, wait_of(d), address, flags,
                                    live.clocked - (unsigned)((m_timing->m_now - live.origin) / CLC));
        // Initial static fetch is already releasing at the epoch of A+2.
        if (!p.strobe && !live.origin && !cycle.data) cycle.release = 0;
    }
    live_advance(cycle.data);
    p.t = cycle.release;
    if (write) {
        if (d) {
            if (byte) d->set_value(offset, value & 255);
            else d->set_value_word(offset, value);
            ++m_bus_writes;
        }
    } else {
        value = !d ? 0xffff : byte ? d->get_value(offset) & 255 : d->get_value_word(offset) & 0xffff;
        if (d) ++m_bus_reads;
    }
    if (m_bus_observer && !(speculative && sel.timeout))
        m_bus_observer->bus_complete(address, write, width, value, !sel.timeout);
    if (bus_sink) {
        const uint64_t t = m_timing->m_start;
        bus_sink->event({t+p.sync, t+p.strobe, t+cycle.data, t+cycle.poll, t+cycle.release,
                         address, width, value, role, write, continuation, halt, sel.timeout});
    }
    mm->last_device = d;
    mm->no_device = sel.timeout;
    if (sel.timeout && !speculative) {
        note_timeout(address);
        live_fault();
    }
    return value;
}

k1801vm1::Fetch k1801vm1::live_fetch(unsigned address, unsigned role)
{
    Fetch f;
    f.valid = true;
    f.address = address;
    f.halt = i_halt_mode.value != 0;
    f.word = live_cycle(address, 16, false, 0, false, role, true);
    f.timeout = mm->no_device;
    mm->no_device = false;
    return f;
}

void k1801vm1::live_begin(unsigned form)
{
    live.plan.begin(*m_timing, form);
    live.count = live.repeat = 0;
    // In the byte forms the microprogram reads the immediate twice.
    // These are two real strobes at the same VA, not two extension words.
    if (form >= 6*256 && form < 11*256 && ((form >> 4) & 15) == 5)
        live.repeat = 1;
    if ((form >= 7*256 && form < 9*256 && (form & 15) == 5) ||
        form == Timing::F2_SINGLE + 21*16 + 5 || form == Timing::F2_SINGLE + 26*16 + 5) {
        unsigned words = 0;
        for (unsigned j = 0; j < live.plan.n; ++j)
            if (live.plan.steps[j].role == Timing::R_STREAM) ++words;
        if (words >= 2) live.repeat |= 1u << (words-2);
    }
    live.next = (live.pc + 2) & 0xffff;
    m_opcode.valid = false;
}

void k1801vm1::live_fault()
{
    // Keep every completed strobe, drain the failed one, drop the remainder.
    // The following pushes (USER) or console vector start a fresh chain.
    auto &b = *m_timing;
    live_advance(live.plan.t);
    b.restart_vm2(b.m_start + live.plan.t);
    live_begin(Timing::F2_COUNT);
    live.fault = true;
}

void k1801vm1::live_trap(unsigned vector)
{
    if (!live.decoded || live.fault || vector == pdp11core::TRAP_HALT ||
        live.plan.form == Timing::F2_TRAP) return;
    if (!live.plan.n) {
        // Reserved instruction, including an illegal register JMP/JSR.
        live_begin(Timing::F2_TRAP);
    } else {
        // Trace trap follows the executed instruction. Finish the stream
        // before the stack frame, retaining the release and the ALU tail.
        if (live_tail()) live_begin(Timing::F2_INTERRUPT);
    }
}

void k1801vm1::live_stream(const Fetch &f)
{
    const bool repeat = live.repeat & (1u << live.count);
    live.stream[live.count++] = f;
    if (!repeat) live.next = (f.address + 2) & 0xffff;
}

void k1801vm1::live_internal()
{
    auto &p = live.plan;
    p.issue(*m_timing);
    p.internal(core->m_last_iako_timeout);
    if (p.form == Timing::F2_INTERRUPT_VIRQ && p.i != 0) {
        live_advance(p.t);
        if (bus_sink) {
            const uint64_t t = m_timing->m_start;
            bus_sink->event({t+p.sync, t+p.strobe, t+p.t, t+p.t, t+p.t,
                             0, 0, 0, Timing::R_NONE, false, false, false, core->m_last_iako_timeout});
        }
    }
    p.retire(0, 0);
}

void k1801vm1::live_retire(unsigned address)
{
    auto &p = live.plan;
    const unsigned gap = p.retire(address, m_opcode.address);
    if (gap) {
        p.sync = p.t + gap * CLC;
        p.strobe = p.sync + CLC;
        m_opcode = live_fetch(address, Timing::R_PREFETCH);
    }
}

// Materialize the stream steps that precede the next requested operand.
// A literal of the destination can precede the source DATI. Hold it until
// decode_operand asks for it. Never replay a port read to recover its value.
void k1801vm1::live_prefix(bool finish, bool one_word)
{
    auto &p = live.plan;
    while (p.i < p.n) {
        const auto s = p.step();
        if (s.role == Timing::R_DATA) break;
        if (s.role == Timing::R_NONE) {
            live_internal();
            continue;
        }
        // A terminal prefetch needs the final PC (branch, RTI, START...).
        if (!finish && s.role == Timing::R_PREFETCH && p.i + 1 == p.n) break;
        const unsigned a = s.role == Timing::R_PREFETCH && p.i + 1 == p.n
                         ? core->get_pc() : live.next;
        p.issue(*m_timing);
        Fetch f = live_fetch(a, s.role);
        if (s.role == Timing::R_STREAM) live_stream(f);
        else m_opcode = f;
        live_retire(a);
        if (one_word && s.role == Timing::R_STREAM && live.next != a) break;
    }
}

unsigned k1801vm1::live_access(unsigned address, unsigned width, bool write, unsigned value,
                              bool stream, bool continuation)
{
    auto &b = *m_timing;
    auto &p = live.plan;
    mm->no_device = false;
    if (stream && !live.decoded) {
        live.decoded = true;
        live.pc = address;
        Fetch op = m_opcode;
        const bool refetch = (b.m_flags2 & Timing::F2_REFETCH) != 0;
        if (refetch) {
            // The late collision is detected after the first A+2. Read
            // the new opcode before choosing its form, then repeat A+2.
            p.begin(b, Timing::F2_DOUBLE);
            p.issue(b);
            live_fetch((address + 2) & 0xffff, Timing::R_PREFETCH);
            p.sync = p.t + Timing::VM2_REFETCH_GAP * CLC;
            p.strobe = p.sync + CLC;
            op = live_fetch(address, Timing::R_STREAM);
        } else if (!op.valid || op.address != address || op.halt != (i_halt_mode.value != 0)) {
            // At power-on the epoch is the first ROM fetch, before A+2.
            // A pipeline flushed by WAIT or an exception must refill.
            p.sync = b.m_now ? 3 * CLC : 0;
            p.strobe = b.m_now ? 4 * CLC : 0;
            op = live_fetch(address, Timing::R_STREAM);
            b.restart_vm2(b.m_start + p.t);
            p.t = 0;
        }
        if (op.timeout) {
            p.t += Timing::VM2_BUS_TIMEOUT * CLC;
            mm->no_device = true;
            note_timeout(address);
            live_fault();
            return 0xffff;
        }
        const unsigned release = p.t;
        const uint16_t w = vm2_console_form((uint16_t)op.word);
        live_begin(w == 0 ? (unsigned)Timing::F2_COUNT : Timing::form2_of(w, false, false));
        if (refetch && !p.n) p.t = release;
        if (refetch && p.n) {
            p.sync = release + Timing::VM2_REFETCH_GAP2 * CLC;
            p.strobe = p.sync + CLC;
            Fetch f = live_fetch(live.next, p.step().role);
            if (p.step().role == Timing::R_STREAM) live_stream(f);
            else m_opcode = f;
            live_retire(f.address);
        }
        return op.word;
    }

    // check_interrupts has not returned yet. Both IRQ templates share
    // the prefix through the second push, before IAKO is known.
    if (!p.n && write && (!live.decoded || live.fault))
        live_begin(core->m_last_iako ? Timing::F2_INTERRUPT_VIRQ : Timing::F2_INTERRUPT);
    if (core->m_last_iako && p.form == Timing::F2_INTERRUPT) {
        p.form = Timing::F2_INTERRUPT_VIRQ;
        p.n = Timing::steps2_of(p.form, &p.steps);
    }

    // An immediate destination of a modifying instruction has both a
    // stream read and a real DATIO. Only its DIN supplies the operand.
    if (stream && (p.form & 15) == 5 && p.n >= 2 && p.steps[p.n-2].kind == Timing::K_RMW) {
        const unsigned src = p.form < Timing::F2_SINGLE ? (p.form >> 4) & 15 : 0;
        const unsigned bytes = (src == 5 || src == 7 || src >= 12) ? 4 : 2;
        if (address == ((live.pc + bytes) & 0xffff)) {
            stream = false;
            if ((core->m_last_command & 0100000) && (core->m_last_command >> 12) != 016) width = 8;
        }
    }
    if (!continuation) {
        bool queued = false;
        if (stream)
            for (unsigned j = 0; j < live.count; ++j)
                if (live.stream[j].valid && live.stream[j].address == address) queued = true;
        if (!queued) live_prefix(false, stream);
    }
    if (stream) {
        for (unsigned j = live.count; j > 0; --j) {
            Fetch &f = live.stream[j-1];
            if (!f.valid || f.address != address) continue;
            f.valid = false;
            if (f.timeout) {
                p.t += Timing::VM2_BUS_TIMEOUT * CLC;
                mm->no_device = true;
                note_timeout(address);
                live_fault();
            }
            return f.word;
        }
    }
    if (p.i >= p.n || p.step().role != Timing::R_DATA) {
        // Console entry and forms without a template: serialize actual
        // strobes. The legacy estimate below is a floor, not another delay.
        live.standalone = true;
        p.sync = p.t + 3 * CLC;
        p.strobe = p.sync + (write ? 5 : 1) * CLC;
        return live_cycle(address, width, write, value, continuation, Timing::R_DATA);
    }

    const auto s = p.step();
    if (continuation && s.kind == Timing::K_RMW) p.strobe = p.t + s.r2w * CLC;
    else p.issue(b);
    const unsigned data = live_cycle(address, width, write, value, continuation, Timing::R_DATA);
    if (!mm->no_device && (s.kind != Timing::K_RMW || write)) live_retire(address);
    return data;
}

bool k1801vm1::live_tail()
{
    auto &p = live.plan;
    if (!p.n || live.standalone) return false;
    // Branches have no operand cycles. The two DIV templates have
    // identical prefixes through the operand, then different tails.
    const uint16_t w = core->m_last_command;
    if (p.form == Timing::F2_BR_NOT || p.form == Timing::F2_SOB_NOT ||
        (p.form >= Timing::F2_EIS + 16 && p.form < Timing::F2_EIS + 32)) {
        p.form = Timing::form2_of(w, core->m_last_taken, core->m_last_div_v);
        p.n = Timing::steps2_of(p.form, &p.steps);
    }
    live_prefix(true);
    if (p.i != p.n) return false;
    const unsigned extra = p.form < Timing::F2_INTERRUPT && live.decoded && (w & 0176000) == 0072000
                         ? core->m_last_shift * Timing::VM2_SHIFT_CLOCKS : 0;
    p.finish(*m_timing, extra);
    return true;
}

unsigned k1801vm1::finish_live(unsigned legacy)
{
    auto &b = *m_timing;
    auto &p = live.plan;
    if (live_tail()) return (unsigned)((b.m_now - live.origin) / CLC);

    if (live.decoded && !m_halt_before && i_halt_mode.value != 0) {
        const uint16_t w = core->m_last_command;
        if (!w) legacy = VM2_HALT_ENTRY;
        else if ((w & 0177740) == 0075000) legacy = VM2_FIS_ENTRY;
    }
    if (live.init) {
        im->dm->clock_to(this, legacy);
        i_init.change(0);
    }
    if (live.decoded || live.fault || p.t) {
        const uint64_t end = b.m_start + p.t;
        if (end > live.origin + legacy * CLC) legacy = (unsigned)((end - live.origin) / CLC);
    }
    m_opcode.valid = false;
    b.discard();
    b.drop_refetch();
    b.idle(legacy);
    return legacy;
}
