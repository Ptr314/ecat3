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
    // A later prefetch in the same form replaces this one (e.g. taken
    // branch). Only such discarded words can release early without RPLY.
    if (sel.timeout && role == Timing::R_PREFETCH) {
        for (unsigned j = p.i + 1; j < p.n; ++j)
            if (p.steps[j].role == Timing::R_PREFETCH) speculative = true;
    }
    if (m_bus_observer && !(speculative && sel.timeout))
        m_bus_observer->bus_address(address, write, width, continuation, !sel.timeout);

    Timing::Vm2Cycle cycle;
    if (sel.timeout) {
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
    if (live.init_edge) live_init_to(cycle.data);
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
    // A remaining PC push after a failed PSW is outside any template.
    // Drain it even on success: the next entry (004 or 174) needs the
    // actual release and the bus gap after DOUT.
    const bool residual_push = live.fault && !p.n && write;
    if (residual_push || (sel.timeout && role != Timing::R_PREFETCH)) {
        if (sel.timeout) note_timeout(address);
        live_fault();
        if (write) m_timing->m_kind2 = Timing::K_WRITE;
    }
    return value;
}

k1801vm1::Fetch k1801vm1::live_fetch(unsigned address, unsigned role)
{
    Fetch f;
    f.valid = true;
    f.address = address;
    f.halt = i_halt_mode.value != 0;
    f.word = live_cycle(address, 16, false, 0, false, role);
    f.timeout = mm->no_device;
    if (role == Timing::R_PREFETCH) mm->no_device = false;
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

void K1801VM1Core::on_fis_entry()
{
    if (emulator_device->m_bus_sync) emulator_device->live_console_entry(true);
}

void k1801vm1::live_read_sel(unsigned gap, unsigned width)
{
    const unsigned sel = live.plan.t + gap * CLC;
    live_advance(sel);
    live.plan.t = sel + width * CLC;
    if (bus_sink) {
        const uint64_t at = m_timing->m_start + sel;
        bus_sink->event({at, at, at, at, at + width * CLC, 0, 0, core->halt_sel,
                         Timing::R_NONE, false, false, i_halt_mode.value != 0, false});
    }
}

// INIT can rise before or after the A+2 data edge, and even fall
// during an unanswered DIN. Clock each interval at the old level.
void k1801vm1::live_init_to(unsigned offset)
{
    while (live.init_edge && live.init_edge <= offset) {
        live_advance(live.init_edge);
        const bool active = !i_init.value;
        i_init.change(active);
        live.init_edge = active ? live.init_edge + 104 * CLC : 0;
    }
}

void k1801vm1::live_discard_fetch()
{
    // Discard A+2 in the original map. After a late
    // collision p.t holds the release of the reread opcode.
    auto &p = live.plan;
    p.sync = p.t ? p.t + Timing::VM2_REFETCH_GAP2 * CLC : m_timing->serial_sync_vm2();
    p.strobe = p.sync + CLC;
    const bool reset = p.form == Timing::F2_RESET;
    if (reset) live.init_edge = p.strobe + 2 * CLC;
    // No target fetch supersedes this DIN. Wait out the whole reply
    // window, but never consume the word or its timeout.
    live_fetch(live.next, Timing::R_PREFETCH);
    if (reset) {
        // cpu11: 1034 CLC between the early and refill SYNCs.
        // Leave the usual 3 CLC setup to the next instruction.
        const unsigned ready = p.sync + (1034 - 3) * CLC;
        if (p.t < ready) p.t = ready;
        live_init_to(p.t);
    }
}

void k1801vm1::live_console_entry(bool fis)
{
    live_discard_fetch();
    // cpu11: unaddressed DIN, then a second SEL read for software FIS.
    live_read_sel(3, 3);
    if (fis) live_read_sel(14, 4);
    live.console_entry = true;
}

void k1801vm1::live_trap(unsigned vector)
{
    if (live.fault) {
        // The decoder completes the old pair even if its first word
        // timed out. Only the trap notification starts the new frame.
        if (vector == PDP11::V_BUS_ERROR && !i_halt_mode.value) {
            live.standalone = false;
            live_begin(Timing::F2_INTERRUPT);
        }
        return;
    }
    if (!live.decoded || live.plan.form == Timing::F2_TRAP) return;
    if (vector == pdp11core::TRAP_HALT) {
        // HALT opcode only. Before the map switches, the VM2 discards
        // A+2 (including a missing reply), then reads SEL without SYNC.
        // Without SEL the ordinary stack trap supplies its own A+2.
        if (core->m_last_command || !(core->sel_present || core->halt_sel)) return;
        live_console_entry(false);
        return;
    }
    if (live.plan.form == Timing::F2_RESET && core->m_trace_cycles) {
        // SEL starts one CLC before the refill that T replaces.
        live_trace_sel(2, 4);
    } else if (!live.plan.n) {
        // Reserved instruction, including an illegal register JMP/JSR.
        // The empty form still holds the reread opcode's release. Start
        // the trap's A+2 there, just as for a directly decoded BPT.
        const unsigned release = live.plan.t;
        live_begin(Timing::F2_TRAP);
        if (m_timing->m_flags2 & Timing::F2_REFETCH) {
            live.plan.t = release;
            live_repeat_fetch();
        }
    } else {
        // Trace trap follows the executed instruction. Finish the stream
        // before the stack frame, retaining the release and the ALU tail.
        if (live_tail()) live_begin(Timing::F2_INTERRUPT);
    }
}

void k1801vm1::live_stream(const Fetch &f)
{
    const bool repeat = live.repeat & (1u << live.count);
    Fetch &slot = live.stream[live.count++];
    // Refetch can stop between the two DINs. Count both strobes, but
    // only the last one makes the literal available to the decoder.
    if (repeat) {
        slot.valid = false;
        return;
    }
    slot = f;
    live.next = (f.address + 2) & 0xffff;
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
        // Defer a (PC) destination reread until the trace decision.
        // A source reread is mandatory even for MOV (PC),Rn.
        if (p.pc_dread && p.i == p.n) {
            p.reread = true;
            m_opcode.address = address;
        }
        if (!p.reread) m_opcode = live_fetch(address, Timing::R_PREFETCH);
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
        if (mm->no_device) return; // live_fault discarded this form
        if (s.role == Timing::R_STREAM) live_stream(f);
        else m_opcode = f;
        live_retire(a);
        if (one_word && s.role == Timing::R_STREAM && live.next != a) break;
    }
}

// Repeat A+2 from the release of the reread opcode, even if the
// microprogram has to resolve a branch before we can time this DIN.
void k1801vm1::live_repeat_fetch()
{
    auto &p = live.plan;
    p.sync = p.t + Timing::VM2_REFETCH_GAP2 * CLC;
    p.strobe = p.sync + CLC;
    Fetch f = live_fetch(live.next, p.step().role);
    if (mm->no_device) return;
    if (p.step().role == Timing::R_STREAM) live_stream(f);
    else m_opcode = f;
    live_retire(f.address);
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
            live_cycle((address + 2) & 0xffff, 16, false, 0, false, Timing::R_PREFETCH, true);
            p.sync = p.t + Timing::VM2_REFETCH_GAP * CLC;
            p.strobe = p.sync + CLC;
            op = live_fetch(address, Timing::R_STREAM);
            if (op.timeout) return 0xffff;
        } else if (!op.valid || op.address != address || op.halt != (i_halt_mode.value != 0)) {
            // At power-on the epoch is the first ROM fetch, before A+2.
            // A pipeline flushed by WAIT or an exception must refill.
            p.sync = b.m_now ? b.serial_sync_vm2() : 0;
            p.strobe = b.m_now ? p.sync + CLC : 0;
            op = live_fetch(address, Timing::R_STREAM);
            if (op.timeout) return 0xffff;
            b.restart_vm2(b.m_start + p.t);
            p.t = 0;
        } else if (op.timeout) {
            // The prefetch already held the bus until DIN + timeout.
            // Deliver 004 on consumption, after any overlapping ALU tail.
            p.t = (unsigned)(b.m_now - b.m_start);
            mm->no_device = true;
            note_timeout(address);
            live_fault();
            return 0xffff;
        }
        const unsigned release = p.t;
        // In USER the console codes are reserved. Leave their form empty
        // until live_trap selects F2_TRAP, before any repeated A+2.
        const uint16_t w = op.halt ? vm2_console_form((uint16_t)op.word) : (uint16_t)op.word;
        live_begin(w == 0 ? (unsigned)Timing::F2_COUNT : Timing::form2_of(w, false, false));
        if (refetch) {
            p.t = release;
            // BR/SOB have no operands. Only live_tail knows whether
            // a target fetch will supersede the unanswered A+2.
            if (p.n && p.form != Timing::F2_BR_NOT && p.form != Timing::F2_SOB_NOT) {
                live_repeat_fetch();
                if (mm->no_device) return 0xffff;
            }
        }
        return op.word;
    }

    // check_interrupts has not returned yet. Both IRQ templates share
    // the prefix through the second push, before IAKO is known.
    if (!p.n && write && !live.decoded && !live.fault)
        live_begin(core->m_last_iako ? Timing::F2_INTERRUPT_VIRQ : Timing::F2_INTERRUPT);
    if (core->m_last_iako && !live.fault && p.form == Timing::F2_INTERRUPT) {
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
        if (mm->no_device) return 0xffff;
    }
    if (stream) {
        for (unsigned j = live.count; j > 0; --j) {
            Fetch &f = live.stream[j-1];
            if (!f.valid || f.address != address) continue;
            f.valid = false;
            return f.word;
        }
    }
    if (p.i >= p.n || p.step().role != Timing::R_DATA) {
        // Console entry and forms without a template: serialize actual
        // strobes. The legacy estimate below is a floor, not another delay.
        // cpu11 HALT/FIS: final SEL release to vector SYNC, then DIN
        // release to the second SYNC. External requests have no opcode.
        const unsigned gap = live.console_entry && !live.fault ? (live.standalone ? 9 : 13) : 3;
        live.standalone = true;
        p.sync = p.t ? p.t + gap * CLC : b.serial_sync_vm2();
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

bool K1801VM1Core::trace_jsr_link() const
{
    // cpu11: only the first delayed DOUT poll leaves the link in PC
    // for the trace frame. Immediate and later replies save the target.
    const auto &p = emulator_device->live.plan;
    return emulator_device->m_bus_sync && p.t - p.strobe == 5*CLC;
}

// A T trap can take the place of the final opcode fetch.
// Keep earlier stream cycles even if they happen to read the same VA.
bool k1801vm1::live_trace_transfer()
{
    auto &p = live.plan;
    const unsigned f = p.form;
    const bool pc = (f < Timing::F2_EIS && (f & 15) == 1) || f == Timing::F2_XOR + 1;
    // A double operand with a register destination still fetches the
    // sequential word after the source. Only PC has a separate target.
    if (f < Timing::F2_SINGLE && (f & 15) == 0) live_prefix(true);
    if (p.after_src && (p.i == p.n || pc) && !p.reread) {
        live_trace_sel(3, 3); // the source fetch has already completed
        return true;
    }
    const unsigned shift = (core->m_last_command & 0176000) == 0072000
                         ? core->m_last_shift * Timing::VM2_SHIFT_CLOCKS : 0;
    // A (PC) destination reread already has a SYNC from live_retire.
    // A final operand can also be a literal (TST #n, MUL #n,Rn).
    const bool pending = f < Timing::F2_JMP && p.i && p.i+1 == p.n &&
        p.steps[p.i-1].role != Timing::R_PREFETCH && p.step().role == Timing::R_PREFETCH;
    if (pending || p.reread) {
        const bool read = p.steps[p.i-1].kind == Timing::K_READ;
        if (pending) p.issue(*m_timing);
        // cpu11 starts SEL one CLC before SYNC after DIN, at SYNC after DOUT/DATIO.
        const unsigned gap = (p.sync - p.t) / CLC + shift;
        live_trace_sel(read ? gap-1 : gap, read ? 4 : 3);
        return true;
    }
    if (f < Timing::F2_JMP) {
        if (p.n == 1) live_prefix(true);
        if (p.i == p.n) {
            // The sequential fetch already ran. cpu11 starts SEL two
            // clocks past the ALU tail after DIN, three after DOUT.
            // Register-only forms overlap the tail with A+2, starting
            // from the earliest possible DIN release (strobe + 4).
            const auto last = p.steps[p.i-1];
            const unsigned tail = Timing::tail2_of(f) + shift;
            if (last.role == Timing::R_DATA) {
                const bool read = last.kind == Timing::K_READ;
                live_trace_sel(tail + (read ? 2 : 3), read ? 4 : 3);
            } else {
                const unsigned duration = (p.t - p.strobe) / CLC;
                const unsigned ready = tail + 6;
                if (duration + 3 < ready) live_trace_sel(ready - duration, 4);
                else live_trace_sel(3, 3);
            }
            return true;
        }
    }
    const bool cc = f == Timing::F2_CC_CLEAR || f == Timing::F2_CC_SET;
    const bool branch = f == Timing::F2_BR_TAKEN || f == Timing::F2_BR_NOT;
    const bool sob = f == Timing::F2_SOB_TAKEN || f == Timing::F2_SOB_NOT;
    if (!cc && !branch && !sob && !pc && f != Timing::F2_MARK &&
        !(f >= Timing::F2_JMP && f <= Timing::F2_RTI)) return false;

    // A single prefetch (NOP, untaken branch) is still A+2. With
    // a resolved transfer leave only the target pending.
    live_prefix(p.n == 1);
    if (!p.i || (p.n > 1 && (p.i+1 != p.n || p.step().role != Timing::R_PREFETCH))) return false;

    // cpu11 intervals from the last DIN/DOUT release. For a short
    // prefetch the ALU may still be busy when the bus becomes free.
    const unsigned duration = (p.t - p.strobe) / CLC;
    unsigned gap = 3, width = 3;
    if (f >= Timing::F2_JSR && f < Timing::F2_RTS) {
        gap = duration == 3 ? 5 : 4;
        width = duration == 3 ? 4 : 3;
    } else if (f >= Timing::F2_JMP && f < Timing::F2_JSR) {
        const unsigned mode = (f - Timing::F2_JMP) >> 1;
        gap = mode == 1 || mode == 2 || mode == 4 ? (duration == 4 ? 12 : 10) : 14;
        width = 4;
    } else if (f == Timing::F2_RTI) {
        gap = 14;
        width = 4;
    } else if (p.steps[p.i-1].role == Timing::R_DATA || f == Timing::F2_MARK) {
        gap = 6;
        width = 4;
    } else if (cc || sob) {
        const unsigned ready = sob ? 14 : 10;
        if (duration + 3 < ready) {
            gap = ready - duration;
            width = 4;
        }
    }
    live_trace_sel(gap, width);
    return true;
}

void k1801vm1::live_trace_sel(unsigned gap, unsigned width)
{
    auto &p = live.plan;
    const unsigned release = p.t;
    live_begin(Timing::F2_INTERRUPT);
    p.t = release;
    live_read_sel(gap, width);
    p.retire(0, 0); // resume at the first stack SYNC, 9 CLC after SEL
}

bool k1801vm1::live_tail()
{
    auto &p = live.plan;
    if (!p.n || live.standalone) return false;
    // Branches have no operand cycles. The two DIV templates have
    // identical prefixes through the operand, then different tails.
    const uint16_t w = core->m_last_command;
    const bool branch = p.form == Timing::F2_BR_NOT || p.form == Timing::F2_SOB_NOT;
    if (branch || (p.form >= Timing::F2_EIS + 16 && p.form < Timing::F2_EIS + 32)) {
        p.form = Timing::form2_of(w, core->m_last_taken, core->m_last_div_v);
        p.n = Timing::steps2_of(p.form, &p.steps);
        if (branch && (m_timing->m_flags2 & Timing::F2_REFETCH)) live_repeat_fetch();
    }
    if (core->m_trace_cycles && live_trace_transfer()) return false; // already in F2_INTERRUPT
    if (p.reread)
        m_opcode = live_fetch(m_opcode.address, Timing::R_PREFETCH);
    live_prefix(true);
    // HALT RSEL borrows MOV (R0),R0. The core takes SEL directly from
    // the board, so no operand callback retires the final read. Use the
    // batch path's zero-wait reply, keeping A+2 (including a timeout).
    if (w == 000020 && m_halt_before && p.form < Timing::F2_SINGLE && p.i < p.n) {
        p.issue(*m_timing);
        const auto sel = m_timing->cycle_vm2(p.strobe, Timing::K_READ, nullptr, nullptr, 0);
        live_advance(sel.data);
        p.t = sel.release;
        if (bus_sink) {
            const uint64_t t = m_timing->m_start;
            bus_sink->event({t+p.sync, t+p.strobe, t+sel.data, t+sel.poll, t+p.t,
                             0, 0, core->una_value, Timing::R_NONE, false, false, true, false});
        }
        p.retire(0, 0);
    }
    if (!p.n || p.i != p.n) return false;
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
    if (p.form == Timing::F2_WAIT) {
        // Keep the WAIT entry estimate as a floor, including one DATI.
        const unsigned fetch = core->legacy_fetch_clocks();
        if (live.clocked > fetch) legacy += live.clocked - fetch;
        live_discard_fetch();
    } else if (p.form == Timing::F2_RESET) legacy = 0; // ready time already in p.t
    if (live.decoded || live.fault || p.t) {
        const uint64_t end = b.m_start + p.t;
        if (end > live.origin + legacy * CLC) legacy = (unsigned)((end - live.origin) / CLC);
    }
    m_opcode.valid = false;
    b.discard();
    b.drop_refetch();
    // A fault during trace entry can reach this fallback after the
    // instruction itself has already advanced m_now.
    const unsigned elapsed = (unsigned)((b.m_now - live.origin) / CLC);
    if (elapsed >= legacy) return elapsed;
    b.idle(legacy - elapsed);
    return legacy;
}
