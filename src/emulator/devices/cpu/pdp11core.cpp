// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PDP-11 compatible CPU core (К1801ВМ1, К1801ВМ2, КМ1801ВМ3)

#include "pdp11core.h"

// The 1801 series spends nearly all of its time on the bus, and its published
// instruction times are exactly the bus cycles an instruction runs plus a
// period or two of internal work:
//     DATI  - a read                   7T + tn
//     DATO  - a write alone           10T + tn   (MOV, a push)
//     DATIO - a read-modify-write     13T + 2tn
// tn is the delay before the memory answers. It belongs to the machine rather
// than to the chip and comes from the configuration (reply_delay); with two
// periods a register to register operation is ten periods and EMT 52, the
// documented 42T + 5tn. The bus cycles and everything built from them are
// therefore members, see set_reply_delay().
// These formulas give the legacy timing for the ДВК-1/2/3 and КМД CPU.
// They also cover instructions with no timing template. Both УК-НЦ CPUs
// use timing = vm2. The БК uses timing = vm1 (vm1_timing.h). On a real
// БК0010 a register-to-register instruction takes 12 periods in RAM
// (the ВП1-037 window) and 8 in ROM.
namespace {
    // Internal work on top of the bus cycles
    const unsigned int C_ALU      = 1;      // an operation on registers alone
    const unsigned int C_SRC_MEM  = 3;      // source operand taken from memory
    const unsigned int C_DST_MEM  = 5;      // destination operand in memory
    // A microcoded PDP-11 walks the same microcode whether a conditional
    // branch is taken or not, and only the documented time of the always
    // taken BR is known, so both cost the same here
    const unsigned int C_BRANCH   = 5;      // 12T + tn
    const unsigned int C_NOBRANCH = C_BRANCH;
    const unsigned int C_SOB      = 9;      // 16T + tn
    const unsigned int C_SOB_END  = C_SOB;
    const unsigned int C_JUMP     = 5;
    const unsigned int C_IDLE     = 8;      // WAIT, idling until an interrupt
    const unsigned int C_RESET    = 30;     // INIT held on the bus
    // The ВМ2 holds INIT for a long time. RESET takes 1042 CLC cycles
    // from fetch to fetch in cpu11 (tools/vm2-timing), about 1060 on the
    // УК-НЦ (Patron's IRQ test, 153 RESETs in 20 ms at 8 MHz) and 1073
    // in UKNCBTL. Subtract the 12-cycle fetch at reply_delay = 5.
    const unsigned int C_RESET_VM2 = 1030;
    // MUL/DIV/ASH/ASHC of the 1801VM2, internal work on top of reading the
    // instruction and its operand. From the timing tables of UKNCBTL (MUL 96,
    // DIV 128, ASH 41 + 8 a bit, ASHC 57 + 8 a bit for a register operand,
    // the fetch included), less a fetch of 11 periods. The УК-НЦ fetch is 12
    // (reply_delay 5), so there every one of them is a period longer: MUL 97,
    // DIV 129. SPEED counts in steps of 8 thousand and shows 80 thousand MUL
    // and 64 thousand DIV a second at 8 MHz, as real УК-НЦ machines do
    // (work-uknc-speed). The chip model (tools/vm2-timing) shifts 4 clocks a
    // step, n - 1 steps to the right; the 8 a bit here are UKNCBTL's
    const unsigned int C_MUL      = 85;
    // MUL of the F-11: 24.6 us register-register in table 2 of the ТО, 164
    // clocks at 6.67 MHz, less a fetch of 11 (reply_delay 4). The table has no
    // DIV, ASH or ASHC, so the F-11 keeps the ВМ2's numbers for those
    const unsigned int C_MUL_F11  = 153;
    const unsigned int C_DIV      = 117;
    const unsigned int C_ASH      = 30;
    const unsigned int C_ASHC     = 46;
    const unsigned int C_SHIFT    = 8;      // each bit ASH and ASHC shift by
}

void pdp11core::set_reply_delay(unsigned int periods)
{
    C_REPLY = periods;
    C_DATI  = 7 + periods;
    C_DATO  = 10 + periods;
    C_DATIO = 13 + 2 * periods;
    C_TRAP  = 2 * C_DATO + 2 * C_DATI + C_ALU;
    C_HALT  = 54 + 7 * periods - C_DATI;

    // Address computation: the bus cycles a mode spends before the operand
    // itself is touched, plus the period an auto-decrement costs
    const unsigned int modes[8] = { 0, 0, 0, C_DATI, 1, C_DATI + 1, C_DATI, 2 * C_DATI };
    for (int i = 0; i < 8; i++) MODE_CYCLES[i] = modes[i];
}

pdp11core::pdp11core(int family_type)
    : has_eis(family_type == PDP11_FAMILY_1801VM2 || family_type == PDP11_FAMILY_1801VM3 || family_type == PDP11_FAMILY_F11)
    , has_console(family_type == PDP11_FAMILY_1801VM2)
    , vm3(family_type == PDP11_FAMILY_1801VM3 || family_type == PDP11_FAMILY_F11)
    , f11(family_type == PDP11_FAMILY_F11)
    , vm1_console(family_type == PDP11_FAMILY_1801VM1)
    , is_virq(false)
    , virq_vector(0)
    , is_irq2(false)
    , is_irq3(false)
    , is_halt_req(false)
    , halt_pin(false)
    , is_aclo(false)
    , m_abort(false)
    , m_no_trace(false)
    , start_address(0100000)
    , start_from_vector(false)
    , halt_vector(PDP11::V_BUS_ERROR)
{
    context.type = family_type;
    for (int i = 0; i < 8; i++) context.R[i] = 0;
    context.PSW = PDP11::F_MASK;
    context.halted = false;
    context.halt_mode = false;
    context.stop = false;
}

void pdp11core::reset()
{
    for (int i = 0; i < 8; i++) context.R[i] = 0;
    context.halted = false;
    context.halt_mode = false;
    context.stop = false;
    context.console_pc = 0;
    context.console_psw = 0;
    m_step_pending = false;

    is_virq = false;
    is_irq2 = false;
    is_irq3 = false;
    is_halt_req = false;
    is_aclo = false;
    m_irq_seen = 0;
    m_abort = false;
    m_no_trace = false;
    m_no_poll = false;
    m_vm2_timeout = false;

    if (vm3) {
        vm3_reset();
        return;
    }

    if (start_from_vector) {
        // The ВМ2 reads its startup vector with SEL asserted, just like a
        // console interrupt vector. Signal HALT mode to the board before
        // the first read. On the ДВК-3 the memory map depends on the mode
        // and only the console map exposes the monitor at this address.
        // Bit 8 of the fetched PSW then selects USER (0) or HALT (1).
        // The ДВК-3 monitor uses 740 to stay in HALT mode. The КЦГД
        // firmware uses 340 and runs in USER mode.
        if (has_console) {
            context.halt_mode = true;
            on_halt_mode(true);
        }
        context.R[PDP11::REG_PC] = read_word(start_address);
        if (has_console) {
            load_psw_word(read_word(start_address + 2));
            if (vm1806 && vm2_sel()) vm2_copy_registers();
        } else context.PSW = read_word(start_address + 2);
    } else if (vm1_console) {
        // ВМ1 startup (chip description, microcode 01-22). Read the board
        // register at 177716 + 020 * CPU number. Its high byte supplies the
        // high byte of the PC, with the low byte zero. PSW starts at 340.
        // The БК supplies 100000 or 140000, the СМК and А16М use their ROMs,
        // the ДВК-1/2 jumpers select 160000 and the КМД board supplies 010000.
        m_abort = false;
        const uint16_t sel1 = read_word((uint16_t)(0177716 + 020 * (cpu_number & 3)));
        m_abort = false;
        context.R[PDP11::REG_PC] = (uint16_t)(sel1 & 0177400);
        context.PSW = 0340;
    } else {
        // ВМ2 test benches without a startup vector start at start_address.
        context.R[PDP11::REG_PC] = start_address;
        context.PSW = 0340;
    }
}

pdp11context * pdp11core::get_context()
{
    return &context;
}

void pdp11core::get_latches(saved_latches &s) const
{
    s.step_pending = m_step_pending;
    s.is_virq      = is_virq;
    s.virq_vector  = virq_vector;
    s.is_irq2      = is_irq2;
    s.is_irq3      = is_irq3;
    s.is_halt_req  = is_halt_req;
    s.halt_pin     = halt_pin;
    s.is_aclo      = is_aclo;
    s.irq_seen     = m_irq_seen;
    s.abort        = m_abort;
    s.no_trace     = m_no_trace;
    s.no_poll      = m_no_poll;
    s.vm2_timeout  = m_vm2_timeout;
}

void pdp11core::set_latches(const saved_latches &s)
{
    m_step_pending = s.step_pending;
    is_virq        = s.is_virq;
    virq_vector    = s.virq_vector;
    is_irq2        = s.is_irq2;
    is_irq3        = s.is_irq3;
    is_halt_req    = s.is_halt_req;
    halt_pin       = s.halt_pin;
    is_aclo        = s.is_aclo;
    m_irq_seen     = s.irq_seen;
    m_abort        = s.abort;
    m_no_trace     = s.no_trace;
    m_no_poll      = s.no_poll;
    m_vm2_timeout  = s.vm2_timeout;
}

// On the ВМ2 with SEL, RTI and RTT restore the mode from the stacked PSW
// only for a return to 160000-177777. Below that range they load the low
// byte and leave the mode unchanged. The chip model passes dc_b7
// (ax[15:13] == 111) to the microcode as br[7]. UKNCBTL uses the same test.
// Two examples from production software exercise both paths. УК-НЦ disk
// BASIC uses RTI to enter HALT from USER (PSW 000401, PC 166556). Booting
// ФОДОС on a ДВК-3, RTI to 155654 with 052404 on the stack must stay in
// USER mode. The console map puts the monitor ROM at 140000-157777.
void pdp11core::load_psw_return(uint16_t value)
{
    // PC has already been popped. The following PSW write can lock
    // the copies, leaving the new PC paired with the previous CPSW.
    if (vm1806 && vm2_sel()) vm2_copy_registers(false);
    if (vm2_sel() && context.R[PDP11::REG_PC] < 0160000) context.PSW = (uint16_t)(value & 0377);
    else load_psw_word(value);
    m_flags_written = true;
}

uint16_t pdp11core::psw_word() const
{
    if (vm2_sel() && context.halt_mode) return (uint16_t)(context.PSW | 0400);
    return context.PSW;
}

void pdp11core::load_psw_word(uint16_t value)
{
    if (!vm2_sel()) { context.PSW = value; return; }
    context.PSW = (uint16_t)(value & 0377);
    const bool halt = (value & 0400) != 0;
    if (halt != context.halt_mode) {
        context.halt_mode = halt;
        on_halt_mode(halt);
    }
}

uint16_t pdp11core::get_pc()
{
    return context.R[PDP11::REG_PC];
}

// IRQ2/IRQ3 are latched on activation and cleared once served: those inputs
// carry short pulses from a generator in the configurations, and a purely
// level sensitive input would drop them between two instructions.
//
// VIRQ is different - it is driven by a level. On a БК it is the keyboard
// ready flag, which the program clears by reading 0177662 itself. Latching it
// meant that a program polling the keyboard with interrupts disabled still
// entered vector 060 afterwards, with the key already taken.
void pdp11core::set_virq(bool state, uint16_t vector)
{
    is_virq = state;
    if (state) virq_vector = vector;
}

void pdp11core::set_irq2(bool state) { if (state) is_irq2 = true; }
void pdp11core::set_irq3(bool state) { if (state) is_irq3 = true; }
void pdp11core::set_aclo(bool state) { if (state) is_aclo = true; }
void pdp11core::set_halt(bool state) { halt_pin = state; if (state) is_halt_req = true; }

//----------------------- Bus access -------------------------------//

// On the ВМ1 and ВМ2 an odd word address does not cause a trap. RAM ignores
// A0 and transfers the word at the even address. The БК0011М БЕЙСИК ROM
// relies on this when it tests a byte variable at an odd address with a
// word TST. A trap would end every FOR loop with "СТОП". Pass the full
// address to read_word() so a byte-wide device that decodes A0 can select
// its odd register (MemoryMapper::read_word_odd()). The ВМ3 and F-11
// handle alignment in vm3_read() and vm3_write().
uint16_t pdp11core::read_word_checked(uint16_t address)
{
    if (vm3) return vm3_read(address, false);
    return read_word(address);
}

void pdp11core::write_word_checked(uint16_t address, uint16_t value)
{
    if (vm3) { vm3_write(address, value, false); return; }
    write_word(address, value);
}

// Count words consumed by the decoder, not bus cycles. An immediate
// operand advances PC even if its value is never read (MOV destination).
void pdp11core::advance_pc()
{
    if (m_stream_pc.words) {
        context.R[PDP11::REG_PC] = m_stream_pc.next();
        --m_stream_pc.words;
        return;
    }
    context.R[PDP11::REG_PC] += 2;
}

uint16_t pdp11core::fetch()
{
    const bool was = m_abort;
    uint16_t value = read_stream(context.R[PDP11::REG_PC]);
    // If this fetch faults on the ВМ3, leave PC pointing at the unread
    // word so the trap pushes that address onto the stack.
    if (!(vm3 && m_abort && !was)) advance_pc();
    return value;
}

uint16_t pdp11core::read_stream(uint16_t address)
{
    m_stream = true;
    uint16_t value = read_word_checked(address);
    m_stream = false;
    return value;
}

//----------------------- Flags -------------------------------//

void pdp11core::set_flag(uint16_t flag, bool value)
{
    m_flags_written = true;
    if (value) context.PSW |= flag; else context.PSW &= ~flag;
}

bool pdp11core::get_flag(uint16_t flag) const
{
    return (context.PSW & flag) != 0;
}

void pdp11core::set_nz(uint16_t value, bool is_byte)
{
    if (is_byte) {
        set_flag(PDP11::F_N, (value & 0x80) != 0);
        set_flag(PDP11::F_Z, (value & 0xFF) == 0);
    } else {
        set_flag(PDP11::F_N, (value & 0x8000) != 0);
        set_flag(PDP11::F_Z, value == 0);
    }
}

//----------------------- Operands -------------------------------//

pdp11operand pdp11core::decode_operand(unsigned int spec, bool is_byte, unsigned int & cycles)
{
    unsigned int mode = (spec >> 3) & 7;
    unsigned int reg  = spec & 7;

    pdp11operand op;
    op.is_reg = false;
    op.reg = reg;
    op.addr = 0;
    op.bus_read = false;
    op.stream = (mode == 2 && reg == PDP11::REG_PC);

    cycles += MODE_CYCLES[mode];

    // SP and PC always move by a full word, even in byte instructions
    uint16_t step = (is_byte && reg < PDP11::REG_SP)? 1 : 2;

    switch (mode) {
    case 0:                                     // Rn
        op.is_reg = true;
        break;
    case 1:                                     // (Rn)
        op.addr = context.R[reg];
        break;
    case 2:                                     // (Rn)+ and #immediate
        op.addr = context.R[reg];
        if (reg == PDP11::REG_PC) advance_pc();
        else context.R[reg] += step;
        if (vm3 && reg != PDP11::REG_PC && m_inc_count < 4) {
            m_inc_reg[m_inc_count] = (uint8_t)reg;
            m_inc_step[m_inc_count++] = (uint8_t)step;
        }
        break;
    case 3:                                     // @(Rn)+ and @#absolute
        op.addr = (reg == PDP11::REG_PC) ? read_stream(context.R[reg]) : read_word_checked(context.R[reg]);
        if (reg == PDP11::REG_PC) advance_pc();
        else context.R[reg] += 2;
        if (vm3 && reg != PDP11::REG_PC && m_inc_count < 4) {
            m_inc_reg[m_inc_count] = (uint8_t)reg;
            m_inc_step[m_inc_count++] = 2;
        }
        break;
    case 4:                                     // -(Rn)
        context.R[reg] -= (reg == PDP11::REG_PC)? 2 : step;
        op.addr = context.R[reg];
        if (vm3 && reg == PDP11::REG_SP) vm3_stack_check();
        break;
    case 5:                                     // @-(Rn)
        context.R[reg] -= 2;
        if (vm3 && reg == PDP11::REG_SP) vm3_stack_check();
        op.addr = read_word_checked(context.R[reg]);
        break;
    case 6: {                                   // X(Rn), PC-relative when Rn is PC
        uint16_t x = fetch();
        op.addr = (uint16_t)(context.R[reg] + x);
        break;
    }
    default: {                                  // @X(Rn)
        uint16_t x = fetch();
        if (m_abort && has_console) break;       // VM2: no displacement for the pointer read
        op.addr = read_word_checked((uint16_t)(context.R[reg] + x));
        break;
    }
    }
    return op;
}

uint16_t pdp11core::read_operand(pdp11operand & op, bool is_byte)
{
    if (op.is_reg)
        return is_byte? (uint16_t)(context.R[op.reg] & 0xFF) : context.R[op.reg];

    // VM2: an address word timeout cancels the operand read.
    if (m_abort && has_console) return 0;
    op.bus_read = true;
    if (op.stream) return is_byte ? (uint16_t)(read_stream(op.addr) & 0xFF) : read_stream(op.addr);
    if (is_byte) return vm3 ? vm3_read(op.addr, true) : read_byte(op.addr);
    return read_word_checked(op.addr);
}

void pdp11core::write_operand(const pdp11operand & op, bool is_byte, uint16_t value)
{
    if (op.is_reg) {
        if (is_byte) {
            // VM2 reads PC1, but merges the low byte into PC2. The
            // sequential prefetch has already advanced PC2 by one word.
            // MOVB and MFPS sign-extend separately and never merge bytes.
            uint16_t dest = context.R[op.reg];
            if (has_console && op.reg == PDP11::REG_PC) dest += 2;
            context.R[op.reg] = (uint16_t)((dest & 0xFF00) | (value & 0x00FF));
        } else
            context.R[op.reg] = value;
    } else {
        m_bus_reuse = op.bus_read;
        if (is_byte) { if (vm3) vm3_write(op.addr, value, true); else write_byte(op.addr, (uint8_t)value); }
        else write_word_checked(op.addr, value);
        m_bus_reuse = false;
    }
}

// A memory operand costs exactly one bus cycle, and which one depends on what
// the instruction does with it. A register operand costs nothing.
unsigned int pdp11core::access_cycles(const pdp11operand & op, operand_access access)
{
    if (op.is_reg) return 0;
    switch (access) {
    case OP_READ:   return C_DATI;
    case OP_WRITE:  return C_DATO;
    case OP_MODIFY: return C_DATIO;
    default:        return 0;
    }
}

// Single operand instructions add nothing to the bus cycle of their operand -
// only a register operand, which needs no bus at all, takes a period in the ALU
unsigned int pdp11core::single_op_cycles(const pdp11operand & op, operand_access access)
{
    return op.is_reg? C_ALU : access_cycles(op, access);
}

//----------------------- Stack, traps, interrupts -------------------------------//

void pdp11core::push(uint16_t value)
{
    uint16_t & sp = stack_reg();
    sp -= 2;
    if (vm3) vm3_stack_check();
    write_word_checked(sp, value);
}

uint16_t pdp11core::pop()
{
    uint16_t & sp = stack_reg();
    uint16_t value = read_word_checked(sp);
    sp += 2;
    return value;
}

// Normal PSW writes also strobe CPC, using the new priority and mode
// (cpu11 vm2_wb.v, cpsw_stb and pc_wr). Microcode constants do neither.
void pdp11core::vm2_copy_registers(bool psw_write)
{
    if (context.halt_mode && (context.PSW & 0200)) return;
    context.console_pc = context.R[PDP11::REG_PC];
    // N1806 WCPS survives a PC-only strobe in an unmasked console.
    if (!vm1806 || !context.halt_mode || psw_write) context.console_psw = psw_word();
}

void pdp11core::vm2_push_frame()
{
    // Select USER before the first stack cycle. Keep the copies frozen
    // through both writes and the vector fetch, even on a nested timeout.
    load_psw_word(0);
    push(context.console_psw);
    push(context.console_pc);
}

void pdp11core::do_trap(uint16_t vector)
{
    if (vm3) { vm3_trap(vector); return; }
    // A timeout during ВМ1 trap entry raises another exception. The CPU
    // treats it as a double fault if it occurs while entering the bus
    // timeout or reserved instruction handler.
    if (vm1_console) {
        vm1_trap(vector, (vector == PDP11::V_BUS_ERROR || vector == PDP11::V_RESERVED) ? 1 : 0);
        return;
    }

    // In ВМ2 console mode a bus timeout takes vector SEL+004, labelled
    // "по зависанию в HALT" in the КЦГД firmware source. Skip the stack
    // frame. The interrupted program's stack may be absent from the
    // console map. For example, the ДВК-3 monitor emulates FIS using
    // MFPM to read operands. Test 791403 gives it an unmapped address,
    // and trying to push the fault frame would stop the CPU.
    // On N1806 the vector number alone cannot identify a timeout.
    // Illegal JMP/JSR and even an answered IAKO can also select 004.
    if (!vm1806 && vm2_sel() && context.halt_mode && vector == PDP11::V_BUS_ERROR) {
        note_trap(vector, context.R[PDP11::REG_PC]);
        enter_halt_mode(004, false);
        return;
    }

    note_trap(vector, context.R[PDP11::REG_PC]);

    m_abort = false;
    if (vm2_sel()) vm2_push_frame();
    else {
        push(psw_word());
        push(context.R[PDP11::REG_PC]);
    }

    if (m_abort) {
        if (vm2_sel()) { vm2_bus_error(); return; }
        // A fault while saving the state has nowhere left to be reported
        context.stop = true;
        return;
    }

    const uint16_t pc = read_word_checked(vector);
    const uint16_t psw = read_word_checked(vector + 2);
    if (m_abort && vm2_sel()) { vm2_bus_error(); return; }
    context.R[PDP11::REG_PC] = pc;
    // N1806 USER entry writes only the low byte, even for a high PC.
    load_psw_word(vm1806 && vm2_sel() ? psw & 0377 : psw);
    if (vm2_sel()) vm2_copy_registers();
    context.halted = false;
    m_abort = false;
}

void pdp11core::vm2_bus_error()
{
    const bool twice = m_vm2_timeout;
    m_vm2_timeout = true;
    m_abort = false;
    if (twice) {
        note_trap(0174, context.R[PDP11::REG_PC]);
        enter_halt_mode(0174, false);
    } else if (vm1806 && context.halt_mode) {
        note_trap(PDP11::V_BUS_ERROR, context.R[PDP11::REG_PC]);
        enter_halt_mode(004, false);
    } else {
        do_trap(PDP11::V_BUS_ERROR);
    }
}

void pdp11core::enter_halt_mode(uint16_t vector, bool report)
{
    if (vm3) { (void)vector; vm3_enter_halt(report); return; }
    // Report the HALT request (СТОП on the БК) with the interrupted PC before
    // entry. On a plain БК the debugger can catch both HALT and the ensuing 004.
    if (report) report_halt();
    if (!context.halt_mode) snapshot_history();
    if (vm1_console) {
        // HALT and nIRQ1 (the БК СТОП key) use vector 0160002. As with
        // START/STEP on a plain БК, missing console memory causes trap 004.
        (void)vector;
        m_step_pending = false;
        vm1_console_entry(0160002, 0);
        return;
    }

    const bool was = context.halt_mode;
    m_step_pending = false;

    if (vm2_sel()) {
        // The HALT entry constant selects the console map without
        // overwriting CPC/CPSW. No stack cycles precede the vector.
        load_psw_word(0757);

        // The high byte of SEL selects the vector page in console space.
        // Bit 8 of the PSW read from the vector sets the new mode.
        const uint16_t base = (uint16_t)(sel_base() | vector);
        m_abort = false;
        const uint16_t pc = read_word(base);
        const uint16_t psw = read_word(base + 2);

        // Console entry ends WAIT just like any trap. Otherwise pressing
        // СТОП during WAIT would leave the CPU asleep. The console monitor
        // masks interrupts, so nothing could wake it.
        context.halted = false;
        if (m_abort) {
            if (vector == 0174) context.stop = true;
            else vm2_bus_error();
        } else {
            context.R[PDP11::REG_PC] = pc;
            load_psw_word(psw);
            vm2_copy_registers();
        }

        // Hardware fetches the vector during entry. Clear any bus fault
        // here so the next instruction cannot trap on it again.
        m_abort = false;
    } else {
        // VM2 without SEL enters the console via an ordinary trap through
        // halt_vector
        context.halt_mode = true;
        do_trap(halt_vector);
        if (!was) on_halt_mode(true);
    }
}

//----------------------- ВМ1 console mode -------------------------------//

// A ВМ1 USER trap pushes the old PSW and PC and loads the new pair from
// the vector. A nonzero depth marks an entry where a further timeout
// counts as a double fault (bus timeout or reserved instruction).
void pdp11core::vm1_trap(uint16_t vector, int depth)
{
    const uint16_t old_psw = context.PSW;
    const uint16_t old_pc  = context.R[PDP11::REG_PC];

    note_trap(vector, old_pc);

    m_abort = false;
    push(old_psw);
    if (!m_abort) push(old_pc);
    if (!m_abort) context.R[PDP11::REG_PC] = read_word_checked(vector);
    // Only a console exception vector can set PSW bits 10 and 11.
    if (!m_abort) context.PSW = (uint16_t)(read_word_checked(vector + 2) & ~06000);
    context.halted = false;

    if (m_abort) {
        m_abort = false;
        vm1_timeout(depth);
    }
}

// A bus timeout normally takes vector 004. Inside a console handler,
// either PSW bit 10 or bit 11 redirects it to console vector 0160002.
// A timeout during timeout handling is a double fault (0160006).
// If that entry also times out, the chip loops forever. The emulator
// stops the CPU as it used to do on a failed stack write.
void pdp11core::vm1_timeout(int depth)
{
    if (depth >= 2) {
        context.stop = true;
        return;
    }
    if (depth == 1) {
        vm1_console_entry(0160006, 2);
        return;
    }
    if ((context.PSW & 06000) != 0) vm1_console_entry(0160002, 1);
    else vm1_trap(PDP11::V_BUS_ERROR, 1);
}

// Console entry follows the microcode in the chip description. Set bit 3
// of 0177716 with a read-modify-write cycle, store PSW at 0177676 and PC
// at 0177674, then load PC and PSW from the vector. The USER stack stays
// untouched. These addresses are independent of the CPU number.
void pdp11core::vm1_console_entry(uint16_t vector, int depth)
{
    snapshot_history();
    m_last_console = true;
    m_step_pending = false;
    note_trap(vector, context.R[PDP11::REG_PC]);

    m_abort = false;
    const uint16_t sel = read_word_checked(0177716);
    if (!m_abort) write_word_checked(0177716, (uint16_t)(sel | 010));
    if (!m_abort) write_word_checked(0177676, context.PSW);
    if (!m_abort) write_word_checked(0177674, context.R[PDP11::REG_PC]);
    if (!m_abort) context.R[PDP11::REG_PC] = read_word_checked(vector);
    if (!m_abort) context.PSW = read_word_checked(vector + 2);
    context.halted = false;

    if (m_abort) {
        m_abort = false;
        vm1_timeout(depth);
        return;
    }
    if (!context.halt_mode) {
        context.halt_mode = true;
        on_halt_mode(true);
    }
}

// On the ВМ1, RTI and RTT clear PSW bits 10 and 11 and leave the console
// handler. Bit 3 of 0177716 stays set until START or STEP clears it.
// The emulator's mode flag tracks the handler independently of that bit.
void pdp11core::vm1_leave_console_psw()
{
    context.PSW &= ~06000;
    if (context.halt_mode) {
        context.halt_mode = false;
        on_halt_mode(false);
    }
}

// START and STEP load PC from 0177674 and PSW from 0177676, then clear bit 3
// of 0177716 by RMW. Like RTT, STEP defers the trace trap by one instruction.
void pdp11core::vm1_console_return(bool step)
{
    m_last_console = true;
    m_abort = false;
    const uint16_t pc = read_word_checked(0177674);
    const uint16_t psw = m_abort ? 0 : read_word_checked(0177676);
    if (!m_abort) {
        context.R[PDP11::REG_PC] = pc;
        context.PSW = psw;
        const uint16_t sel = read_word_checked(0177716);
        if (!m_abort) write_word_checked(0177716, (uint16_t)(sel & ~010));
    }
    if (m_abort) {
        m_abort = false;
        vm1_timeout(0);
        return;
    }
    // STEP and RTT fetch the next instruction without polling interrupts
    // (microcode 7A-6A). A pending trace trap follows that instruction.
    if (step) m_no_poll = true;
    if (context.halt_mode) {
        context.halt_mode = false;
        on_halt_mode(false);
    }
}

bool pdp11core::check_interrupts(unsigned int & cycles)
{
    if (vm3) return vm3_interrupts(cycles);

    // The ВМ2 uses the bus sample when available. Otherwise IRQ2, IRQ3 and
    // VIRQ must also have been present at the previous poll (m_irq_seen),
    // so a new request waits one more instruction. Save the sample before
    // handling power failure or HALT. Entry for either counts as a poll.
    const uint8_t now = (uint8_t)((is_irq2 ? 1 : 0) | (is_irq3 ? 2 : 0) | (is_virq ? 4 : 0));
    const uint8_t ready = m_bus_poll ? (m_bus_poll & 7) :
                          has_console ? (now & m_irq_seen) : now;
    const bool halt_ready = m_bus_poll ? (m_bus_poll & 8) != 0 : halt_pin;
    m_irq_seen = now;

    // A vector can itself set T. Recheck before the handler's first
    // instruction, without recursively entering a vector that sets T again.
    const bool trace = vm1806 && vm2_sel() && get_flag(PDP11::F_T) && !context.halted;
    // Discard any prefetched opcode before saving the return address.
    if ((ready || halt_ready || is_aclo || trace) && vm2_sel()) vm2_copy_registers(false);
    if (trace) {
        do_trap(PDP11::V_BPT);
        cycles += C_TRAP;
        return true;
    }

    // On the ВМ1 a console exception vector can set PSW bit 10 to mask all
    // external interrupts. The CPU can still take its own exceptions.
    const bool vm1_masked = vm1_console && (context.PSW & 02000) != 0;

    // Power failure has priority over HALT and all devices. Only PSW bit 10
    // masks it on the ВМ1 (chip description). The ВМ2 masks it in console mode
    // at priority 7 (qri[1] in the chip model equals psw[7] & psw[8]).
    const bool aclo_masked = vm1_console ? vm1_masked
        : ((context.PSW & 0200) != 0 && (has_console ? context.halt_mode : (context.PSW & 0400) != 0));
    if (is_aclo && !aclo_masked) {
        is_aclo = false;
        do_trap(PDP11::V_POWER_FAIL);
        cycles += C_TRAP;
        return true;
    }

    // On the УК-НЦ the peripheral processor requests console entry through
    // bit 4 of its register 177716.
    //
    // The ВМ2 with SEL (including legacy halt_sel) samples the HALT level
    // before each instruction outside console mode, as in UKNCBTL. Ignore
    // the request while the monitor runs. Re-entry would overwrite the
    // shadow pair КРСК/КРСП with the monitor's own PC and PSW. On entry,
    // the УК-НЦ CPU monitor itself sends Esc ГРАФ-] to the peripheral
    // processor, which asserts HALT in response. If the line is still
    // asserted when RUN leaves the console, the CPU enters it again.
    //
    // The ВМ1 nIRQ1 input is level-sensitive (chip description). A held
    // request recurs whenever PSW bits 10 and 11 are both clear. The
    // interrupt logic also latches the request until it is serviced, so
    // even a pulse shorter than an instruction gets through. The СТОП key
    // on the БК produces a pulse of about 6 us.
    //
    // The ВМ2 uses the HALT instruction's vector offset 0170, as in UKNCBTL.
    // Console vector 004 is for bus timeouts. The УК-НЦ monitor skips saving
    // the registers on that path, so using it for СТОП printed "ЗАВИСАНИЕ"
    // with address 000000 in place of the interrupted PC.
    const bool console = vm2_sel();
    if (vm1_console) {
        // On the ВМ1 either PSW bit 10 or 11 masks console requests during
        // the handler. The request remains pending until both bits clear.
        if ((is_halt_req || halt_pin) && (context.PSW & 06000) == 0) {
            is_halt_req = false;
            enter_halt_mode(0);
            cycles += C_TRAP;
            return true;
        }
    } else {
        if (console ? (halt_ready && !context.halt_mode) : is_halt_req) {
            is_halt_req = false;
            enter_halt_mode((uint16_t)(console ? 0170 : (halt_vector & 0377)));
            cycles += C_TRAP;
            return true;
        }
        is_halt_req = false;
    }

    // Clear the matching bit in m_irq_seen on acceptance. The УК-НЦ channels
    // can assert the same line again immediately after acknowledgement.
    // That new request must wait for the next poll too.
    if (ready && !device_irq_masked(halt_ready) && !vm1_masked) {
        if (ready & 1)      { is_irq2 = false; m_irq_seen &= (uint8_t)~1; do_trap(PDP11::V_IRQ2); cycles += C_TRAP; return true; }
        else if (ready & 2) { is_irq3 = false; m_irq_seen &= (uint8_t)~2; do_trap(PDP11::V_IRQ3); cycles += C_TRAP; return true; }
        // Taking the request clears it: the line is read as a pulse. A device
        // with several sources on one wire therefore has to make a fresh edge
        // when the pending source changes, or only the first of a queue is ever
        // delivered - see UKNCChannels::update_irq()
        else if (ready & 4) {
            if (vm2_sel() && virq_no_reply) {
                // Both writes still use USER, followed by an unanswered unaddressed
                // cycle. 274 is the reason for console entry, not a supplied vector.
                vm2_push_frame();
                if (m_abort) { vm2_bus_error(); cycles += C_TRAP; return true; }
                m_last_iako = m_last_iako_timeout = true;
                m_iako_count++;
                m_iako_timeouts++;
                m_vm2_timeout = true;
                note_trap(0274, context.R[PDP11::REG_PC]);
                enter_halt_mode(0274, false);
                // Initial model: 64 f1 = 128 CLC for the entire IAKO window.
                // Do not add VM2_BUS_TIMEOUT for the normal 004 trap.
                cycles += C_TRAP + 128;
                return true;
            }
            is_virq = false;
            m_irq_seen &= (uint8_t)~4;
            m_last_iako = true;
            m_iako_count++;
            const uint16_t vector = virq_vector;
            do_trap(vector);
            on_virq_ack(vector);
            cycles += C_TRAP;
            return true;
        }
    }
    return false;
}

void pdp11core::do_branch(uint16_t command, bool condition, unsigned int & cycles)
{
    m_last_taken = condition;
    if (condition) {
        int8_t offset = (int8_t)(command & 0xFF);
        context.R[PDP11::REG_PC] = (uint16_t)(context.R[PDP11::REG_PC] + offset * 2);
        cycles += C_BRANCH;
    } else
        cycles += C_NOBRANCH;
}

//----------------------- Double operand instructions -------------------------------//

bool pdp11core::execute_double(uint16_t command, unsigned int & cycles)
{
    unsigned int op_id = (command >> 12) & 017;

    // 1..6 are the word forms, 011..016 the byte ones, except that 16SSDD is
    // SUB rather than a byte variant of ADD.
    if (!((op_id >= 1 && op_id <= 6) || (op_id >= 011 && op_id <= 016))) return false;

    bool is_byte = (op_id >= 011) && (op_id != 016);

    pdp11operand src_op = decode_operand((command >> 6) & 077, is_byte, cycles);
    uint16_t src = read_operand(src_op, is_byte);
    // VM2 and VM3: a source fault cancels destination decoding. Even a
    // read can acknowledge Poll and the address phase can request HALT.
    if (m_abort && vm3) return true;
    pdp11operand dst_op;
    if (m_abort && has_console) {
        // Preserve the legacy VM2 formula (DVK-3), without touching the
        // destination register, fetching a pointer or starting a bus cycle.
        const unsigned mode = (command >> 3) & 7;
        cycles += MODE_CYCLES[mode];
        dst_op.is_reg = mode == 0;
    } else {
        m_dest = true;
        dst_op = decode_operand(command & 077, is_byte, cycles);
    }
    // F-11 reads a register source after decoding the destination (ТО1,
    // appendix 3, items 1-2). MOV R0,(R0)+ stores R0+2 and MOV PC,X(R0) stores PC+4.
    if (f11 && src_op.is_reg) src = read_operand(src_op, is_byte);

    unsigned int kind = op_id & 07;             // 1 MOV, 2 CMP, 3 BIT, 4 BIC, 5 BIS, 6 ADD/SUB
    uint32_t mask = is_byte? 0xFFu : 0xFFFFu;
    uint16_t sign = is_byte? 0x0080 : 0x8000;

    // MOV writes the destination without reading it and CMP and BIT never
    // write, the rest read and write it in a single read-modify-write cycle.
    // MOVB is counted among the rest, as the ВМ2 does it; the ВМ1 writes a
    // byte with a plain DATO (the chip models, vm1/vm2_timing_table.inc), and
    // so does the F-11, see below
    operand_access dst_access = (kind == 1 && (!is_byte || f11))? OP_WRITE
                              : ((kind == 2 || kind == 3)? OP_READ : OP_MODIFY);
    cycles += C_ALU + access_cycles(src_op, OP_READ) + access_cycles(dst_op, dst_access);
    if (!src_op.is_reg) cycles += C_SRC_MEM;
    if (!dst_op.is_reg) cycles += C_DST_MEM;
    if (m_abort && has_console) return true;

    // MOV never reads the destination, which matters for registers with a
    // side effect on read. MOVB into memory does: the ВМ2 writes a byte by a
    // read-modify-write cycle (DATIOB), as BKBTL and UKNCBTL do it too. The
    // УК-НЦ ROM fills areas with MOVB into 177024, and it is that read which
    // loads the background of the octet from the screen - without it the fill
    // wrote over stale dots. The ВМ1 chip model writes a byte without a read
    // (DATO with WTBT); the read is done for every processor all the same but
    // the F-11. Item 18 of appendix 3 of ТО1 says of it only that CLR and SXT
    // end with a plain write. For MOVB the ground is the ROM: its MOVB into the
    // data buffer of the floppy controller must move the pointer once
    uint16_t dst = 0;
    if (kind != 1) dst = read_operand(dst_op, is_byte);
    else if (is_byte && !dst_op.is_reg && !f11) (void)read_operand(dst_op, true);

    if (m_abort) return true;

    switch (kind) {
    case 1:                                     // MOV / MOVB
        set_nz(src, is_byte);
        set_flag(PDP11::F_V, false);
        if (is_byte && dst_op.is_reg)
            // MOVB into a register sign-extends the byte
            context.R[dst_op.reg] = (uint16_t)(int16_t)(int8_t)(src & 0xFF);
        else
            write_operand(dst_op, is_byte, src);
        break;

    case 2: {                                   // CMP / CMPB, computes src - dst
        uint32_t r = (uint32_t)(src & mask) + (uint32_t)(~dst & mask) + 1;
        uint16_t res = (uint16_t)(r & mask);
        set_nz(res, is_byte);
        set_flag(PDP11::F_V, ((src ^ dst) & (src ^ res) & sign) != 0);
        set_flag(PDP11::F_C, (r & (mask + 1)) == 0);
        break;
    }

    case 3: {                                   // BIT / BITB
        uint16_t res = (uint16_t)(src & dst & mask);
        set_nz(res, is_byte);
        set_flag(PDP11::F_V, false);
        break;
    }

    case 4: {                                   // BIC / BICB
        uint16_t res = (uint16_t)(dst & ~src & mask);
        set_nz(res, is_byte);
        set_flag(PDP11::F_V, false);
        write_operand(dst_op, is_byte, res);
        break;
    }

    case 5: {                                   // BIS / BISB
        uint16_t res = (uint16_t)((dst | src) & mask);
        set_nz(res, is_byte);
        set_flag(PDP11::F_V, false);
        write_operand(dst_op, is_byte, res);
        break;
    }

    default:
        if (op_id == 6) {                       // ADD
            uint32_t r = (uint32_t)src + (uint32_t)dst;
            uint16_t res = (uint16_t)r;
            set_nz(res, false);
            set_flag(PDP11::F_V, (~(src ^ dst) & (src ^ res) & 0x8000) != 0);
            set_flag(PDP11::F_C, r > 0xFFFF);
            write_operand(dst_op, false, res);
        } else {                                // SUB, dst - src
            uint32_t r = (uint32_t)dst + (uint32_t)(uint16_t)(~src) + 1;
            uint16_t res = (uint16_t)r;
            set_nz(res, false);
            set_flag(PDP11::F_V, ((dst ^ src) & (dst ^ res) & 0x8000) != 0);
            set_flag(PDP11::F_C, r <= 0xFFFF);
            write_operand(dst_op, false, res);
        }
        break;
    }

    return true;
}

//----------------------- Single operand instructions -------------------------------//

bool pdp11core::execute_single(uint16_t command, unsigned int & cycles)
{
    unsigned int sop = (command >> 6) & 0777;   // the byte flag is masked out here
    bool is_byte = (command & 0100000) != 0;
    unsigned int spec = command & 077;
    m_dest = true;

    uint32_t mask = is_byte? 0xFFu : 0xFFFFu;
    uint16_t sign = is_byte? 0x0080 : 0x8000;

    // Consumers that bypass read_operand() must check a failed VM2 address
    // before using it. The abort is handled by execute(), with its own bus cycles.
    // JMP and SWAB exist in the word form only
    if (!is_byte && sop == 001) {                       // JMP
        pdp11operand op = decode_operand(spec, false, cycles);
        if (m_abort && has_console) return true;
        cycles += C_JUMP;
        // A jump to a register is an illegal instruction, not a reserved
        // opcode: it traps through vector 4 and not through vector 10
        if (op.is_reg) { cycles += C_TRAP; do_trap(PDP11::V_ILLEGAL); return true; }
        context.R[PDP11::REG_PC] = op.addr;
        return true;
    }

    if (!is_byte && sop == 003) {                       // SWAB
        pdp11operand op = decode_operand(spec, false, cycles);
        cycles += single_op_cycles(op, OP_MODIFY);
        uint16_t dst = read_operand(op, false);
        if (m_abort) return true;
        uint16_t res = (uint16_t)((dst >> 8) | (dst << 8));
        write_operand(op, false, res);
        set_flag(PDP11::F_N, (res & 0x80) != 0);
        set_flag(PDP11::F_Z, (res & 0xFF) == 0);
        set_flag(PDP11::F_V, false);
        set_flag(PDP11::F_C, false);
        return true;
    }

    if (sop < 050 || sop > 067) return false;

    // 064..067 mean different things in the two halves of the opcode space
    if (sop >= 064) {
        if (!is_byte) {
            if (has_console && (sop == 065 || sop == 066)) return false; // VM2: reserved, vector 010
            switch (sop) {
            case 064: {                                 // MARK
                cycles += C_DATI + C_ALU;
                unsigned int nn = spec;
                context.R[PDP11::REG_SP] = (uint16_t)(context.R[PDP11::REG_PC] + nn * 2);
                context.R[PDP11::REG_PC] = context.R[5];
                context.R[5] = pop();
                return true;
            }
            case 065: {                                 // MFPI, one address space here
                pdp11operand op = decode_operand(spec, false, cycles);
                cycles += access_cycles(op, OP_READ) + C_DATO + C_ALU;
                uint16_t v = op.is_reg? context.R[op.reg] : read_word_checked(op.addr);
                if (m_abort) return true;
                push(v);
                set_nz(v, false);
                set_flag(PDP11::F_V, false);
                return true;
            }
            case 066: {                                 // MTPI
                uint16_t v = pop();
                pdp11operand op = decode_operand(spec, false, cycles);
                cycles += C_DATI + access_cycles(op, OP_WRITE) + C_ALU;
                if (m_abort) return true;
                write_operand(op, false, v);
                set_nz(v, false);
                set_flag(PDP11::F_V, false);
                return true;
            }
            default: {                                  // SXT
                pdp11operand op = decode_operand(spec, false, cycles);
                if (m_abort && has_console) return true;
                cycles += single_op_cycles(op, f11? OP_WRITE : OP_MODIFY);
                uint16_t res = get_flag(PDP11::F_N)? 0xFFFF : 0x0000;
                write_operand(op, false, res);
                set_flag(PDP11::F_Z, !get_flag(PDP11::F_N));
                set_flag(PDP11::F_V, false);
                return true;
            }
            }
        } else {
            switch (sop) {
            case 064: {                                 // MTPS
                pdp11operand op = decode_operand(spec, true, cycles);
                cycles += single_op_cycles(op, OP_READ);
                uint16_t v = read_operand(op, true);
                if (m_abort) return true;
                // An immediate operand advances PC before MTPS can freeze CPC.
                if (vm2_sel()) vm2_copy_registers(false);
                m_flags_written = true;
                // The trace bit cannot be set this way
                // and the console bits 10 and 11 of the ВМ1 stay as they are
                context.PSW = (uint16_t)((context.PSW & (PDP11::F_T | 06000)) | (v & 0xFF & ~PDP11::F_T));
                return true;
            }
            case 067: {                                 // MFPS
                pdp11operand op = decode_operand(spec, true, cycles);
                // A read-modify-write cycle on both the ВМ1 and the ВМ2 (the
                // chip models)
                cycles += single_op_cycles(op, OP_MODIFY);
                uint16_t v = (uint16_t)(context.PSW & 0xFF);
                if (op.is_reg)
                    context.R[op.reg] = (uint16_t)(int16_t)(int8_t)(v & 0xFF);
                else {
                    // The read of that read-modify-write cycle
                    (void)read_operand(op, true);
                    if (m_abort) return true;
                    write_operand(op, true, v);
                }
                set_nz(v, true);
                set_flag(PDP11::F_V, false);
                return true;
            }
            default:
                // MFPD/MTPD have no meaning with a single address space
                cycles += C_TRAP;
                do_trap(PDP11::V_RESERVED);
                return true;
            }
        }
    }

    pdp11operand op = decode_operand(spec, is_byte, cycles);
    // TST only reads its operand; everything else in the group reads and
    // writes it in one bus cycle. CLR is counted so too: a DATIO on the ВМ1,
    // while the ВМ2 writes it with a plain DATO (the chip models), and the F-11
    // too (ТО1, appendix 3, item 18)
    cycles += single_op_cycles(op, (sop == 057)? OP_READ
                                 : (sop == 050 && f11)? OP_WRITE : OP_MODIFY);

    // CLR does not read its destination, although the ВМ1 does; CLRB into
    // memory does, a read-modify-write cycle on both chips
    uint16_t dst = (sop == 050 && (f11 || !(is_byte && !op.is_reg)))? 0 : read_operand(op, is_byte);
    if (m_abort) return true;

    switch (sop) {
    case 050:                                           // CLR / CLRB
        write_operand(op, is_byte, 0);
        // As for SXT, a failed DOUT has already restored the pre-instruction PSW.
        set_flag(PDP11::F_N, false);
        set_flag(PDP11::F_Z, true);
        set_flag(PDP11::F_V, false);
        set_flag(PDP11::F_C, false);
        break;

    case 051: {                                         // COM / COMB
        uint16_t res = (uint16_t)(~dst & mask);
        write_operand(op, is_byte, res);
        set_nz(res, is_byte);
        set_flag(PDP11::F_V, false);
        set_flag(PDP11::F_C, true);
        break;
    }

    case 052: {                                         // INC / INCB
        uint16_t res = (uint16_t)((dst + 1) & mask);
        write_operand(op, is_byte, res);
        set_nz(res, is_byte);
        set_flag(PDP11::F_V, (dst & mask) == (uint32_t)(sign - 1));
        break;
    }

    case 053: {                                         // DEC / DECB
        uint16_t res = (uint16_t)((dst - 1) & mask);
        write_operand(op, is_byte, res);
        set_nz(res, is_byte);
        set_flag(PDP11::F_V, (dst & mask) == (uint32_t)sign);
        break;
    }

    case 054: {                                         // NEG / NEGB
        uint16_t res = (uint16_t)((0 - dst) & mask);
        write_operand(op, is_byte, res);
        set_nz(res, is_byte);
        set_flag(PDP11::F_V, (res & mask) == (uint32_t)sign);
        set_flag(PDP11::F_C, (res & mask) != 0);
        break;
    }

    case 055: {                                         // ADC / ADCB
        uint16_t c = get_flag(PDP11::F_C)? 1 : 0;
        uint16_t res = (uint16_t)((dst + c) & mask);
        write_operand(op, is_byte, res);
        set_nz(res, is_byte);
        set_flag(PDP11::F_V, c != 0 && (dst & mask) == (uint32_t)(sign - 1));
        set_flag(PDP11::F_C, c != 0 && (dst & mask) == mask);
        break;
    }

    case 056: {                                         // SBC / SBCB
        uint16_t c = get_flag(PDP11::F_C)? 1 : 0;
        uint16_t res = (uint16_t)((dst - c) & mask);
        write_operand(op, is_byte, res);
        set_nz(res, is_byte);
        //Overflow only when the carry was subtracted from 100000 (200):
        //with C clear the operand stays as it was (checked on the ВМ2 model)
        set_flag(PDP11::F_V, c != 0 && (dst & mask) == (uint32_t)sign);
        set_flag(PDP11::F_C, c != 0 && (dst & mask) == 0);
        break;
    }

    case 057:                                           // TST / TSTB
        set_nz((uint16_t)(dst & mask), is_byte);
        set_flag(PDP11::F_V, false);
        set_flag(PDP11::F_C, false);
        break;

    case 060: {                                         // ROR / RORB
        uint16_t c = get_flag(PDP11::F_C)? 1 : 0;
        uint16_t res = (uint16_t)(((dst & mask) >> 1) | (c * (sign & mask)));
        write_operand(op, is_byte, res);
        set_nz(res, is_byte);
        set_flag(PDP11::F_C, (dst & 1) != 0);
        set_flag(PDP11::F_V, get_flag(PDP11::F_N) != get_flag(PDP11::F_C));
        break;
    }

    case 061: {                                         // ROL / ROLB
        uint16_t c = get_flag(PDP11::F_C)? 1 : 0;
        uint16_t res = (uint16_t)(((dst << 1) | c) & mask);
        write_operand(op, is_byte, res);
        set_nz(res, is_byte);
        set_flag(PDP11::F_C, (dst & sign) != 0);
        set_flag(PDP11::F_V, get_flag(PDP11::F_N) != get_flag(PDP11::F_C));
        break;
    }

    case 062: {                                         // ASR / ASRB
        uint16_t res = (uint16_t)(((dst & mask) >> 1) | (dst & sign));
        write_operand(op, is_byte, res);
        set_nz(res, is_byte);
        set_flag(PDP11::F_C, (dst & 1) != 0);
        set_flag(PDP11::F_V, get_flag(PDP11::F_N) != get_flag(PDP11::F_C));
        break;
    }

    default: {                                          // 063: ASL / ASLB
        uint16_t res = (uint16_t)((dst << 1) & mask);
        write_operand(op, is_byte, res);
        set_nz(res, is_byte);
        set_flag(PDP11::F_C, (dst & sign) != 0);
        set_flag(PDP11::F_V, get_flag(PDP11::F_N) != get_flag(PDP11::F_C));
        break;
    }
    }

    return true;
}

//----------------------- Everything else -------------------------------//

// Shared by execution and the N1806 test for a taken branch in BREG.
bool pdp11core::branch_condition(uint16_t command) const
{
    const bool n = get_flag(PDP11::F_N), z = get_flag(PDP11::F_Z);
    const bool v = get_flag(PDP11::F_V), c = get_flag(PDP11::F_C);
    switch (command & 0177400) {
    case 0000400: return true;                          // BR
    case 0001000: return !z;                            // BNE
    case 0001400: return z;                             // BEQ
    case 0002000: return n == v;                        // BGE
    case 0002400: return n != v;                        // BLT
    case 0003000: return !z && (n == v);                // BGT
    case 0003400: return z || (n != v);                 // BLE
    case 0100000: return !n;                            // BPL
    case 0100400: return n;                             // BMI
    case 0101000: return !c && !z;                      // BHI
    case 0101400: return c || z;                        // BLOS
    case 0102000: return !v;                            // BVC
    case 0102400: return v;                             // BVS
    case 0103000: return !c;                            // BCC / BHIS
    case 0103400: return c;                             // BCS / BLO
    default:      return false;
    }
}

bool pdp11core::execute_misc(uint16_t command, unsigned int & cycles, bool trace)
{
    const unsigned branch = command & 0177400;
    if ((branch >= 0000400 && branch <= 0003400) || (branch >= 0100000 && branch <= 0103400)) {
        do_branch(command, branch_condition(command), cycles);
        return true;
    }

    // EMT and TRAP
    if ((command & 0177400) == 0104000) {
        cycles += C_TRAP;
        do_trap(PDP11::V_EMT);
        return true;
    }
    if ((command & 0177400) == 0104400) {
        cycles += C_TRAP;
        do_trap(PDP11::V_TRAP);
        return true;
    }

    // JSR
    if ((command & 0177000) == 0004000) {
        unsigned int r = (command >> 6) & 7;
        pdp11operand op = decode_operand(command & 077, false, cycles);
        if (m_abort && has_console) return true;
        cycles += C_DATO + C_ALU;
        if (op.is_reg) { cycles += C_TRAP; do_trap(PDP11::V_ILLEGAL); return true; }
        uint16_t target = op.addr;
        // EA side effects have already happened. When SP is also the
        // link, cpu11 drives the stack address itself on DOUT.
        push(r == PDP11::REG_SP && has_console ? uint16_t(context.R[r] - 2) : context.R[r]);
        if (m_abort) return true;
        context.R[r] = context.R[PDP11::REG_PC];
        if (!trace || !trace_jsr_link()) context.R[PDP11::REG_PC] = target;
        return true;
    }

    // XOR
    if ((command & 0177000) == 0074000) {
        unsigned int r = (command >> 6) & 7;
        const uint16_t src = context.R[r]; // VM2 latches before EA side effects
        pdp11operand op = decode_operand(command & 077, false, cycles);
        cycles += C_ALU + access_cycles(op, OP_MODIFY);
        if (!op.is_reg) cycles += C_DST_MEM;
        uint16_t dst = read_operand(op, false);
        if (m_abort) return true;
        uint16_t res = (uint16_t)(dst ^ (has_console ? src : context.R[r]));
        write_operand(op, false, res);
        set_nz(res, false);
        set_flag(PDP11::F_V, false);
        return true;
    }

    // SOB
    if ((command & 0177000) == 0077000) {
        unsigned int r = (command >> 6) & 7;
        context.R[r]--;
        m_last_taken = context.R[r] != 0;
        if (context.R[r] != 0) {
            context.R[PDP11::REG_PC] -= (uint16_t)((command & 077) * 2);
            cycles += C_SOB;
        } else
            cycles += C_SOB_END;
        return true;
    }

    // Extended arithmetic, absent on the 1801ВМ1
    if ((command & 0174000) == 0070000) {
        unsigned int group = (command >> 9) & 3;
        if (!has_eis) { do_trap(PDP11::V_RESERVED); cycles += C_TRAP; return true; }

        unsigned int r = (command >> 6) & 7;
        pdp11operand op = decode_operand(command & 077, false, cycles);
        cycles += access_cycles(op, OP_READ);
        uint16_t src = read_operand(op, false);
        if (m_abort) return true;

        switch (group) {
        case 0: {                                       // MUL
            cycles += f11 ? C_MUL_F11 : C_MUL;
            int32_t product = (int32_t)(int16_t)context.R[r] * (int32_t)(int16_t)src;
            context.R[r] = (uint16_t)(product >> 16);
            m_eis_first = context.R[r];
            if ((r & 1) == 0) context.R[r | 1] = (uint16_t)(product & 0xFFFF);
            else context.R[r] = (uint16_t)(product & 0xFFFF);
            set_flag(PDP11::F_N, product < 0);
            set_flag(PDP11::F_Z, product == 0);
            set_flag(PDP11::F_V, false);
            set_flag(PDP11::F_C, product < -32768 || product > 32767);
            break;
        }
        case 1: {                                       // DIV
            cycles += C_DIV;
            m_last_div_v = true;            // cleared below when it divides
            //A division the ВМ2 refuses (by zero, or a quotient that does
            //not fit) leaves the registers and clears N and Z: Titus' test
            //sums the PSW over 262144 divisions with every N, Z, V, C in,
            //and only that gives its checksums. The ВМ3 keeps them as before
            if (src == 0) {
                if (!vm3) { set_flag(PDP11::F_N, false); set_flag(PDP11::F_Z, false); }
                set_flag(PDP11::F_V, true);
                set_flag(PDP11::F_C, true);
                break;
            }
            //An odd register is both halves of the dividend (R1: R1:R1), and
            //the quotient is what stays in it: the remainder goes first
            //(ВМ2 model: R1 = 3, DIV #7,R1 gives 066667, Titus' test)
            int32_t dividend = (int32_t)(((uint32_t)context.R[r] << 16) | context.R[r | 1]);
            int32_t divisor = (int32_t)(int16_t)src;
            //The one quotient that does not fit into 32 bits either: dividing
            //it is undefined, and on x86 a trap that ends the process
            if (dividend == INT32_MIN && divisor == -1) {
                if (!vm3) { set_flag(PDP11::F_N, false); set_flag(PDP11::F_Z, false); }
                set_flag(PDP11::F_V, true);
                set_flag(PDP11::F_C, false);
                break;
            }
            int32_t quotient = dividend / divisor;
            if (quotient > 32767 || quotient < -32768) {
                if (!vm3) { set_flag(PDP11::F_N, false); set_flag(PDP11::F_Z, false); }
                set_flag(PDP11::F_V, true);
                set_flag(PDP11::F_C, false);
                break;
            }
            context.R[r | 1] = (uint16_t)(dividend % divisor);
            m_eis_first = context.R[r | 1];
            context.R[r] = (uint16_t)quotient;
            m_last_div_v = false;
            set_flag(PDP11::F_N, quotient < 0);
            set_flag(PDP11::F_Z, quotient == 0);
            set_flag(PDP11::F_V, false);
            set_flag(PDP11::F_C, false);
            break;
        }
        case 2: {                                       // ASH
            int shift = (int)(src & 077);
            if (shift > 31) shift -= 64;
            cycles += C_ASH + C_SHIFT * (unsigned int)(shift < 0? -shift : shift);
            m_last_shift = (unsigned int)(shift < 0 ? -shift - 1 : shift);
            m_last_shift_n = shift;
            //Counted in 64 bits and by multiplication: a left shift of a
            //negative value is undefined in C++11, and a right shift by 32
            //of a 32-bit one is too (x86 masks the count, so ASH #-32 left
            //the register as it was instead of filling it with the sign)
            const int64_t value = (int16_t)context.R[r];
            int64_t res;
            if (shift >= 0) {
                res = value * ((int64_t)1 << shift);
                set_flag(PDP11::F_C, shift > 0 && (((value * ((int64_t)1 << (shift - 1))) >> 15) & 1) != 0);
            } else {
                res = value >> (-shift);
                set_flag(PDP11::F_C, ((value >> (-shift - 1)) & 1) != 0);
            }
            context.R[r] = (uint16_t)res;
            set_nz((uint16_t)res, false);
            //V: the sign changed at some point of the shift, which is exactly
            //the result not being its own 16-bit value. Comparing only the
            //first and the last sign missed 040000 shifted by two
            set_flag(PDP11::F_V, (int64_t)(int16_t)(uint16_t)res != res);
            break;
        }
        default: {                                      // ASHC
            int shift = (int)(src & 077);
            if (shift > 31) shift -= 64;
            cycles += C_ASHC + C_SHIFT * (unsigned int)(shift < 0? -shift : shift);
            m_last_shift = (unsigned int)(shift < 0 ? -shift - 1 : shift);
            m_last_shift_n = shift;
            const int64_t value = (int32_t)(((uint32_t)context.R[r] << 16) | context.R[r | 1]);
            int64_t res;
            if (shift >= 0) {
                res = value * ((int64_t)1 << shift);
                set_flag(PDP11::F_C, shift > 0 && (((value * ((int64_t)1 << (shift - 1))) >> 31) & 1) != 0);
            } else {
                res = value >> (-shift);
                set_flag(PDP11::F_C, ((value >> (-shift - 1)) & 1) != 0);
            }
            context.R[r] = (uint16_t)(((uint32_t)res >> 16) & 0xFFFF);
            m_eis_first = context.R[r];
            context.R[r | 1] = (uint16_t)((uint32_t)res & 0xFFFF);
            set_flag(PDP11::F_N, ((uint32_t)res & 0x80000000u) != 0);
            set_flag(PDP11::F_Z, ((uint32_t)res) == 0);
            //As for ASH: the sign changed somewhere along the shift
            set_flag(PDP11::F_V, (int64_t)(int32_t)(uint32_t)res != res);
            break;
        }
        }
        return true;
    }

    // RTS
    if ((command & 0177770) == 0000200) {
        cycles += C_DATI + C_ALU;
        unsigned int r = command & 7;
        context.R[PDP11::REG_PC] = context.R[r];
        context.R[r] = pop();
        return true;
    }

    // Condition code operations, 000240 is NOP
    if ((command & 0177740) == 0000240) {
        cycles += C_ALU;
        uint16_t flags = (uint16_t)(command & 017);
        m_flags_written = true;
        if ((command & 020) != 0) context.PSW |= flags;
        else context.PSW &= ~flags;
        return true;
    }

    // No operand instructions
    switch (command) {
    case 0000000:                                       // HALT
        cycles += C_HALT;
        // HALT uses offset 0170, giving vector 160170 on the УК-НЦ.
        enter_halt_mode((uint16_t)(vm2_sel()? 0170 : (halt_vector & 0377)));
        return true;
    case 0000001:                                       // WAIT
        cycles += C_IDLE;
        context.halted = true;
        return true;
    case 0000002: {                                     // RTI
        cycles += 2 * C_DATI + C_ALU;
        const uint16_t pc = pop();
        if (m_abort && has_console) return true;
        context.R[PDP11::REG_PC] = pc;
        const uint16_t psw = pop();
        if (m_abort && has_console) return true;
        load_psw_return(psw);
        // On the ВМ1, RTI and RTT clear bits 10 and 11 regardless of the
        // stacked PSW. Both leave console mode just as START does.
        if (vm1_console) vm1_leave_console_psw();
        return true;
    }
    case 0000003:                                       // BPT
        cycles += C_TRAP;
        do_trap(PDP11::V_BPT);
        return true;
    case 0000004:                                       // IOT
        cycles += C_TRAP;
        do_trap(PDP11::V_IOT);
        return true;
    case 0000005:                                       // RESET
        // INIT for the peripherals is driven by the emulator device
        cycles += has_console ? C_RESET_VM2 : C_RESET;
        on_bus_init();
        return true;
    case 0000006: {                                     // RTT
        cycles += 2 * C_DATI + C_ALU;
        const uint16_t pc = pop();
        if (m_abort && has_console) return true;
        context.R[PDP11::REG_PC] = pc;
        const uint16_t psw = pop();
        if (m_abort && has_console) return true;
        load_psw_return(psw);
        if (vm1_console) vm1_leave_console_psw();
        // VM1 (chip description, microcode 6A): RTT fetches the next
        // instruction without polling. Neither an interrupt nor a trace
        // trap can intervene between RTT and that instruction.
        if (vm1_console) m_no_poll = true;
        // N1806 PLI ignores normal requests at RTT only with old or new T.
        // Keep this distinct from STEP (the PFITST collision).
        else if (vm1806 && vm2_sel()) m_no_trace = trace || get_flag(PDP11::F_T);
        else if (!has_console) m_no_trace = true;
        return true;
    }
    default:
        break;
    }

    // The ВМ2 monitor uses console instructions in HALT mode to edit the
    // shadow registers КРСК/КРСП, access the interrupted program's memory
    // and resume it. These opcodes are reserved in ВМ2 USER mode.
    // The УК-НЦ monitor ROM defines the following mnemonics and opcodes.
    //   $RUN$ 12  $STEP$ 16  $MFPM$ 21  $MFPC$ 22  $MFPS$ 24
    //   $MTPM$ 31  $MTPC$ 32  $MTPS$ 34
    if (has_console && context.halt_mode) {
        switch (command) {
        case 0000010:                                   // RUN (decoder matches 10-13)
        case 0000011:
        case 0000012:
        case 0000013:
        case 0000014:                                   // STEP (14-17)
        case 0000015:
        case 0000016:
        case 0000017:
            // Resume the interrupted program by restoring PC and PSW from
            // the shadows. STEP skips the interrupt poll before the first
            // instruction, just as RTT does on the ВМ1. A held HALT request
            // therefore cannot preempt that instruction. STEP does not
            // automatically return to the console afterwards (see the ВМ1
            // description). The KCGD81/KCGD82 loaders rely on this. Their
            // console code points КРСК at the decoder and starts it with
            // STEP. The original УК-НЦ implementation assumed a return after
            // one instruction and prevented even that instruction from running.
            cycles += C_HALT;
            context.R[PDP11::REG_PC] = context.console_pc;
            m_step_pending = false;
            if ((command & 014) == 014) m_no_poll = true;
            // Bit 8 of КРСП restores the mode (zero for a USER program).
            if (vm2_sel()) {
                load_psw_word((uint16_t)context.console_psw);
                m_flags_written = true;
            } else {
                context.PSW = context.console_psw;
                context.halt_mode = false;
                on_halt_mode(false);
            }
            return true;
        case 0000021: {                                 // MFPM: (R5)+ -> R0
            cycles += C_DATI + C_ALU;
            // The УК-НЦ ROM describes both instructions as
            // "(R5)+ --> R0 (USER mode)". MFPM and MTPM access the
            // interrupted program's address space. On the УК-НЦ the CPU
            // monitor uses them to reach the channels at 177560-177566.
            // The same addresses select RAM in console mode. Switch the
            // external mode signal to USER for the data cycle alone,
            // just as the CPU does on its mode pin.
            on_halt_mode(false);
            const uint16_t value = read_word_checked(context.R[5]);
            if (!m_abort) context.R[0] = value;
            on_halt_mode(true);
            context.R[5] += 2;
            return true;
        }
        case 0000030: {
            // Normalization. The УК-НЦ monitor has no mnemonic for 030
            // and cpu11 labels it "unknown". In the chip model R0 counts
            // shifts from zero. While R2 bit 7 is clear and R0 < 0200,
            // shift the low byte of R2 and all of R3 left, feeding C into
            // bit 0 of both. Shift R1 left with zero fill. After any shifts,
            // sign-extend the byte in R2. Set Z if the count is zero and
            // clear N, V and C. Alex_K's C030 on hardware and the chip model
            // give 24 clocks per shift. The fixed cost was fitted to C030 and P030.
            if (vm3) break;
            const unsigned int c = get_flag(PDP11::F_C) ? 1 : 0;
            unsigned int lo = context.R[2] & 0377;
            unsigned int n = 0;
            while (!(lo & 0200) && n < 0200) {
                lo = ((lo << 1) | c) & 0377;
                context.R[3] = (uint16_t)((context.R[3] << 1) | c);
                context.R[1] = (uint16_t)(context.R[1] << 1);
                n++;
            }
            if (n != 0) context.R[2] = (uint16_t)((lo & 0200) ? (0177400 | lo) : lo);
            context.R[0] = (uint16_t)n;
            set_flag(PDP11::F_N, false);
            set_flag(PDP11::F_Z, n == 0);
            set_flag(PDP11::F_V, false);
            set_flag(PDP11::F_C, false);
            cycles += 8 + 24 * n;
            return true;
        }
        case 0000031: {                                 // MTPM: R0 -> -(R5)
            cycles += C_DATO + C_ALU;
            context.R[5] -= 2;
            on_halt_mode(false);
            write_word_checked(context.R[5], context.R[0]);
            on_halt_mode(true);
            return true;
        }
        case 0000020:                                   // RSEL, R0 <- startup register
            // The board register answers this unaddressed read.
            cycles += C_DATI;
            context.R[0] = (uint16_t)una_value;
            return true;
        case 0000022:                                   // MFPC: КРСК -> R0
        case 0000023:                                   // (decoder matches 22-23)
            cycles += C_ALU;
            context.R[0] = context.console_pc;
            return true;
        case 0000024:                                   // MFPS: КРСП -> R0
        case 0000025:                                   // (decoder matches 24-27)
        case 0000026:
        case 0000027:
            cycles += C_ALU;
            context.R[0] = context.console_psw;
            return true;
        case 0000032:                                   // MTPC: R0 -> КРСК
        case 0000033:                                   // (decoder matches 32-33)
            cycles += C_ALU;
            context.console_pc = context.R[0];
            return true;
        case 0000034:                                   // MTPS: R0 -> КРСП
        case 0000035:                                   // (decoder matches 34-37)
        case 0000036:
        case 0000037:
            cycles += C_ALU;
            context.console_psw = vm1806 ? context.R[0] & 0777 : context.R[0];
            return true;
        default:
            break;
        }
    }

    // START (000010-000013) and STEP (000014-000017) belong to the console
    // (halt) mode. Outside it the ВМ1 returns from the console exception,
    // the ВМ2 takes the reserved instruction trap through 010, and anything
    // else enters the halt mode as HALT does.
    if (command >= 0000010 && command <= 0000017) {
        cycles += C_HALT;
        // The ВМ1 returns from a console exception much like RTI or RTT.
        // It reads PC and PSW from 0177674/0177676 and clears bit 3 of
        // 0177716. On a plain БК the missing locations cause timeout trap 004.
        if (vm1_console) {
            vm1_console_return(command >= 0000014);
            return true;
        }
        // The ВМ2 treats console instructions in USER mode as reserved
        // and traps through 010 (bkbtl-doc, "1801vm1 vs 1801vm2").
        if (has_console) {
            cycles += C_TRAP;
            do_trap(PDP11::V_RESERVED);
            m_last_trapped = true;
            return true;
        }
        enter_halt_mode((uint16_t)(halt_vector & 0377));
        return true;
    }

    return false;
}

//----------------------- Main loop -------------------------------//

unsigned int pdp11core::execute()
{
    unsigned int cycles = 0;

    m_last_kind = LAST_IDLE;
    m_last_trapped = false;
    m_last_console = false;
    m_last_iako = false;
    m_last_iako_timeout = false;
    if (context.stop) return C_IDLE;

    // On the ВМ2 the low PSW byte holds the condition codes, T and priority.
    // Bit 8 lives in context.halt_mode. The chip has no higher bits. Without
    // this mask a full word loaded by RTI, a vector fetch or RUN from КРСП
    // could leak high bits onto the trap stack or into КРСП on console entry.
    // FIS test 791403 on the ФОДОС disk found 004012 on the stack instead of 012.
    if (has_console) context.PSW &= 0377;

    // STEP and ВМ1 RTT set m_no_poll to skip the next interrupt poll.
    // Only old snapshots can supply m_step_pending.
    const bool no_poll = m_no_poll || deferred_rtt();
    m_no_poll = false;

    // F-11 WAIT with T set suppresses the trace trap. Only a short АИП
    // pulse wakes the CPU (Система команд, section 6.5 and appendix 3, item 8).
    if (f11 && context.halted && !is_aclo && get_flag(PDP11::F_T)) return C_IDLE;

    if (!m_step_pending && !no_poll && check_interrupts(cycles)) { m_last_kind = LAST_INTERRUPT; return cycles; }

    if (context.halted) return C_IDLE;          // WAIT, idling until an interrupt

    m_last_kind = LAST_INSN;

    bool trace = get_flag(PDP11::F_T) && (!m_no_trace || vm1806);
    m_flags_written = false;
    const unsigned int traps_before = m_trap_count;
    const uint16_t psw_before = context.PSW;
    m_no_trace = false;

    m_abort = false;
    if (vm3) {
        // SR2 tracks the instruction address until an abort freezes it.
        m_mmu_abort = false;
        m_psw_written = false;
        m_yellow = false;
        m_inc_count = 0;
        m_dest = false;
    }
    const uint16_t fetch_pc = context.R[PDP11::REG_PC];
    m_history[m_history_pos++ & (HISTORY_SIZE - 1)] = context.R[PDP11::REG_PC];
    cycles += C_DATI;                           // reading the instruction
    uint16_t command = fetch();
    if (!m_abort) m_vm2_timeout = false;
    // Until an abort freezes SR2, it holds the address of the last
    // successfully fetched instruction (FKTHB0 test 35).
    if (vm3 && !m_abort && (m_sr0 & 0160000) == 0) m_sr2 = fetch_pc;
    m_last_command = command;
    // RCPC and START already see the incremented PC at priority zero.
    if (vm2_sel()) vm2_copy_registers(false);

    // On the ВМ2, FADD/FSUB/FMUL/FDIV enter the console through vector 010
    // for software emulation. On the УК-НЦ the peripheral processor installs
    // the handler in CPU RAM. SEL bit 7 indicates that the handler is absent,
    // making these opcodes reserved. Without software FIS, УК-НЦ disk BASIC
    // reports "Ошибка" on every operation.
    if (vm2_sel() && (command & 0177740) == 0075000 && !m_abort) {
        cycles += C_TRAP;
        if (halt_sel & 0200) {
            // Use the usual reserved instruction trap template for timing = vm2.
            do_trap(PDP11::V_RESERVED);
            m_last_trapped = true;
        } else {
            // Software FIS enters the console without triggering catch(halt).
            on_fis_entry();
            enter_halt_mode(010, false);
        }
        return cycles;
    }

    bool handled = false;
    if (vm3 && !m_abort) handled = vm3_execute(command, cycles);
    if (!handled && !m_abort) {
        handled = execute_double(command, cycles);
        if (!handled) handled = execute_single(command, cycles);
        if (!handled) handled = execute_misc(command, cycles, trace);
    }
    if (vm3 && m_psw_written && !m_abort) context.PSW = m_psw_value;
    // On the ВМ2 and ВМ3, as on the PDP-11, RTI restoring T triggers a trace
    // trap immediately. RTT defers it by one instruction. The КЦГД factory
    // test (KC.SAV, error 15) checks this on the ВМ2 and FKABD0 on the ВМ3.
    // The ВМ1 follows the same rule. RTI ends with an interrupt poll
    // (microcode 2F-11), which RTT and STEP skip.
    if (command == 2 && (vm3 || has_console || vm1_console) &&
        (!context.halt_mode || (vm1806 && vm2_sel())) && get_flag(PDP11::F_T)) trace = true;
    if ((command & 0177770) == 010 && vm1806 && vm2_sel()) {
        // START tests old OR new T. STEP always bypasses the poll.
        trace = !(command & 4) && (trace || get_flag(PDP11::F_T));
    }
    // VM2: RTT suppresses the old T too.
    if (has_console && command == 0000006) trace = false;
    // BPT, IOT, EMT and TRAP suppress the following trace trap. See FKABD0
    // test 101 on the ВМ3 and case 060 of test 791404 on the ФОДОС disk
    // for the ВМ2 (RTT followed by IOT).
    if (vm3 && (command == 0000003 || command == 0000004 || (command & 0177000) == 0104000)) trace = false;
    // VM2: decoding may already have taken 004 (register JMP/JSR) or 010.
    // Check entry itself, including a fault while saving the frame.
    // m_last_trapped selects timing templates and misses some traps.
    if (has_console && m_trap_count != traps_before) trace = false;
    // VM2: HALT has already saved T in CPS and accepted the console vector.
    // Do not take 014 again for the interrupted program's T.
    if (command == 0000000 && vm2_sel()) trace = false;
    // VM2 stays in WAIT until interrupted. The interrupt frame preserves T.
    if ((has_console || f11) && context.halted) trace = false;

    if (m_abort) {
        // VM2 commits condition codes only after the operand cycle has
        // succeeded. Keep addressing side effects and any trap frame.
        if (has_console && m_trap_count == traps_before) context.PSW = psw_before;
        cycles += C_TRAP;
        if (vm3)
            while (m_inc_count > 0) {
                m_inc_count--;
                context.R[m_inc_reg[m_inc_count]] -= m_inc_step[m_inc_count];
            }
        if (vm1_console) { m_abort = false; vm1_timeout(0); }
        else if (vm3 && m_mmu_abort) { m_mmu_abort = false; do_trap(PDP11::V_MMU); }
        else if (vm2_sel()) { vm2_copy_registers(false); vm2_bus_error(); }
        else do_trap(PDP11::V_BUS_ERROR);
        m_last_trapped = true;
    } else if (!handled) {
        cycles += C_TRAP;
        do_trap(PDP11::V_RESERVED);
        m_last_trapped = true;
    } else if (vm3 && m_yellow) {
        cycles += C_TRAP;
        m_yellow_trap = true;
        do_trap(PDP11::V_BUS_ERROR);
        m_yellow_trap = false;
        m_last_trapped = true;
    } else if (trace) {
        if (vm2_sel()) vm2_copy_registers(m_flags_written);
        m_trace_cycles = cycles;
        cycles += C_TRAP;
        do_trap(PDP11::V_BPT);
        m_trace_cycles = 0;
        m_last_trapped = true;
    }

    // Commit the final PC and flags, including a newly unmasked PSW.
    if (vm2_sel()) vm2_copy_registers(m_flags_written);

    // Compatibility with old snapshots only. STEP no longer sets
    // m_step_pending. In those snapshots the instruction started by
    // STEP has now finished. Return to the console through the HALT
    // vector. The monitor uses one handler for all 160xxx vectors
    // and determines whether a step or a halt caused the entry.
    if (m_step_pending) {
        m_step_pending = false;
        cycles += C_HALT;
        enter_halt_mode((uint16_t)(vm2_sel()? 0170 : (halt_vector & 0377)));
    }

    return cycles;
}
