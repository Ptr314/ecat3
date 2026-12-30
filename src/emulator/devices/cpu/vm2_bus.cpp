// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Synchronous VM2 bus transfers and instruction timing.

#include "k1801vm1.h"
#include <algorithm>

namespace {
using Timing = Vm1BusTiming;
const unsigned CLC = Timing::TICKS_PER_CLOCK;

// cpu11 priority test, relative to the current instruction's bus epoch.
// Zero means no test at this step. DIN itself is a valid sampling edge.
unsigned priority_edge(const Timing::Vm2Plan &p, unsigned role, uint16_t op, unsigned shift)
{
    const unsigned f = p.form;
    const bool first = !p.i;
    const bool last = p.i+1 == p.n;
    const bool mtps = f >= Timing::F2_SINGLE + 26*16 && f < Timing::F2_SINGLE + 27*16;
    if (first && (f == Timing::F2_BR_TAKEN || f == Timing::F2_BR_NOT))
        return p.strobe;
    // MARK tests priority at IA46, one address cycle later than SOB.
    if (first && f == Timing::F2_MARK)
        return p.strobe + (p.after_write ? 14 : 16)*CLC;
    if (first && (f == Timing::F2_SOB_TAKEN || f == Timing::F2_SOB_NOT ||
                  f == Timing::F2_RTS))
        return p.strobe + (p.after_write ? 6 : 8)*CLC;

    if (role == Timing::R_PREFETCH) {
        unsigned delay;
        if (first && ((last && (f < Timing::F2_JMP ||
            f == Timing::F2_CC_CLEAR || f == Timing::F2_CC_SET)) ||
            ((f < Timing::F2_EIS || f == Timing::F2_XOR+1) && (f & 15) == 1 &&
             (f >= Timing::F2_SINGLE || ((f >> 4) & 15) < 2)))) {
            delay = Timing::tail2_of(f);
            if ((op & 0176000) == 0072000) delay += shift * Timing::VM2_SHIFT_CLOCKS;
        } else if (!first && f < Timing::F2_SINGLE && (f & 15) < 2 && (last || p.i+2 == p.n)) {
            // The source extension or DATI precedes the sequential fetch.
            return p.strobe;
        } else if ((p.i+2 == p.n || (p.i+3 == p.n && p.steps[p.i+2].role == Timing::R_PREFETCH)) &&
                   f < Timing::F2_JMP && !mtps &&
                   p.steps[p.i+1].role == Timing::R_DATA && !p.pc_src &&
                   !p.pc_restart && !(f >= Timing::F2_EIS && f < Timing::F2_XOR)) {
            const bool reg_src = f < Timing::F2_SINGLE && ((f >> 4) & 15) < 2;
            // Only the first prefetch overlaps the previous DOUT.
            delay = reg_src || f >= Timing::F2_XOR || (first && p.after_write) ? 8 : 6;
        } else return 0;
        if (first && p.after_write && delay >= 2) delay -= 2;
        return p.strobe + delay * CLC;
    }
    if (role != Timing::R_DATA) return 0;
    if (f >= Timing::F2_JSR && f < Timing::F2_RTS && p.steps[p.i].kind == Timing::K_WRITE)
        return p.strobe + 2*CLC;
    if (p.i && (f < Timing::F2_EIS || (f >= Timing::F2_XOR && f < Timing::F2_JMP)) &&
        !mtps && (last || (p.i+2 == p.n && p.steps[p.i+1].role == Timing::R_PREFETCH))) {
        if (p.steps[p.i-1].role == Timing::R_PREFETCH ||
            (f < Timing::F2_SINGLE && (f & 15) < 2 && !last)) return 0;
        // IA14/54 after pointer or index, or IA14 after a source read.
        const bool source = f < Timing::F2_SINGLE && ((f >> 4) & 15) >= 2 &&
            p.steps[p.i-1].role == Timing::R_DATA && (f & 15) >= 2 &&
            ((f & 15) < 6 || (f & 15) == 7 || (f & 15)/2 == 4 || (f & 15)/2 == 6);
        return p.t + (source ? 8 : 4)*CLC;
    }
    return 0;
}
}

// Poll once at the point where the VM2 commits the prefetched RESET.
// An accepted interrupt must go through normal entry instead. A request
// raised by INIT itself cannot retroactively cancel the instruction.
bool K1801VM1Core::accept_reset()
{
    if (m_abort || m_step_pending || (context.PSW & PDP11::F_T)) return false;
    const uint8_t now = (is_irq2 ? 1 : 0) | (is_irq3 ? 2 : 0) | (is_virq ? 4 : 0);
    const bool halt = m_bus_poll ? (m_bus_poll & 8) != 0 : halt_pin;
    if ((is_aclo && !((context.PSW & PDP11::F_MASK) && context.halt_mode)) ||
        (vm2_sel() ? halt && !context.halt_mode : is_halt_req) ||
        (!device_irq_masked(halt) && (m_bus_poll ? (m_bus_poll & 7) : (now & m_irq_seen)))) return false;
    m_irq_seen = now;
    m_no_poll = true;
    return true;
}

void k1801vm1::live_advance(unsigned offset)
{
    while (live.poll_at) {
        // EVNT goes through an extra f1 latch. It is not wired on PK-11.
        if (i_irq2.linked && !live.evnt_sampled && offset + 2*CLC >= live.poll_at) {
            live_clock(live.poll_at > 2*CLC ? live.poll_at - 2*CLC : 0);
            live.evnt = core->evnt();
            live.evnt_sampled = true;
        }
        if (live.poll_at > offset) break;
        live_clock(live.poll_at);
        core->sample_pins(live.evnt);
        live.evnt_sampled = false;
        if (live.plan.form != Timing::F2_WAIT) {
            live.poll_at = 0;
            break;
        }
        live.poll_at += 4*CLC;
        m_timing->m_wait_poll = m_timing->m_start + live.poll_at;
        if (core->waiting_request()) live.poll_at = 0;
    }
    live_clock(offset);
}

void k1801vm1::live_clock(unsigned offset)
{
    const uint64_t at = m_timing->m_start + offset;
    if (at <= live.origin) return;
    const unsigned offset_clc = (unsigned)((at - live.origin) / CLC);
    live_clock_to(offset_clc);
}

void k1801vm1::live_clock_to(unsigned offset_clc)
{
    // EVNT is an edge detector clocked by f1, unlike HALT and VIRQ.
    // Only split at f1 when a board actually connects the pin.
    if (i_irq2.linked) {
        unsigned edge = live.clocked + 1;
        if (!((live.origin / CLC + edge) & 1)) ++edge;
        for (; edge <= offset_clc; edge += 2) {
            im->dm->clock_to(this, edge);
            live.clocked = edge;
            if (i_irq2.value & 1) m_evnt_armed = true;
            else if (m_evnt_armed && !(i_init.value & 1)) {
                core->set_irq2(true);
                m_evnt_armed = false;
            }
        }
    }
    if (offset_clc > live.clocked) {
        im->dm->clock_to(this, offset_clc);
        live.clocked = offset_clc;
    }
}

// SYNC selects the responder. The CPU samples the stabilized state after
// clocking through the data edge. A simultaneous RAM latch takes old data.
// Specialize DIN and DOUT without duplicating the bus sequencing rules.
template<bool write, bool from_plan>
unsigned k1801vm1::live_cycle(unsigned address, unsigned width, unsigned value,
                             bool continuation, unsigned role, bool speculative)
{
    auto &p = live.plan;
    const bool halt = i_halt_mode.value != 0;
    // live_prefix already selected the current step. Refills and rereads
    // can have a different role and must still check the plan.
    if (live.decoded && !speculative && !continuation && p.i < p.n && !core->m_bus_poll &&
        (from_plan || p.role() == role) && !live.poll_at)
        live.poll_at = priority_edge(p, role, core->m_last_command, core->m_last_shift);
    live_advance(continuation ? p.strobe : p.sync);
    const auto sel = mm->select_bus(address, write);
    AddressableDevice *d = sel.device;
    // A later prefetch in the same form replaces this one (e.g. taken
    // branch). The bus still waits for the timer's false reply.
    if (sel.timeout && role == Timing::R_PREFETCH) {
        if (p.pc_src) live.init_edge = 0; // the failed reread cannot commit RESET
        for (unsigned j = p.i + 1; j < p.n; ++j)
            if (p.steps[j].role == Timing::R_PREFETCH) speculative = true;
    }
    const bool observe = m_bus_observer && m_bus_observer->observes(address) &&
                         !(speculative && sel.timeout);
    if (observe)
        m_bus_observer->bus_address(address, write, width, continuation, !sel.timeout);

    Timing::Vm2Cycle cycle;
    if (sel.timeout) {
        // cpu11: qtim reaches 065 octal, then abort and DIN release.
        // A discarded word needs no subsequent fault processing.
        const bool target = role == Timing::R_PREFETCH && !speculative && p.i &&
            p.i+1 == p.n && (p.prefetched || p.form >= Timing::F2_JMP);
        const bool frame = p.form == Timing::F2_TRAP || p.form == Timing::F2_INTERRUPT ||
                           p.form == Timing::F2_INTERRUPT_VIRQ;
        const bool operand = (live.decoded || frame) &&
            (role != Timing::R_PREFETCH || target);
        live.abort_sel = operand;
        const unsigned end = p.strobe + (speculative ? 112 : operand ? (write ? 109 : 110) :
                                          Timing::VM2_BUS_TIMEOUT) * CLC;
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
    // A final DOUT can overlap RESET only with an intact next opcode.
    // A collision on either byte forces a reread before decode.
    if (write && p.prefetched && p.i+1 == p.n && m_opcode.valid &&
        m_opcode.word == 5 && !m_opcode.timeout && m_opcode.halt == halt &&
        m_opcode.address == core->get_pc() && ((address ^ m_opcode.address) & 0xfffe)) {
        live.init_edge = p.strobe + 4 * CLC;
        live.init_width = 102 * CLC;
    }
    if (live.init_edge) live_init_to(cycle.data);
    if (sel.timeout && write && m_reset_fall) {
        // cpu11 holds the unanswered DOUT for an extra 1024 CLC.
        // The last 9 clocks of the timeout precede SEL with DOUT off.
        cycle.release = cycle.poll = cycle.data += 1024 * CLC;
        core->cancel_reset();
        m_reset_fall = 0;
        live.reset_fault = true;
    }
    // IA04 and IA73 for the prefetched word can run before the
    // current write releases. Retain that sample with the word.
    unsigned overlap = 0, event = 0;
    if (write && !sel.timeout && m_opcode.valid && p.i+1 == p.n &&
        p.prefetched && ((address ^ m_opcode.address) & 0xfffe)) {
        const unsigned next = Timing::form2_of((uint16_t)m_opcode.word, false, false);
        if (next == Timing::F2_BR_NOT || (next < Timing::F2_EIS &&
            (next & 15) < 2 && (next >= Timing::F2_SINGLE || ((next >> 4) & 15) < 2) &&
            !Timing::tail2_of(next))) {
            live_advance(p.strobe);
            event = core->evnt();
            overlap = p.strobe + 2*CLC;
            if (overlap <= cycle.data) {
                live_advance(overlap);
                m_opcode.early_poll = core->pins(event);
            } else if (live.operands && next == Timing::F2_BR_NOT) {
                // A fast N1806 DOUT has already ended. Let the branch
                // poll instead of advancing the board past the ACK.
                overlap = 0;
            }
        }
    }
    live_advance(cycle.data);
    // N1806 accepts a word on each CLC edge. Keep the actual answer
    // separate from the KM1801 polling parity and release interval.
    p.t = cycle.release;
    if (live.operands) p.t = (cycle.data + CLC - 1) / CLC * CLC;
    else if (!write && core->vm1806 && role != Timing::R_DATA)
        live.fetch_ack = (cycle.data + CLC - 1) / CLC * CLC;
    if (write) {
        sel.write(address, width, value);
        if (d) ++m_bus_writes;
    } else {
        value = sel.read(address, width);
        if (d) ++m_bus_reads;
    }
    if (observe)
        m_bus_observer->bus_complete(address, write, width, value, !sel.timeout);
    if (overlap > cycle.data) {
        live_advance(overlap);
        m_opcode.early_poll = core->pins(event);
    }
    // With a static reply INIT rises in the one-CLC tail after release.
    if (write && live.init_edge) live_init_to(live.operands ? p.t : cycle.release + Timing::tail2_of(p.form)*CLC);
    mm->last_device = d;
    mm->no_device = sel.timeout;
    if (sel.timeout && role != Timing::R_PREFETCH) {
        note_timeout(address);
        live_fault();
        if (write) m_timing->m_kind2 = Timing::K_WRITE;
    }
    return value;
}

template<bool from_plan>
void k1801vm1::live_fetch_into(Fetch &dest, unsigned address, unsigned role)
{
    const bool halt = i_halt_mode.value != 0;
    const unsigned word = live_cycle<false, from_plan>(address, 16, 0, false, role);
    // Keep the previous opcode visible through DIN, then replace the
    // entire latch, including any buffered word and early priority sample.
    dest = Fetch();
    dest.valid = true;
    dest.address = address;
    dest.halt = halt;
    dest.word = word;
    dest.timeout = mm->no_device;
    dest.abort_sel = live.abort_sel;
    if (role == Timing::R_PREFETCH) mm->no_device = false;
}

k1801vm1::Fetch k1801vm1::live_fetch(unsigned address, unsigned role)
{
    Fetch f;
    live_fetch_into<false>(f, address, role);
    return f;
}

void k1801vm1::LiveForm::prepare(unsigned form)
{
    plan.prepare(form);
    plan.live_jump = form >= Timing::F2_JMP && form < Timing::F2_RTS;
    const unsigned dst = form & 15;
    const bool decrement = dst >= 8 && dst < 12;
    if (form >= Timing::F2_EIS && form < Timing::F2_JMP)
        plan.live_overlap = decrement || (form >= Timing::F2_XOR && dst == 5);
    if (form == Timing::F2_SINGLE + 26*16 + 3)
        plan.pc_dread = false; // MTPS (PC) refills after the PSW update
    if (form < Timing::F2_SINGLE) {
        const unsigned src = (form >> 4) & 15;
        // Some PC,PC templates omit the target. Byte writes to PC
        // inherit word templates without the repeated immediate DIN.
        // Borrow only the stream shape, retaining the decoded form.
        if (dst == 1 && src == 1 && plan.n == 1)
            plan.n = Timing::steps2_of(form - 16, &plan.steps); // Rn,PC
        if (dst == 1 && src == 5 && form >= 6*256 && form < 11*256)
            plan.n = Timing::steps2_of(Timing::form2_of(0122707, false, false),
                                             &plan.steps); // CMPB #n,PC
        const bool literal = dst == 5 && form/256 != 1 && form/256 != 2; // except CMP/BIT
        plan.live_overlap = src < 2 && (decrement || literal);
        // The table substitutes Rn for PC. Restart the instruction
        // stream only after the operand, not after the indirect pointer.
        if (src == 9 || src == 11) plan.pc_restart = src == 9 ? 1 : 2;
    }
    repeat = 0;
    // In the byte forms the microprogram reads the immediate twice.
    // These are two real strobes at the same VA, not two extension words.
    if (form >= 6*256 && form < 11*256 && ((form >> 4) & 15) == 5)
        repeat = 1;
    if ((form >= 7*256 && form < 9*256 && (form & 15) == 5) ||
        form == Timing::F2_SINGLE + 21*16 + 5 || form == Timing::F2_SINGLE + 26*16 + 5) {
        unsigned words = 0;
        for (unsigned j = 0; j < plan.n; ++j)
            if (plan.steps[j].role == Timing::R_STREAM) ++words;
        if (words >= 2) repeat |= 1u << (words-2);
    }
}

void k1801vm1::live_begin(unsigned form)
{
    LiveForm entry;
    entry.prepare(form);
    live_begin(entry);
}

void k1801vm1::live_begin(const LiveForm &form)
{
    live.operands = false;
    live.plan = form.plan;
    live.plan.start(*m_timing, true);
    live.count = 0;
    live.split_pc = false;
    live.repeat = form.repeat;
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
}

// INIT can rise before or after the A+2 data edge, and even fall
// during an unanswered DIN. Clock each interval at the old level.
void k1801vm1::live_init_to(unsigned offset)
{
    while (live.init_edge && live.init_edge <= offset) {
        live_advance(live.init_edge);
        const bool active = !(i_init.value & 1);
        if (active && live.plan.form != Timing::F2_RESET) {
            if (!core->accept_reset()) {
                live.init_edge = 0;
                return;
            }
            m_reset_fall = m_timing->m_start + live.init_edge + live.init_width;
        }
        if (active) {
            core->clear_evnt();
            m_evnt_armed = true;
        }
        i_init.change(active);
        live.init_edge = active ? live.init_edge + live.init_width : 0;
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
    uint64_t fall = m_reset_fall;
    if (reset) {
        if (!fall) {
            if (!live.init_edge) {
                live.init_edge = p.strobe + 2 * CLC;
                live.init_width = 104 * CLC;
            }
            fall = m_timing->m_start + live.init_edge + live.init_width;
        } else if (fall > m_timing->m_start)
            live.init_edge = unsigned(fall - m_timing->m_start);
        live_init_to(p.sync);
    }
    // No target fetch supersedes this DIN. Wait out the whole reply
    // window, but never consume the word or its timeout.
    if (p.form == Timing::F2_WAIT) {
        live.poll_at = p.strobe + 4*CLC;
        m_timing->m_wait_poll = m_timing->m_start + live.poll_at;
    }
    live_cycle<false>(live.next, 16, 0, false, Timing::R_PREFETCH, true);
    mm->no_device = false;
    if (reset) {
        // Refill follows INIT release by 927 CLC.
        // Leave the usual 3 CLC setup to the next instruction.
        const uint64_t ready = fall + (927 - 3)*CLC;
        if (m_timing->m_start + p.t < ready) p.t = unsigned(ready - m_timing->m_start);
        live_init_to(p.t);
        // RESET samples again after INIT, four clocks before the
        // microprogram finishes. An IRQ replaces the refill with SEL.
        if (p.t >= 4*CLC) {
            live.poll_at = p.t - 4*CLC;
            live_advance(live.poll_at);
            core->m_bus_poll |= 32; // refill pending, bus already free
        }
        m_reset_fall = 0;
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
        core->m_bus_poll = 0;
        // Timeout has priority over pending pin requests. The second
        // failed frame takes the unstacked console vector.
        if ((vector == 0174 || (vector == PDP11::V_BUS_ERROR && i_halt_mode.value)) && live.abort_sel) {
            live_read_sel(m_timing->m_kind2 == Timing::K_WRITE ? 9 : 8, 4);
            live.console_entry = true;
            live.abort_sel = false;
            live.standalone = live.fault = false;
        } else if (vector == PDP11::V_BUS_ERROR && !i_halt_mode.value) {
            live.standalone = false;
            if (live.reset_fault) {
                live.reset_fault = false;
                live_trace_sel(9, 4);
            } else if (live.abort_sel) {
                live.abort_sel = false;
                live_trace_sel(m_timing->m_kind2 == Timing::K_WRITE ? 9 : 8, 4);
            } else live_begin(Timing::F2_INTERRUPT);
        }
        return;
    }
    if (!live.decoded && vector == pdp11core::TRAP_HALT && (core->sel_present || core->halt_sel)) {
        live_irq_sel();
        live.console_entry = true;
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
    // The old stream supplies the extension but PC2 already points
    // to the new stream. Repeated DINs above consume only one word.
    live.next = live.split_pc ? core->m_stream_pc.target : (f.address + 2) & 0xffff;
    live.split_pc = false;
}

// The unaddressed SEL read for an external request competes with
// the last bus release. A late ALU starts it one CLC before SYNC.
void k1801vm1::live_irq_sel()
{
    auto &b = *m_timing;
    const unsigned gap = (core->m_bus_poll & 32) ? 0 : b.m_kind2 == Timing::K_READ ? 3 : 4;
    const uint64_t ready = b.m_wait_poll ? b.m_wait_poll + 2*CLC : b.m_s0 + 2*CLC;
    if (ready > b.m_start + gap*CLC)
        live_read_sel(unsigned((ready - b.m_start) / CLC), 4);
    else live_read_sel(gap, 3);
    b.m_wait_poll = 0;
}

void k1801vm1::live_internal()
{
    auto &p = live.plan;
    p.issue(*m_timing);
    if (!p.i && !live.decoded && !live.fault && (core->m_bus_poll & 7))
        live_irq_sel();
    else if (p.form == Timing::F2_TRAP)
        live_read_sel((p.strobe - p.t) / CLC, p.steps[p.i].r2w);
    else
        p.internal(core->m_last_iako_timeout);
    if (p.form == Timing::F2_INTERRUPT_VIRQ && p.i != 0) {
        if (core->m_last_iako_timeout) {
            // cpu11: IAKO two clocks after DIN, DIN off 121 later.
            p.strobe = p.sync + 2*CLC;
            p.t = p.strobe + 121*CLC;
        }
        live_advance(p.t);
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
        if (p.pc_restart && p.i == p.pc_restart + 1u && (p.form & 15) != 0) {
            // PC has moved back to A. An extension now comes from A
            // instead of A+2, even when the source DATI was indirect.
            if (p.steps[0].role == Timing::R_STREAM) {
                p.prefetched = false;
                live.next = live.pc; // repeated byte literals also start here
                Fetch f = live_fetch(live.next, Timing::R_STREAM);
                if (!mm->no_device) live_stream(f);
            } else m_opcode = live_fetch(live.pc, Timing::R_PREFETCH);
            return;
        }
        // Defer a (PC) destination reread until the trace decision.
        // A source reread is mandatory even for MOV (PC),Rn.
        if (p.pc_dread && p.i == p.n) {
            p.reread = true;
            m_opcode.address = address;
        }
        if (p.reread) return;
        // cpu11: with (PC),Rn the first opcode is already in decode
        // when the final DIN misses its first sampling edge. Still do
        // the read. A zero-wait reply can replace the decoded word.
        if ((p.pc_src || p.pc_restart) && p.i == p.n && (p.form & 15) == 0 && p.prefetched &&
            m_opcode.valid && !m_opcode.timeout) {
            p.pc_src = true;
            m_opcode.address = core->get_pc();
            live.poll_at = p.strobe;
            const unsigned rise = p.strobe + 10 * CLC;
            if (m_opcode.word == 5) {
                // If DIN is still busy at INIT, the Q-bus timer is
                // already counting. The pulse then spans 96 CLC.
                live.init_edge = rise;
                live.init_width = 96 * CLC;
            }
            const Fetch f = live_fetch(m_opcode.address, Timing::R_PREFETCH);
            if (p.t == p.strobe + 4 * CLC || f.timeout) m_opcode = f;
            else {
                // N1806: A+2 is already in decode when the restarted DIN
                // fills BREG at A. Keep the actual reply, even if A was
                // also just read as the operand. The two reads can differ.
                if (core->vm1806 && p.pc_restart)
                    m_opcode.buffered = 0x10000 | f.word;
                if (live.init_edge && p.t < rise)
                    m_opcode.init_delay = uint8_t((rise - p.t) / CLC);
                else if (live.init_edge) live_init_to(p.t);
            }
            live.init_edge = 0;
        } else m_opcode = live_fetch(address, Timing::R_PREFETCH);
    }
}

// With PC as the EIS result register and no PC in the source, the
// VM2 writes PC and accepts the sequential opcode in the same microstep.
static bool eis_keeps_sequential(uint16_t w, bool vm1806, const Timing::Vm2Plan &p)
{
    // An indexed EIS has already spent its first fetch on the displacement.
    if (vm1806 && p.steps[0].role == Timing::R_STREAM) return false;
    return ((w >> 6) & 7) == 7 && (w & 7) != 7;
}

// N1806: a PC-register operand, a taken branch or a software trap
// in BREG uses the old PC and cancels simultaneous writeback. Test
// the actual fetched word with the flags produced by EIS.
static bool loses_pc_write(const pdp11core &cpu, uint16_t word)
{
    const unsigned f = Timing::form2_of(word, false, false);
    if (f == Timing::F2_BR_NOT) return cpu.branch_condition(word);
    if (f == Timing::F2_TRAP) return word != 0; // HALT is not a software trap
    if (f < Timing::F2_SINGLE) return ((f >> 4) & 15) == 1 || (f & 15) == 1;
    // CLR through ASL, including byte forms.
    const unsigned op = word & 0077700;
    return f < Timing::F2_EIS && (f & 15) == 1 && op >= 0005000 && op <= 0006300;
}

// F2 supplies the bus order. The N1806 has a separate PC incrementer:
// A+2 can be a displacement for either operand or the next opcode.
static bool extension_1806(unsigned mode)
{
    return mode == 5 || mode == 7 || mode >= 12;
}

bool k1801vm1::Operand1806::begin(Timing::Vm2Plan &p, const Timing &bus, const Fetch &op)
{
    const unsigned f = p.form;
    go_delay = op.go_delay * CLC;
    control = p.n && ((f >= Timing::F2_JMP && f <= Timing::F2_RTS) ||
                      f == Timing::F2_BR_NOT || f == Timing::F2_SOB_NOT);
    const bool two = f < Timing::F2_SINGLE;
    src = two ? (f >> 4) & 15 : 0;
    dst = f & 15;
    // Leave EIS, MTPS, operand stream restarts and writes to PC on
    // the old templates. Do not change their first_setup.
    if (!control && (p.n < 2 || (f >= Timing::F2_EIS && f < Timing::F2_XOR) ||
        f >= Timing::F2_JMP || f / 16 == Timing::F2_SINGLE / 16 + 26 ||
        p.pc_src || p.pc_restart || p.pc_dread || dst == 1 || dst == 9 || dst == 11))
        return false;
    p.s0 = (int64_t)bus.m_s0 - (int64_t)bus.m_start;
    go = unsigned(std::max<int64_t>(0, p.s0 + 2*CLC + go_delay));
    if (control) {
        if (f == Timing::F2_BR_NOT) branch_step = (op.slow_branch ? 8 : 6)*CLC;
        return true;
    }
    const bool indirect = src == 6 || src == 10 || src >= 14;
    // A byte literal has its own second DIN. A word is already in Q.
    const bool literal = src == 5 && (f < 6*256 || f >= 11*256);
    dst_step = 1 + extension_1806(src) + (src >= 2 && !literal) + indirect;

    // A queued A+2 can block the first go until the preceding DOUT
    // completes. IA60/50 also need the address register one edge later.
    if (p.after_write && (!two || src >= 2) && !literal) go = std::max(go, CLC);
    if (two && src < 2) go += 4*CLC; // IA24 before IA50
    return true;
}

// IA36 issues the replacement PC. The discarded A+2 still occupies
// the bus, even for a branch whose target is that very same address.
void k1801vm1::Operand1806::issue_control(Timing::Vm2Plan &p)
{
    const unsigned ack = p.t;
    const unsigned f = p.form;
    if (p.role() == Timing::R_DATA && p.steps[p.i].kind == Timing::K_READ) {
        // IA50 reads an indirect pointer. RTS addresses SP at IA07/47.
        if (f == Timing::F2_RTS) go += 4*CLC;
        else if (dst >= 14) go = std::max(go, ack);
        const bool alu = f != Timing::F2_RTS && dst >= 10;
        p.sync = std::max(ack + CLC, go + (alu ? 2 : 1)*CLC);
        p.strobe = std::max(ack + 3*CLC, go + (alu ? 6 : 4)*CLC) + CLC;
        return;
    }
    if (branch_step) go += branch_step; // IA73
    else if (f == Timing::F2_SOB_TAKEN) go += 13*CLC; // IA62 + IA30 (9 + 4)
    else if (f == Timing::F2_RTS) go = std::max(go + 4*CLC, ack) + 4*CLC; // IA40
    else if (p.steps[p.i-1].kind != Timing::K_WRITE) {
        // IA14 waits for A+2 on register-based jumps. A displacement
        // feeds IA50, an indirect pointer feeds IA35, both before IA14.
        if (p.i > 1) go = std::max(go + 4*CLC, ack) + 4*CLC;
        else if (extension_1806(dst)) go = std::max(go, ack) + 4*CLC;
        else go = std::max(go + 4*CLC, ack);
        go += 4*CLC; // IA07/47
        if (f >= Timing::F2_JSR) {
            // SP-2 comes from the ALU. IA61,62,26 overlap the clean
            // link write. IA36 follows four steps after IA07/47.
            p.sync = go + 2*CLC;
            p.strobe = std::max(ack + 9*CLC, go + 11*CLC) + CLC;
            go += 16*CLC;
            return;
        }
        go += 4*CLC;
    }
    p.sync = std::max(ack + 3*CLC, go + 4*CLC);
    p.strobe = p.sync + CLC;
}

void k1801vm1::Operand1806::issue(Timing::Vm2Plan &p, bool continuation)
{
    if (control && p.i) {
        issue_control(p);
        return;
    }
    const auto &s = p.steps[p.i];
    const unsigned ack = p.t;
    // IA74 latches the source before IA50 addresses the destination.
    // For an extended source IA74 already requested the next word.
    if (!continuation && p.i == dst_step && src >= 2) {
        if (!extension_1806(src)) go = std::max(go + 4*CLC, ack);
        go += 4*CLC;
    }
    unsigned request;
    if (continuation) {
        // DATIO keeps the original address through the write.
        ready = std::max(go + 4*CLC, ack) + 2*CLC;
        request = std::max(ack + 5*CLC, ready + CLC);
    } else if (!p.i) {
        if (p.form == Timing::F2_BR_NOT) ready = go + 2*CLC;
        if (p.form == Timing::F2_SOB_NOT) ready = go + 11*CLC;
        // The previous microprogram issued the first stream address.
        request = std::max(3*CLC, p.s0 > 0 ? unsigned(p.s0) + 2*CLC : 0u);
    } else if (p.i+1 == dst_step && extension_1806(src)) {
        // IA55/74 consumes Q and requests the word beyond the source.
        go = std::max(go + 4*CLC, ack);
        request = std::max(ack + 3*CLC, go + 4*CLC);
        if (!dst) ready = go + 6*CLC;
    } else if (s.role == Timing::R_PREFETCH) {
        // Extended destination: IA14, IA36 and the idle exit IA76.
        if (!ready) {
            if (dst == 5 && p.i == dst_step) go = std::max(go, ack); // TST/CMP #X
            ready = std::max(go + 4*CLC, ack) + 2*CLC;
        }
        request = std::max(ack + 3*CLC, ready + 6*CLC);
    } else {
        const bool source = p.i < dst_step;
        const unsigned mode = source ? src : dst;
        const bool pointer = p.i > (source ? 1u : dst_step);
        const bool index = !pointer && (mode == 7 || mode >= 12);
        const bool alu = index || (!pointer && (mode == 8 || mode == 10 || mode == 5));
        const bool clean = s.kind == Timing::K_WRITE;
        if (pointer) go = std::max(go + 4*CLC, ack); // IA15/35
        else if (index) go = std::max(go, ack);
        // adr_x issues at go+1, adr_alu at go+2. Include x_dly and
        // the counter load edge. An indexed clean write also loads ACC.
        const unsigned delay = clean ? (alu && !index && mode != 5 ? 11 : 9)
                             : !alu ? 4 : dst == 5 ? 8 : 6;
        request = std::max(go + delay*CLC, ack + (clean ? 9 : 3)*CLC);
        p.sync = std::max(ack + CLC, go + (alu ? 2 : 1)*CLC);
        if (clean) ready = std::max(go + 4*CLC, ack) + 2*CLC;
        p.strobe = request + CLC;
        return;
    }
    if (!continuation) p.sync = request;
    p.strobe = request + CLC;
}

// Materialize the stream steps that precede the next requested operand.
// A literal of the destination can precede the source DATI. Hold it until
// decode_operand asks for it. Never replay a port read to recover its value.
void k1801vm1::live_prefix(bool finish, bool one_word, bool ahead)
{
    auto &p = live.plan;
    while (p.i < p.n) {
        const auto &s = p.steps[p.i];
        const auto role = p.role();
        if (role == Timing::R_DATA) break;
        if (role == Timing::R_NONE) {
            live_internal();
            continue;
        }
        // A terminal prefetch needs the final PC (branch, RTI, START...).
        if (!finish && role == Timing::R_PREFETCH && p.i + 1 == p.n) break;
        // Early EIS reads always use A+2. A late sequential read follows
        // the extension word, even when the ALU has just changed PC.
        const bool sequential_eis = p.form >= Timing::F2_EIS && p.form < Timing::F2_XOR &&
                                    (!p.i || eis_keeps_sequential(core->m_last_command, core->vm1806, p));
        const unsigned a = role == Timing::R_PREFETCH && p.i + 1 == p.n && !sequential_eis
                         ? core->get_pc() : live.next;
        const unsigned previous_strobe = p.strobe;
        if (live.operands) live.operand.issue(p);
        else if (ahead) {
            // N1806: the preceding microprogram queued A+2. The request
            // waits until both decode (ir_stb - 1) + 2 and ACK + 3.
            // Present DIN to the responder one CLC later.
            const uint64_t start = m_timing->m_start;
            p.sync = unsigned(std::max(live.origin + 2*CLC, start + 3*CLC) - start);
            p.strobe = p.sync + CLC;
        } else p.issue_fetch(*m_timing, s);
        if (p.i && p.i+1 == p.n && role == Timing::R_PREFETCH) {
            const unsigned form = p.form;
            const bool start = m_halt_before && live.decoded && core->m_last_command >= 010 &&
                               core->m_last_command <= 017;
            if (start) {
                p.sync = p.t + (core->m_last_command < 014 ? 15 : 11)*CLC;
                p.strobe = p.sync + CLC;
            }
            // IA32 after loading PSW, IA47 on JMP and the final ALU
            // microcycle of MTPS/EIS poll seven clocks before target SYNC.
            const bool vector = form == Timing::F2_RTI || form == Timing::F2_RTT ||
                form == Timing::F2_TRAP || form == Timing::F2_INTERRUPT ||
                form == Timing::F2_INTERRUPT_VIRQ || start;
            const bool literal = form < Timing::F2_EIS && (form & 15) == 5 &&
                (p.steps[p.i-1].role == Timing::R_STREAM ||
                 (form < Timing::F2_SINGLE && (form/256 == 1 || form/256 == 2)));
            const bool late = vector || literal || (form >= Timing::F2_JMP && form < Timing::F2_JSR) ||
                (form >= Timing::F2_EIS && form < Timing::F2_XOR) ||
                (form >= Timing::F2_SINGLE + 26*16 && form < Timing::F2_SINGLE + 27*16);
            if (core->m_trace_cycles && !vector) core->m_bus_poll = 0;
            if (late && p.sync >= p.t + 7*CLC && !(start && core->m_last_command >= 014)) {
                live.poll_at = p.sync - 7*CLC;
            }
            // A short DIN can return data before the scheduled priority
            // test (SOB, MARK). Resolve it before issuing the target SYNC.
            if (live.poll_at && live.poll_at < p.sync)
                live_advance(live.poll_at);
            // Only a pending target may be replaced. A sequential
            // prefetch in progress when the priority test runs stays.
            if (core->sampled_request(vector) && (late || p.prefetched ||
                p.steps[p.i-1].role == Timing::R_DATA)) {
                const unsigned gap = (p.sync - p.t)/CLC;
                if (gap > 4) live.sel_ready = gap - 3;
                // JSR has already pushed its link. Keep the callee PC for
                // both stacked and console interrupts so RTS consumes it.
                p.strobe = previous_strobe;
                p.n = p.i;
                m_opcode.valid = false;
                break;
            }
        }
        if (role == Timing::R_PREFETCH) {
            // cpu11 sync_clw can suppress the PC1 -> CPC copy on the
            // target DIN. A software HALT/FIS then sees the target itself.
            const bool hold = !core->vm1806 && p.form >= Timing::F2_JSR && p.form < Timing::F2_RTS &&
                p.i && p.t - previous_strobe == 9*CLC;
            live_fetch_into<true>(m_opcode, a, Timing::R_PREFETCH);
            m_opcode.hold_cpc = hold;
            // The first address supplied an opcode. A later target fetch
            // replaces the latch and cancels the continuation.
            if (live.split_pc && !m_opcode.timeout) {
                m_opcode.pc2 = core->m_stream_pc;
                live.split_pc = false;
            }
        } else {
            const Fetch f = live_fetch(a, Timing::R_STREAM);
            if (mm->no_device) return; // live_fault discarded this form
            live_stream(f);
        }
        p.retire_fetch(role);
        if (one_word && role == Timing::R_STREAM && live.next != a) break;
    }
}

// Repeat A+2 from the release of the reread opcode, even if the
// microprogram has to resolve a branch before we can time this DIN.
void k1801vm1::live_repeat_fetch()
{
    auto &p = live.plan;
    p.sync = p.t + Timing::VM2_REFETCH_GAP2 * CLC;
    p.strobe = p.sync + CLC;
    Fetch f = live_fetch(live.next, p.role());
    if (mm->no_device) return;
    if (p.role() == Timing::R_STREAM) live_stream(f);
    else m_opcode = f;
    live_retire(f.address);
}

// N1806: HALT arriving after the write's priority test can still
// interrupt the retry. PC1 has advanced past the invalid word by then.
void K1801VM1Core::refetch_halt()
{
    if (!halt_pin || context.halt_mode || !vm2_sel() || is_aclo || m_no_poll || m_step_pending) return;
    m_bus_poll |= 16 | 8;
    context.R[PDP11::REG_PC] += 2;
}

// Resolve a late write collision before advancing PC or logging an opcode.
void k1801vm1::live_refetch()
{
    if (core->sampled_request()) return;
    auto &b = *m_timing;
    if (core->vm1806) {
        if (m_opcode.valid && !m_opcode.timeout) core->refetch_halt();
        // A cancelled lookahead holds the sequencer through its response
        // and the recovery steps (IA76/36/76). Estimate that window on
        // the opcode memory only. Never probe the neighbour or consume
        // another wait cycle from a stateful responder.
        // Only a DOUT overlapping decode uses the N1806 ACK epoch.
        AddressableDevice *d = b.m_s0 < b.m_start ? mm->peek_read_device(m_opcode.address) : nullptr;
        if (d && d->bus_reply && !wait_of(d)) {
            const unsigned data = b.cycle_vm2(4*CLC, Timing::K_READ, d->bus_reply,
                                               nullptr, m_opcode.address).data;
            // serial_sync_vm2 supplies the last three clocks of ten.
            b.m_s0 = b.m_start + ((data + CLC-1)/CLC + 7)*CLC;
        }
        // N1806 rereads the overwritten word first. Use the ordinary
        // stream refill so A+2 reaches a device only once, after decode.
        m_opcode.valid = false;
        b.drop_refetch();
        return;
    }
    // KM1801VM2 discards A+2 and polls again at IA76 before the reread.
    auto &p = live.plan;
    p.begin(b, Timing::F2_DOUBLE);
    p.issue(b);
    live_cycle<false>((core->get_pc() + 2) & 0xffff, 16, 0, false, Timing::R_PREFETCH, true);
    live.poll_at = p.t + 6*CLC;
    live_advance(live.poll_at);
    if (core->sampled_request()) {
        b.restart_vm2(b.m_start + p.t);
        // The discarded stream cycle has already advanced PC1.
        core->get_context()->R[PDP11::REG_PC] += 2;
        b.m_s0 += 10*CLC;
        live_begin(Timing::F2_COUNT);
        m_opcode.valid = false;
    }
}

unsigned k1801vm1::live_access(unsigned address, unsigned width, bool write, unsigned value,
                              bool stream, bool continuation)
{
    auto &b = *m_timing;
    auto &p = live.plan;
    mm->no_device = false;
    // push() still decrements SP for the PC after a failed PSW, but
    // abort prevents that second stack transfer from reaching SYNC.
    if (write && live.fault && !p.n) return 0;
    if (stream && !live.decoded) {
        core->m_bus_poll = 0; // consume the previous decision, including STEP/RTT
        live.decoded = true;
        live.pc = address;
        core->m_stream_pc.words = 0;
        Fetch op = m_opcode;
        const bool refetch = (b.m_flags2 & Timing::F2_REFETCH) != 0;
        if (refetch) {
            // The late collision is detected after the first A+2. Read
            // the new opcode before choosing its form, then repeat A+2.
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
            b.restart_vm2(b.m_start + (core->vm1806 ? live.fetch_ack : p.t));
            p.t = 0;
        } else if (op.timeout) {
            // The prefetch already held the bus until DIN + timeout.
            // Deliver 004 on consumption, after any overlapping ALU tail.
            p.t = (unsigned)(b.m_now - b.m_start);
            mm->no_device = true;
            note_timeout(address);
            live.abort_sel = op.abort_sel;
            live_fault();
            return 0xffff;
        }
        if (op.early_poll) core->m_bus_poll = op.early_poll;
        live.hold_cpc = op.hold_cpc;
        live.buffered = op.buffered;
        const unsigned release = p.t;
        // In USER the console codes are reserved. Leave their form empty
        // until live_trap selects F2_TRAP, before any repeated A+2.
        const uint16_t w = op.halt ? vm2_console_form((uint16_t)op.word) : (uint16_t)op.word;
        // Mix operation and addressing bits. A collision just decodes
        // the word again. Branch outcomes and DIV overflow bind in live_tail.
        LiveForm &entry = m_live_forms[(w ^ (w >> 7)) & (LIVE_FORMS - 1)];
        if (entry.opcode != w) {
            entry.prepare(w == 0 ? (unsigned)Timing::F2_COUNT : Timing::form2_of(w, false, false));
            entry.opcode = w;
        }
        live_begin(entry);
        if (core->vm1806 && op.word >= 0000040 && !op.pc2.words)
            live.operands = live.operand.begin(p, b, op);
        if (op.pc2.words) {
            core->m_stream_pc = op.pc2;
            live.next = op.pc2.next();
            if (op.pc2.words == 2) {
                live.split_pc = true;
                // (PC) still reads the old PC as data. The overlapping
                // PC2 write inhibits the usual restart after that DATI.
                p.pc_src = false;
            }
        }
        if (w == 5 && op.init_delay && !m_reset_fall) {
            live.init_edge = op.init_delay * CLC;
            live.init_width = 106 * CLC;
        }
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
        const unsigned bytes = p.pc_restart ? 0 : ((src == 5 || src == 7 || src >= 12) ? 4 : 2);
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
    const auto transfer = [&]() {
        return write ? live_cycle<true>(address, width, value, continuation, Timing::R_DATA)
                     : live_cycle<false>(address, width, value, continuation, Timing::R_DATA);
    };
    if (p.i >= p.n || p.role() != Timing::R_DATA) {
        // Console entry and forms without a template: serialize actual
        // strobes. The legacy estimate below is a floor, not another delay.
        // cpu11 HALT/FIS: final SEL release to vector SYNC, then DIN
        // release to the second SYNC. External requests have no opcode.
        const unsigned gap = live.console_entry && !live.fault ? (live.standalone ? 9 : 13) : 3;
        live.standalone = true;
        p.sync = p.t ? p.t + gap * CLC : b.serial_sync_vm2();
        p.strobe = p.sync + (write ? 5 : 1) * CLC;
        return transfer();
    }

    const auto &s = p.steps[p.i];
    if (live.operands) live.operand.issue(p, continuation);
    else if (continuation && s.kind == Timing::K_RMW) p.strobe = p.t + s.r2w * CLC;
    else {
        p.issue(b);
        if (core->m_last_iako_timeout && p.form == Timing::F2_INTERRUPT_VIRQ &&
            p.i && p.steps[p.i-1].role == Timing::R_NONE && !write) {
            p.sync = p.t + 13*CLC;
            p.strobe = p.sync + CLC;
        }
    }
    if (write && m_halt_before && core->m_last_command == 031 && !continuation)
        p.strobe = p.sync + 5*CLC;
    const unsigned data = transfer();
    if (!mm->no_device && (s.kind != Timing::K_RMW || write)) live_retire(address);
    return data;
}

bool K1801VM1Core::trace_jsr_link() const
{
    // cpu11: only the first delayed DOUT poll leaves the link in PC
    // for the trace frame. Immediate and later replies save the target.
    const auto &p = emulator_device->live.plan;
    // N1806 stacks the target across the tested link reply delays.
    return !vm1806 && emulator_device->m_bus_sync && p.t - p.strobe == 5*CLC;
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
        p.steps[p.i-1].role != Timing::R_PREFETCH && p.role() == Timing::R_PREFETCH;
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
    if (!p.i || (p.n > 1 && (p.i+1 != p.n || p.role() != Timing::R_PREFETCH))) return false;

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

// Only ordinary register forms with one sequential DIN. A condition
// code instruction (including NOP) executes two steps, IA72 and IA30.
static unsigned register_pace_1806(uint16_t op, unsigned f)
{
    if (op < 0000040) return 0; // console operations can borrow MOV R0,R0
    if (f == Timing::F2_CC_CLEAR || f == Timing::F2_CC_SET) return 8;
    if (f < Timing::F2_SINGLE) return (f & 0xff) == 0 ? 4 : 0;
    if (f == Timing::F2_SINGLE + 26*16) return 0; // MTPS
    if (f < Timing::F2_EIS) return (f & 15) == 0 ? 4 : 0;
    return f == Timing::F2_XOR && (op & 0700) != 0700 ? 4 : 0;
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
    if (p.reread && core->sampled_request()) {
        if (p.pc_dread) live.sel_ready = 4;
        p.reread = false;
        m_opcode.valid = false;
    }
    if (p.reread)
        m_opcode = live_fetch(m_opcode.address, Timing::R_PREFETCH);
    unsigned extra = p.form < Timing::F2_INTERRUPT && live.decoded && (w & 0176000) == 0072000
                   ? core->m_last_shift * Timing::VM2_SHIFT_CLOCKS : 0;
    if (extra && p.i && p.i + 1 == p.n && p.role() == Timing::R_PREFETCH) {
        // The shift precedes the final SYNC. Only early A+2 forms
        // carry the variable cost in their ALU tail.
        p.t += extra * CLC;
        extra = 0;
    }
    const unsigned pace = core->vm1806 && !core->m_trace_cycles && !p.i &&
                          p.n == 1 && p.role() == Timing::R_PREFETCH
                        ? register_pace_1806(w, p.form) : 0;
    if (p.i < p.n) live_prefix(true, false, pace != 0);
    // HALT RSEL borrows MOV (R0),R0. The core takes SEL directly from
    // the board, so no operand callback retires the final read. Use the
    // batch path's zero-wait reply, keeping A+2 (including a timeout).
    if (w == 000020 && m_halt_before && p.form < Timing::F2_SINGLE && p.i < p.n) {
        p.issue(*m_timing);
        p.strobe = p.sync;
        live_advance(p.strobe);
        p.t = p.strobe + 3*CLC;
        p.retire(0, 0);
    }
    if (!p.n || p.i != p.n) return false;
    if (p.form >= Timing::F2_EIS && p.form < Timing::F2_XOR) {
        const unsigned r = (w >> 6) & 7;
        const unsigned group = (w >> 9) & 3;
        // The bus has already seen the old address. The KM1801VM2
        // model executes the prefetched opcode at the result address.
        // An overflowing DIV leaves the result registers unchanged.
        if (eis_keeps_sequential(w, core->vm1806, p)) {
            if (m_opcode.valid && !m_opcode.timeout) {
                if (!core->vm1806) m_opcode.address = core->get_pc();
                else if (group != 1 || !core->m_last_div_v) {
                    // BREG already holds the sequential opcode. The next
                    // DIN uses PC2 before the final write: A+4 for ASH,
                    // the high word or remainder for a pair aliased to PC.
                    // Only the final write can be cancelled by BREG.
                    auto &pc2 = m_opcode.pc2;
                    pc2.first = group == 2 ? (uint16_t)(m_opcode.address + 2) : core->m_eis_first;
                    if (!loses_pc_write(*core, m_opcode.word)) {
                        pc2.target = core->get_pc();
                        pc2.words = 2;
                    } else if (group != 2) {
                        pc2.target = pc2.first;
                        pc2.words = 1;
                    }
                    core->get_context()->R[PDP11::REG_PC] = (uint16_t)m_opcode.address;
                }
            }
        } else if (p.steps[0].role == Timing::R_PREFETCH) {
            const bool writes_pc = (r == 7 || (r == 6 && group != 2)) && !(group == 1 && core->m_last_div_v);
            if (writes_pc || (w & 067) == 7) m_opcode.valid = false;
        }
    }
    if (p.form == Timing::F2_SINGLE + 26*16 + 1 || p.form == Timing::F2_SINGLE + 26*16 + 3)
        m_opcode.valid = false;
    // A late (PC) reply can leave BREG ready a second time. If the
    // next register instruction reaches decode before its A+2 arrives,
    // cpu11 reloads the stale word into IR. PC still advanced normally.
    auto &b = *m_timing;
    if (((b.m_flags2 & Timing::F2_BUFFER_FULL) || live.buffered) && p.data_free && p.n == 1 &&
        m_opcode.valid && !m_opcode.timeout && p.steps[0].role == Timing::R_PREFETCH) {
        const bool cc = p.form == Timing::F2_CC_CLEAR || p.form == Timing::F2_CC_SET;
        // N1806: a short ALU or untaken branch consumes the ready word
        // before the sequential DIN replaces it. An extension, data cycle,
        // EIS tail or taken branch lets the new transfer win instead.
        const bool early = core->vm1806 && live.buffered
            ? p.form < Timing::F2_EIS || (p.form >= Timing::F2_XOR && p.form < Timing::F2_JMP) ||
              cc || p.form == Timing::F2_BR_NOT
            : (p.form < Timing::F2_JMP || cc) &&
              p.t - p.strobe >= (Timing::tail2_of(p.form) + extra + (live.buffered ? 8 : 6)) * CLC;
        if (early) {
            m_opcode.buffered = 0x10000 | m_opcode.word;
            m_opcode.word = live.buffered ? live.buffered & 0xffff : w;
        }
    }
    // With a register-indirect operand MTPS and EIS already have
    // A+2. Poll during the ALU tail, not on the preceding DATI.
    if (p.steps[p.n-1].role == Timing::R_DATA &&
        ((p.form >= Timing::F2_EIS && p.form < Timing::F2_XOR) ||
         (p.form >= Timing::F2_SINGLE+26*16 && p.form < Timing::F2_SINGLE+27*16))) {
        const unsigned tail = Timing::tail2_of(p.form) + extra;
        if (tail >= 4) {
            live.poll_at = p.t + (tail-4)*CLC;
            live_advance(live.poll_at);
        }
    }
    if (live.poll_at) {
        const unsigned end = p.data_free ? p.strobe + (4 + Timing::tail2_of(p.form) + extra)*CLC : p.t;
        if (live.poll_at <= end) live_advance(live.poll_at);
    }
    // Split PC streams still use the original jump address calculation.
    const bool target = core->vm1806 && p.form >= Timing::F2_JMP && p.form < Timing::F2_JSR &&
                        m_opcode.valid && p.steps[p.n-1].role == Timing::R_PREFETCH;
    if (live.operands) {
        const auto &last = p.steps[p.n-1];
        unsigned ready = live.operand.ready;
        if (last.role == Timing::R_DATA && last.kind == Timing::K_READ)
            ready = std::max(live.operand.go + 4*CLC, p.t) + 2*CLC;
        const uint64_t decode = b.m_start + ready;
        b.restart_vm2(b.m_start + p.t);
        if (last.role == Timing::R_DATA && last.kind != Timing::K_READ && !p.reread) {
            b.m_kind2 = Timing::K_WRITE;
            b.m_flags2 = p.refetch ? Timing::F2_REFETCH : 0;
            b.m_s0 = decode;
        } else b.m_s0 = std::max(decode, b.m_start);
        b.m_now = std::max(b.m_s0, b.m_start);
        if (p.form == Timing::F2_BR_NOT && m_opcode.valid && !m_opcode.timeout) {
            // An untaken branch can decode its successor before the
            // IA73 pace counter lets that successor start its ALU.
            const uint64_t next_go = decode + live.operand.branch_step - 2*CLC;
            if (next_go > b.m_now + 2*CLC)
                m_opcode.go_delay = uint8_t((next_go - b.m_now - 2*CLC) / CLC);
        }
    } else if (pace || target) {
        // The bus anchor can precede decode when the word waited in
        // BREG. A refill, conversely, can put it ahead of live.origin.
        const uint64_t ready = std::max(b.m_start, live.origin) + pace * CLC + live.operand.go_delay;
        b.restart_vm2(b.m_start + live.fetch_ack);
        b.m_s0 = b.m_now = std::max(b.m_start, ready);
    } else p.finish(b, extra);
    if (core->vm1806 && m_opcode.valid && !m_opcode.timeout) {
        // br_slow = !(fl_last || direct1). A direct target starts
        // fast. CC and EIS can change NZVC before their final step.
        const bool cc = p.form == Timing::F2_CC_CLEAR || p.form == Timing::F2_CC_SET;
        const bool eis = p.form >= Timing::F2_EIS && p.form < Timing::F2_XOR;
        m_opcode.slow_branch = cc || eis || p.form == Timing::F2_BR_NOT ||
            p.form == Timing::F2_SOB_NOT || (p.form < Timing::F2_JMP && !core->flags_written());
    }
    if (live.sel_ready) {
        b.m_s0 = b.m_start + live.sel_ready*CLC;
        b.m_now = b.m_s0;
    }
    if (m_opcode.valid && m_opcode.abort_sel) core->m_bus_poll = 16;
    if (m_opcode.valid && m_opcode.buffered) b.m_flags2 |= Timing::F2_DECODED;
    // A (PC) destination read, or a source with immediate RPLY,
    // starts decode on release of the replacement word. A delayed
    // source has already started the next microprogram, just as
    // during a final DOUT, but retains the DIN bus turnaround.
    if (!live.sel_ready && p.after_src && (p.pc_dread || (p.pc_src && !(p.form & 15)))) {
        const unsigned duration = (p.t - p.strobe) / CLC;
        if (p.pc_dread || duration == 4) b.m_s0 = b.m_start;
        else {
            b.m_flags2 |= Timing::F2_DECODED;
            if (duration >= 10) b.m_flags2 |= Timing::F2_BUFFER_FULL;
        }
    }
    return true;
}

unsigned k1801vm1::finish_live(unsigned legacy)
{
    auto &b = *m_timing;
    auto &p = live.plan;
    if (live_tail()) return (unsigned)((b.m_now - live.origin) / CLC);

    if (live.console_entry && !live.fault) {
        // A console vector can also restore USER (including 174).
        // Leave three clocks of the 15 CLC refill to serial_sync_vm2.
        core->m_bus_poll = 0;
        if (!i_halt_mode.value) {
            live.poll_at = p.t + 8*CLC;
            live_advance(live.poll_at);
        }
        b.restart_vm2(b.m_start + p.t + 12*CLC);
        b.m_now = b.m_start;
        if (core->sampled_request()) b.m_start -= 12*CLC;
        m_opcode.valid = false;
        return unsigned((b.m_now - live.origin) / CLC);
    }
    if (m_halt_before && live.decoded && core->m_last_command == 030 && !live.fault) {
        p.sync = b.serial_sync_vm2();
        p.strobe = p.sync + CLC;
        m_opcode = live_fetch(live.next, Timing::R_PREFETCH);
        b.restart_vm2(b.m_start + p.t);
        // IA16 (counter exhausted) omits the final normalization
        // test at IA12. Both paths perform the initial A+2 read.
        const unsigned shifts = core->get_context()->R[0];
        b.m_s0 += (12 + 24*shifts - (shifts == 0200 ? 16 : 0))*CLC;
        b.m_now = b.m_s0;
        return unsigned((b.m_now - live.origin)/CLC);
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
    if (b.m_wait_poll && core->get_context()->halted) {
        // WAIT repeats the priority test every two f1 periods. Split
        // idle steps at those edges, retaining the DIN release as the
        // earliest bus anchor even if a request is already present.
        if (p.form != Timing::F2_WAIT) {
            p.form = Timing::F2_WAIT;
            // idle() rounds the bus anchor up to an f1 edge. A poll
            // exactly there is still pending (zero means no poll).
            if (b.m_wait_poll <= live.origin)
                b.m_wait_poll += ((live.origin - b.m_wait_poll) / (4*CLC) + 1) * (4*CLC);
            if (b.m_wait_poll <= b.m_start) {
                live_clock(0);
                core->sample_pins(core->evnt());
                b.m_wait_poll += 4*CLC;
            } else core->m_bus_poll = 0;
            if (!core->waiting_request()) live.poll_at = unsigned(b.m_wait_poll - b.m_start);
        }
        const uint64_t end = live.origin + legacy*CLC;
        while (live.poll_at && b.m_start + live.poll_at <= end)
            live_advance(live.poll_at);
        if (core->waiting_request()) {
            const uint64_t release = b.m_start + p.t;
            const uint64_t sampled = b.m_wait_poll - 4*CLC;
            const uint64_t done = sampled > release ? sampled : release;
            b.m_now = done;
            b.restart_vm2(release);
            return unsigned((done - live.origin) / CLC);
        }
        b.idle(legacy);
        return legacy;
    }
    b.m_wait_poll = 0;
    b.discard();
    b.drop_refetch();
    // A fault during trace entry can reach this fallback after the
    // instruction itself has already advanced m_now.
    const unsigned elapsed = (unsigned)((b.m_now - live.origin) / CLC);
    if (elapsed >= legacy) return elapsed;
    b.idle(legacy - elapsed);
    return legacy;
}
