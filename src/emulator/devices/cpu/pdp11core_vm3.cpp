// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: К1801ВМ3 and КМ1811ВМ1 part of the PDP-11 core: modes, MMU, halt mode

#include "pdp11core.h"

// The К1801ВМ3 most closely resembles the PDP-11/34, as the authors of
// the chip reconstruction also observe (github.com/1801BM1/cpu11, vm3).
// Kernel and user modes have separate stack pointers. PSW bits 7-5 hold
// priority levels 0-7. The KT11-D MMU has eight PAR/PDR pairs per mode.
// As on the F-11, SR3 bit 4 enables 22-bit addressing. The MMU registers
// and the PSW at 177776 are on the chip, so accesses to them never reach
// the external bus.
//
// The ВМ3 enters console mode differently from the ВМ2. A kernel HALT,
// a request on the HALT line or a double bus fault sets the console SP
// to 100000, pushes PSW and PC and starts execution at 0. Addresses
// 000000-077777 select the board's shadow memory via SEL (physical address
// bit 22 here).
// The HPAR window (register 172512) spans 100000-137777 and the I/O page
// spans 140000-177777. Each range maps its 8 KiB window twice. Interrupts
// are masked. A bus timeout takes vector 004 in shadow memory without
// pushing a stack frame. RTI or RTT returns to the program. See haltm.mac
// and hdl/vm3/vm3_wb.v in the forth32 replica (wb_adr[22] <= hmod & ~ba[15],
// parh_sel).
//
// For the КМ1811ВМ1 (F-11, f11), see the Э-85 manuals, ТО1 appendix 3
// and ТО2 section 4.2.2. The F-11 has no shadow memory, HPAR or maintenance
// mode. Unused SR3 bits read as zero. Odd word addresses do not trap and
// PSW bits 8-11 are discarded. A double bus fault while stacking a trap
// frame takes vector 004 and saves PC at 0 and PSW at 2. The F-11 uses
// ODT microcode on the serial line at 177560. Until ODT is emulated, a
// kernel HALT or an external halt request simply stops the CPU. Appendix 3
// lists vector 010 for JMP R. The ROM self-test expects 004, so the core
// uses the same vector as on the ВМ3.

namespace {
    // Keep these cycle counts in sync with pdp11core.cpp.
    const unsigned int C_ALU   = 1;
    const unsigned int C_RESET = 30;
}

#define VM3_IO      017760000u      // base of the I/O page in the 22-bit address space
#define VM3_SEL     020000000u      // SEL selects console shadow memory

#define SR0_NR      0100000         // nonresident page
#define SR0_PL      0040000         // page length violation
#define SR0_RO      0020000         // write to a read-only page
#define SR0_ABORTS  (SR0_NR | SR0_PL | SR0_RO)
#define SR0_WRITE   0160401         // writable SR0 bits for aborts, maintenance and MMU enable
#define SR0_WRITE_F11 0160001       // the F-11 reserves bits 7-12
#define PDR_WRITE   0077416         // page length, expansion direction and access control
#define PDR_W       0000100         // page written

void pdp11core::get_vm3(uint16_t * out) const
{
    unsigned int n = 0;
    for (int i = 0; i < 4; i++) out[n++] = m_sp[i];
    for (int s = 0; s < 2; s++) for (int i = 0; i < 8; i++) out[n++] = m_par[s][i];
    for (int s = 0; s < 2; s++) for (int i = 0; i < 8; i++) out[n++] = m_pdr[s][i];
    out[n++] = m_sr0; out[n++] = m_sr2; out[n++] = m_sr3; out[n++] = m_hpar;
    out[n++] = m_hsp;
}

void pdp11core::set_vm3(const uint16_t * in)
{
    unsigned int n = 0;
    for (int i = 0; i < 4; i++) m_sp[i] = in[n++];
    for (int s = 0; s < 2; s++) for (int i = 0; i < 8; i++) m_par[s][i] = in[n++];
    for (int s = 0; s < 2; s++) for (int i = 0; i < 8; i++) m_pdr[s][i] = in[n++];
    m_sr0 = in[n++]; m_sr2 = in[n++]; m_sr3 = in[n++]; m_hpar = in[n++];
    m_hsp = in[n++];
}

// Translate a virtual address to a physical address. Debugger probes
// neither raise faults nor update SR0 or the page's write status.
uint32_t pdp11core::vm3_translate(uint16_t va, bool write, bool probe)
{
    if (context.halt_mode) {
        if (va < 0100000) return VM3_SEL | va;
        if (va < 0140000) return (((uint32_t)m_hpar << 6) + (va & 017777)) & 017777777u;
        return VM3_IO + (va & 017777);
    }

    // With the MMU off, maintenance mode relocates only destination data accesses.
    if ((m_sr0 & 1) == 0 && !((m_sr0 & 0400) && m_dest && !m_stream))
        return (va >= 0160000) ? VM3_IO + (va & 017777) : va;

    const unsigned int mode = (m_space >= 0) ? (unsigned int)m_space : vm3_mode();
    const unsigned int page = va >> 13;
    unsigned int reason = 0;
    unsigned int set = 0;
    if (mode == 0) set = 0;
    else if (mode == 3) set = 1;
    else reason = SR0_NR;                   // the chip implements neither mode 1 nor mode 2

    if (reason == 0) {
        // Check each condition independently. A reference beyond the end
        // of a nonresident page sets both NR and PL in SR0. The PDP-11/34
        // diagnostic FKABD0 expects 140003.
        const uint16_t pdr = m_pdr[set][page];
        const unsigned int acf = (pdr >> 1) & 3;
        const unsigned int block = (va >> 6) & 0177;
        const unsigned int plf = (pdr >> 8) & 0177;
        if (acf == 0 || acf == 2) reason |= SR0_NR;
        if ((pdr & 010) ? (block < plf) : (block > plf)) reason |= SR0_PL;
        if (write && acf == 1) reason |= SR0_RO;
    }

    if (reason != 0) {
        // A probe cannot signal failure via m_abort. Zero is a valid address.
        if (probe) return UINT32_MAX;
        // The first abort freezes SR0 and SR2 until software clears
        // the abort bits in SR0.
        if ((m_sr0 & SR0_ABORTS) == 0)
            m_sr0 = (uint16_t)((m_sr0 & 0000401) | reason | (mode << 5) | (page << 1));
        m_mmu_abort = true;
        m_abort = true;
        return 0;
    }

    // Until an abort freezes SR0, it records the page and mode of the last
    // translated access. In FKTHB0 test 44, reading SR0 itself reports page 7.
    if (!probe && (m_sr0 & SR0_ABORTS) == 0)
        m_sr0 = (uint16_t)((m_sr0 & ~0156) | (mode << 5) | (page << 1));
    // A probe from the debugger thread must preserve the pending write's PDR.
    if (!probe) m_w_pdr = write ? &m_pdr[set][page] : nullptr;
    uint32_t pa = ((uint32_t)m_par[set][page] << 6) + (va & 017777);
    if (m_sr3 & 020)
        pa &= 017777777u;
    else {
        pa &= 0777777u;
        if (pa >= 0760000u) pa = VM3_IO + (pa & 017777);
    }
    return pa;
}

// Return true if an on-chip register handled the access.
bool pdp11core::vm3_register(uint32_t pa, bool write, bool byte, uint16_t &value)
{
    if (pa < VM3_IO || pa >= VM3_SEL) return false;
    const unsigned int a = (pa - VM3_IO) | 0160000;      // 16-bit I/O page address
    uint16_t * reg = nullptr;
    uint16_t wmask = 0177777;
    uint16_t cur = 0;
    bool psw = false;
    bool par = false;

    if (a >= 0172300 && a <= 0172317)      { reg = &m_pdr[0][(a >> 1) & 7]; wmask = PDR_WRITE; }
    else if (a >= 0172340 && a <= 0172357) { reg = &m_par[0][(a >> 1) & 7]; par = true; }
    else if (a >= 0177600 && a <= 0177617) { reg = &m_pdr[1][(a >> 1) & 7]; wmask = PDR_WRITE; }
    else if (a >= 0177640 && a <= 0177657) { reg = &m_par[1][(a >> 1) & 7]; par = true; }
    else if ((a & ~1u) == 0177572) { reg = &m_sr0; wmask = f11 ? SR0_WRITE_F11 : SR0_WRITE; }
    else if ((a & ~1u) == 0177574) { if (!write) value = 0; return true; }
    else if ((a & ~1u) == 0177576) { if (!write) value = m_sr2; return true; }
    else if (!f11 && (a & ~1u) == 0172512) { reg = &m_hpar; par = true; }
    else if ((a & ~1u) == 0172516) {
        if (!write) {
            // Unused SR3 bits read as ones on the ВМ3 and zeros on the F-11.
            value = (uint16_t)((f11 ? 0 : 0177717) | (m_sr3 & 060));
            return true;
        }
        reg = &m_sr3;
        wmask = 060;
    }
    else if ((a & ~1u) == 0177776) { psw = true; }
    else return false;

    cur = psw ? context.PSW : *reg;
    if (!write) {
        // In 18-bit mode the ВМ3 returns only the low 12 bits of PAR and
        // HPAR. Console mode always exposes all 16 bits, as does the F-11
        // for its PARs.
        if (par && !f11 && (m_sr3 & 020) == 0 && !context.halt_mode) cur &= 07777;
        value = cur;
        return true;
    }

    uint16_t v = value;
    if (byte) v = (a & 1) ? (uint16_t)((cur & 0x00FF) | ((value & 0xFF) << 8))
                          : (uint16_t)((cur & 0xFF00) | (value & 0xFF));
    if (psw) {
        // Writing the PSW at 177776 preserves the trace bit (T).
        vm3_set_psw((uint16_t)((v & ~PDP11::F_T) | (context.PSW & PDP11::F_T)));
        m_psw_written = true;
        m_psw_value = context.PSW;
        return true;
    }
    *reg = (uint16_t)((cur & ~wmask) | (v & wmask));
    // Writing a PDR clears its W bit.
    if (wmask == PDR_WRITE) *reg &= ~PDR_W;
    return true;
}

uint16_t pdp11core::vm3_read(uint16_t va, bool byte)
{
    // Once an access fails, the instruction issues no further bus cycles.
    if (m_abort) return 0;
    // Only the ВМ3 traps on odd word addresses. The F-11 clears bit 0 here.
    // The ВМ1 and ВМ2 pass the address to the bus in read_word_checked().
    if (!byte && (va & 1)) {
        if (!f11) { m_abort = true; return 0; }
        va &= ~1u;
    }
    const bool was = m_abort;
    m_abort = false;
    const uint32_t pa = vm3_translate(va, false);
    if (m_abort) return 0;
    m_abort = was;
    uint16_t v = 0;
    if (vm3_register(pa, false, byte, v))
        return byte ? (uint16_t)(((va & 1) ? (v >> 8) : v) & 0xFF) : v;
    return byte ? read_byte(pa) : read_word(pa);
}

void pdp11core::vm3_write(uint16_t va, uint16_t value, bool byte)
{
    if (m_abort) return;
    if (!byte && (va & 1)) {
        if (!f11) { m_abort = true; return; }
        va &= ~1u;
    }
    const bool was = m_abort;
    m_abort = false;
    m_w_pdr = nullptr;
    const uint32_t pa = vm3_translate(va, true);
    if (m_abort) return;
    m_abort = was;
    uint16_t v = value;
    // Set W in the mapping PDR before the write. A write to a PDR then
    // clears its own W bit. A PSW write sets W (FKTHB0 test 30), while an
    // SR0 write leaves it unchanged (test 32).
    if (m_w_pdr != nullptr && (pa & ~1u) != VM3_IO + (0177572 - 0160000)) *m_w_pdr |= PDR_W;
    if (vm3_register(pa, true, byte, v)) return;
    if (byte) write_byte(pa, (uint8_t)value);
    else write_word(pa, value);
}

// PSW bit 15 selects the stack pointer. Modes 00 and 01 use the kernel
// SP, while 10 and 11 use the user SP. In console mode an explicit SP
// operand still follows the PSW. Implicit stack operations use m_hsp.
void pdp11core::vm3_set_psw(uint16_t value)
{
    if (f11) value &= 0170377;
    const unsigned int old = vm3_sp_index(vm3_mode());
    const unsigned int now = vm3_sp_index((value >> 14) & 3);
    if (old != now) {
        m_sp[old] = context.R[PDP11::REG_SP];
        context.R[PDP11::REG_SP] = m_sp[now];
    }
    context.PSW = value;
}

// For traps and interrupts outside console mode, read the vector in
// kernel space. A failed vector fetch enters the console on the ВМ3 and
// stops the F-11. Otherwise the new PSW selects the mode and stack. Save
// the old mode in bits 13-12 before pushing the interrupted program's
// PSW and PC. A fault on either push is a double fault.
void pdp11core::vm3_trap(uint16_t vector)
{
    note_trap(vector, context.R[PDP11::REG_PC]);
    context.halted = false;
    m_dest = false;

    if (context.halt_mode) {
        // In console mode fetch the vector from shadow memory and skip the pushes.
        m_abort = false;
        const uint16_t pc = vm3_read(vector, false);
        const uint16_t psw = vm3_read((uint16_t)(vector + 2), false);
        m_abort = false;
        m_mmu_abort = false;
        context.R[PDP11::REG_PC] = pc;
        vm3_set_psw(psw);
        return;
    }

    const uint16_t old_psw = context.PSW;
    const uint16_t old_pc = context.R[PDP11::REG_PC];
    const unsigned int old_mode = vm3_mode();

    m_abort = false;
    m_mmu_abort = false;
    m_space = 0;
    const uint16_t pc = vm3_read(vector, false);
    const uint16_t psw = vm3_read((uint16_t)(vector + 2), false);
    m_space = -1;
    if (m_abort) {
        m_abort = false;
        m_mmu_abort = false;
        vm3_enter_halt();
        return;
    }

    vm3_set_psw((uint16_t)((psw & ~030000) | (old_mode << 12)));
    m_in_trap = true;
    push(old_psw);
    if (!m_abort) push(old_pc);
    m_in_trap = false;
    if (m_abort) {
        // The first MMU abort while pushing a frame takes vector 250
        // with the PSW already loaded from the original vector (FKTHB0
        // test 45). A second such abort or a bus timeout during a push
        // sends the ВМ3 to the console.
        const bool mmu = m_mmu_abort;
        m_abort = false;
        m_mmu_abort = false;
        if (mmu && m_trap_depth == 0) {
            m_trap_depth++;
            vm3_trap(PDP11::V_MMU);
            m_trap_depth--;
        } else if (f11) {
            // The F-11 takes vector 004 and sets SP to 4, leaving PC at 0
            // and PSW at 2 (ТО1, appendix 3, item 9). Fetching 004 here
            // bypasses note_trap(), so scripts still see the original vector.
            m_space = 0;
            const uint16_t pc4 = vm3_read(PDP11::V_BUS_ERROR, false);
            const uint16_t psw4 = vm3_read((uint16_t)(PDP11::V_BUS_ERROR + 2), false);
            m_space = -1;
            vm3_set_psw((uint16_t)((psw4 & ~030000) | (old_mode << 12)));
            context.R[PDP11::REG_SP] = 4;
            m_in_trap = true;
            push(old_psw);
            push(old_pc);
            m_in_trap = false;
            m_abort = false;
            m_mmu_abort = false;
            context.R[PDP11::REG_PC] = pc4;
        } else
            vm3_enter_halt();
        return;
    }
    context.R[PDP11::REG_PC] = pc;

    // If the frame takes the kernel stack into the yellow zone below 0400,
    // take vector 004 before the first handler runs. Skip this check while
    // entering the yellow zone trap itself.
    if (!m_yellow_trap && vm3_mode() == 0 && context.R[PDP11::REG_SP] < 0400) {
        m_yellow_trap = true;
        vm3_trap(PDP11::V_BUS_ERROR);
        m_yellow_trap = false;
    }
}

void pdp11core::vm3_enter_halt(bool report)
{
    // Report the panel's ОСТ switch, HALT and double faults to the
    // debugger. Starting in console mode after reset is silent.
    if (report) report_halt();
    snapshot_history();
    m_step_pending = false;
    // Without F-11 ODT, HALT leaves the PC at the next instruction.
    if (f11) {
        context.stop = true;
        return;
    }
    // PSW 0340 selects kernel mode, so an explicit SP names the kernel SP.
    const uint16_t psw = context.PSW;
    const uint16_t pc = context.R[PDP11::REG_PC];
    vm3_set_psw(0340);
    if (!context.halt_mode) {
        context.halt_mode = true;
        on_halt_mode(true);
    }
    // Even HALT inside the console resets the console stack. The monitor
    // reads the saved PSW at 077776 and PC at 077774 in shadow memory.
    m_abort = false;
    m_hsp = 0100000;
    m_in_trap = true;
    push(psw);
    push(pc);
    m_in_trap = false;
    m_abort = false;
    m_mmu_abort = false;
    context.R[PDP11::REG_PC] = 0;
    context.halted = false;
}

// RTI and RTT leave console mode and restore the program's stack pointer.
// In user mode the saved PSW cannot raise privilege or change priority.
void pdp11core::vm3_return(uint16_t pc, uint16_t psw)
{
    context.R[PDP11::REG_PC] = pc;
    if (context.halt_mode) {
        context.halt_mode = false;
        on_halt_mode(false);
        vm3_set_psw(psw);
        return;
    }
    if (vm3_mode() == 3)
        psw = (uint16_t)((psw & 037) | (context.PSW & 07740) | ((psw | context.PSW) & 0170000));
    vm3_set_psw(psw);
}

bool pdp11core::vm3_interrupts(unsigned int & cycles)
{
    if (context.halt_mode) return false;

    if (halt_pin || is_halt_req) {
        is_halt_req = false;
        vm3_enter_halt();
        cycles += C_TRAP;
        return true;
    }
    if (is_aclo) {
        is_aclo = false;
        vm3_trap(PDP11::V_POWER_FAIL);
        cycles += C_TRAP;
        return true;
    }

    // The timer (IRQ2) has priority 6 and bus devices (VIRQ) have priority 4.
    const unsigned int priority = (context.PSW >> 5) & 7;
    if (is_irq2 && priority < 6) {
        is_irq2 = false;
        vm3_trap(PDP11::V_IRQ2);
        cycles += C_TRAP;
        return true;
    }
    if (is_virq && priority < 4) {
        is_virq = false;
        m_last_iako = true;
        const uint16_t vector = virq_vector;
        vm3_trap(vector);
        on_virq_ack(vector);
        cycles += C_TRAP;
        return true;
    }
    return false;
}

void pdp11core::vm3_reset()
{
    for (int i = 0; i < 4; i++) m_sp[i] = 0;
    m_hsp = 0;
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < 8; i++) { m_par[s][i] = 0; m_pdr[s][i] = 0; }
    m_sr0 = m_sr2 = m_sr3 = m_hpar = 0;
    m_fps = m_fec = m_fea = 0;
    m_mmu_abort = false;
    m_space = -1;
    context.PSW = 0340;
    context.R[PDP11::REG_PC] = start_address;
    // With the board switch set to console, reset starts the monitor
    // in shadow ROM immediately.
    if (start_in_halt) vm3_enter_halt(false);
}

// Handle opcodes unique to the ВМ3 or F-11 and those whose behavior
// differs from the ВМ1 and ВМ2 versions. Return false to pass the
// opcode to the shared decoder.
bool pdp11core::vm3_execute(uint16_t command, unsigned int & cycles)
{
    const bool kernel = context.halt_mode || vm3_mode() == 0;

    if (has_fp && command >= 0170000) return fp_execute(command, cycles);

    switch (command) {
    case 0000000:                                       // HALT
        cycles += C_HALT;
        // HALT tests only PSW bit 15, so it also executes in mode 01.
        if (context.halt_mode || (context.PSW & 0100000) == 0) vm3_enter_halt();
        else do_trap(PDP11::V_RESERVED);
        return true;
    case 0000002:                                       // RTI
    case 0000006: {                                     // RTT
        cycles += 2 * C_DATI + C_ALU;
        const uint16_t pc = pop();
        const uint16_t psw = pop();
        if (m_abort) return true;
        // execute() samples T at the start of each instruction, so a T bit
        // restored by RTT triggers a trace trap after the next instruction.
        vm3_return(pc, psw);
        return true;
    }
    case 0000005:                                       // RESET
        cycles += C_RESET;
        if (kernel) {
            on_bus_init();
            // INIT disables the MMU and 22-bit addressing.
            m_sr0 = 0;
            m_sr3 = 0;
        }
        return true;
    default:
        break;
    }

    // MFPT returns processor type 3 in R0 on the F-11.
    if (f11 && command == 0000007) {
        cycles += C_ALU;
        context.R[0] = 3;
        return true;
    }

    // The ВМ3 reserves 000007-000077, including START, STEP and the
    // other ВМ2 console instructions.
    if (command >= 0000007 && command <= 0000077) {
        cycles += C_HALT;
        do_trap(PDP11::V_RESERVED);
        return true;
    }

    // MFPI/MFPD (0065SS/1065SS) and MTPI/MTPD (0066DD/1066DD) compute
    // the effective address in the current mode and transfer the operand
    // in the previous mode. I and D share one address space. An explicit
    // SP operand selects the previous mode's SP, while push and pop use
    // the current stack.
    const unsigned int op = command & 0077700;
    if (op == 0006500 || op == 0006600) {
        const unsigned int prev = (context.PSW >> 12) & 3;
        const unsigned int cur = vm3_mode();
        const unsigned int prev_sp = vm3_sp_index(prev);
        const bool other_sp = prev_sp != vm3_sp_index(cur);
        const unsigned int spec = command & 077;
        if (op == 0006500) {
            pdp11operand o = decode_operand(spec, false, cycles);
            cycles += access_cycles(o, OP_READ) + C_DATO + C_ALU;
            uint16_t v;
            if (o.is_reg)
                v = (o.reg == PDP11::REG_SP && other_sp) ? m_sp[prev_sp] : context.R[o.reg];
            else {
                m_space = (int)prev;
                v = read_word_checked(o.addr);
                m_space = -1;
            }
            if (m_abort) return true;
            push(v);
            set_nz(v, false);
            set_flag(PDP11::F_V, false);
        } else {
            const uint16_t v = pop();
            pdp11operand o = decode_operand(spec, false, cycles);
            cycles += C_DATI + access_cycles(o, OP_WRITE) + C_ALU;
            if (m_abort) return true;
            if (o.is_reg) {
                if (o.reg == PDP11::REG_SP && other_sp) m_sp[prev_sp] = v;
                else context.R[o.reg] = v;
            } else {
                m_space = (int)prev;
                write_word_checked(o.addr, v);
                m_space = -1;
            }
            set_nz(v, false);
            set_flag(PDP11::F_V, false);
        }
        return true;
    }

    // In user mode MTPS changes only NZVC. In kernel mode it can also
    // change priority. It always preserves T and both mode fields.
    if ((command & 0177700) == 0106400) {
        pdp11operand o = decode_operand(command & 077, true, cycles);
        cycles += single_op_cycles(o, OP_READ);
        const uint16_t v = read_operand(o, true);
        if (m_abort) return true;
        if (kernel)
            context.PSW = (uint16_t)((context.PSW & (0177400 | PDP11::F_T)) | (v & 0357));
        else
            context.PSW = (uint16_t)((context.PSW & ~017) | (v & 017));
        return true;
    }
    return false;
}
