// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PDP-11 compatible CPU core (К1801ВМ1, К1801ВМ2, КМ1801ВМ3, КМ1811ВМ1)

#pragma once

#include <cstdint>
#include "pdp11_context.h"

class pdp11core
{
protected:
    pdp11context context;

    // Enable each feature explicitly for the chips that implement it.
    // The old test excluded only the ВМ1, so every new CPU family
    // would have inherited EIS silently.
    bool has_eis;               // MUL, DIV, ASH and ASHC on the ВМ2, ВМ3 and F-11
    bool has_console;           // ВМ2 console instructions (RUN, STEP, MFPC, etc.)

    // The К1801ВМ3 has separate kernel and user stacks, priority levels
    // 0-7, an MMU with 22-bit physical addresses and its own console mode
    // with SEL shadow memory and an HPAR window. The ВМ1 and ВМ2 bypass
    // this code in pdp11core_vm3.cpp.
    bool vm3;
    // The КМ1811ВМ1 (DEC F-11) shares the ВМ3 mode, priority and MMU code.
    // It has no console shadow memory or HPAR, aligns odd word addresses
    // and implements MFPT. A double fault due to a bus timeout while
    // stacking a trap frame takes vector 004 with PC at 0 and PSW at 2.
    bool f11;
    uint16_t m_sp[4] = {};          // saved SPs by mode, with the active SP in R6
    // Implicit stack accesses in console mode (JSR, RTS, RTI and console
    // entry itself) use the console SP, R10 on the chip. An explicit SP
    // operand uses the stack selected by the PSW, initially the kernel SP.
    uint16_t m_hsp = 0;
    uint16_t & stack_reg() { return (vm3 && context.halt_mode) ? m_hsp : context.R[PDP11::REG_SP]; }
    uint16_t m_par[2][8] = {};      // [0] kernel, [1] user
    uint16_t m_pdr[2][8] = {};
    uint16_t m_sr0 = 0, m_sr2 = 0, m_sr3 = 0, m_hpar = 0;
    bool m_mmu_abort = false;       // MMU aborts take vector 250 instead of 004
    int m_space = -1;               // mode for data access (MFPx/MTPx), -1 for current
    // When an instruction writes the PSW at 177776, restore the written
    // value after the instruction updates its own condition codes.
    bool m_psw_written = false;
    uint16_t m_psw_value = 0;
    // A kernel SP below 0400 (the yellow zone) triggers a trap through 004
    // after the instruction. During trap entry vm3_trap() checks the stack
    // separately after pushing the frame.
    bool m_yellow = false;
    bool m_in_trap = false;
    bool m_yellow_trap = false;     // suppress a second yellow zone trap during entry
    unsigned int m_trap_depth = 0;  // nesting depth of MMU traps during trap entry
    // In maintenance mode (SR0 bit 8) with the MMU otherwise disabled,
    // translate only data accesses to the destination operand.
    bool m_dest = false;
    uint16_t * m_w_pdr = nullptr;   // PDR for this write. Set W before the write unless it targets SR0.
    // Record operand autoincrements other than PC. On abort, undo them
    // even if the source read succeeded. The 11/34 has no SR1, so restarting
    // the instruction requires the original register values. Autodecrements
    // remain in effect.
    unsigned int m_inc_count = 0;
    uint8_t m_inc_reg[4] = {};
    uint8_t m_inc_step[4] = {};
    void vm3_stack_check()
    {
        if (!m_in_trap && !context.halt_mode && vm3_mode() == 0 && context.R[PDP11::REG_SP] < 0400)
            m_yellow = true;
    }
    unsigned int vm3_mode() const { return (context.PSW >> 14) & 3; }
    static unsigned int vm3_sp_index(unsigned int mode) { return (mode & 2) ? 3 : 0; }
    uint32_t vm3_translate(uint16_t va, bool write, bool probe = false);
    bool vm3_register(uint32_t pa, bool write, bool byte, uint16_t &value);
    uint16_t vm3_read(uint16_t va, bool byte);
    void vm3_write(uint16_t va, uint16_t value, bool byte);
    void vm3_set_psw(uint16_t value);
    void vm3_trap(uint16_t vector);
    void vm3_enter_halt(bool report = true);
    void vm3_return(uint16_t pc, uint16_t psw);
    bool vm3_interrupts(unsigned int & cycles);
    void vm3_reset();
    bool vm3_execute(uint16_t command, unsigned int & cycles);

    // F-11 FP11 adapter (pdp11core_fp.cpp). With has_fp clear, opcodes
    // 170000-177777 trap as reserved instructions. The ROM self-test uses
    // TSTF to detect the adapter.
    struct fp_value {
        bool sign;
        int exp;                    // exponent biased by 128
        uint64_t frac;              // implicit leading one in bit 63
    };
    uint16_t m_fac[6][4] = {};
    uint16_t m_fps = 0, m_fec = 0, m_fea = 0;
    uint16_t m_fp_pc = 0;
    bool fp_execute(uint16_t command, unsigned int & cycles);
    fp_value fp_unpack(const uint16_t * w) const;
    fp_value fp_accumulator(unsigned int ac, bool dbl) const;
    uint16_t fp_pack(fp_value v, uint16_t * w, bool dbl, bool round);
    void fp_set_cc(const uint16_t * w);
    void fp_copy_cc();
    void fp_raise(uint16_t code);
    uint16_t fp_address(unsigned int spec, unsigned int bytes, bool &immediate);
    bool fp_fetch(unsigned int spec, bool dbl, uint16_t * w, uint16_t &address, bool &immediate);
    bool fp_store(unsigned int spec, bool dbl, const uint16_t * w, uint16_t address, bool immediate);
    bool fp_undefined(unsigned int spec, const uint16_t * w) const;
    bool fp_read(unsigned int spec, bool dbl, uint16_t * w);
    bool fp_write(unsigned int spec, bool dbl, const uint16_t * w);
    bool fp_read_integer(unsigned int spec, bool is_long, int32_t &value);
    bool fp_write_integer(unsigned int spec, int32_t value, bool is_long);
    void fp_store_ac(unsigned int ac, const uint16_t * w, bool dbl);
    fp_value fp_add(fp_value a, fp_value b);
    fp_value fp_mul(const fp_value &a, const fp_value &b);
    fp_value fp_div(const fp_value &a, const fp_value &b);

    // The ВМ1 relies on external logic for console mode. On HALT or nIRQ1
    // the chip sets bit 3 of 0177716 with a read-modify-write cycle, saves
    // PSW at 0177676 and PC at 0177674, then takes vector 0160002. The board
    // decodes bit 3. START and STEP restore PC and PSW and clear that bit.
    // A timeout at any stage follows the usual bus timeout path. On a plain
    // БК no device answers at 0177676, so both the СТОП key and HALT lead
    // to vector 004. Only a console exception vector can set PSW bits 10
    // and 11. See 1801BM1/cpu11, vm1/doc/1801vm1.docx, section
    // «Процедура входа в пультовые исключения».
    bool vm1_console;
    void vm1_console_entry(uint16_t vector, int depth);
    void vm1_console_return(bool step);
    void vm1_leave_console_psw();
    void vm1_timeout(int depth);
    void vm1_trap(uint16_t vector, int depth);

    // Only old snapshots can request a return to the console after one
    // instruction. STEP itself leaves the program running.
    bool m_step_pending = false;

    // VIRQ follows the line and clears on acceptance. On the БК, reading
    // 0177662 clears keyboard ready and can withdraw a pending request.
    // Latch IRQ2, IRQ3 and HALT to retain short pulses from a generator
    // between instructions. Keep the HALT level as well (halt_pin).
    // A ВМ2 with SEL samples that level outside console mode.
    // See pdp11core::set_virq().
    bool is_virq;               // vectored request over the bus
    uint16_t virq_vector;
    bool is_irq2;               // fixed vector 0100
    bool is_irq3;               // fixed vector 0270
    bool is_halt_req;           // external console (halt mode) request, latched on the edge
    bool halt_pin;              // the line itself, for a processor with a console
    // Latch a power failure (vector 024) when ACLO is asserted while
    // the CPU is running. On the УК-НЦ the peripheral processor drives
    // ACLO with bit 15 of register 177716. The resident hard disk driver
    // puts its handler address in vector 024 and pulses ACLO to tell
    // the central processor that the transfer is complete.
    bool is_aclo;
    // ВМ2 requests at the previous poll (bits 0, 1 and 2 for IRQ2, IRQ3
    // and VIRQ). Without a synchronous bus sample, a request must be
    // present at two successive polls. In the cpu11 model a write that
    // asserts VIRQ or EVNT lets one more instruction run before entry.
    // Patron's JSR test enables the channel transmitter interrupt and
    // expects the following SOB to run. Taking the interrupt immediately
    // makes the loop nest indefinitely.
    uint8_t m_irq_seen = 0;

    // A failed access aborts the instruction. Once it unwinds, dispatch
    // the fault according to the CPU and cause (normally vector 004).
    bool m_abort;

    // RTT defers the trace trap until after the following instruction.
    // On N1806 this inhibits the entry poll, not the instruction's final T test.
    bool m_no_trace;
    bool deferred_rtt() const { return vm1806 && m_no_trace; }
    // STEP on the ВМ1 and ВМ2, and RTT on the ВМ1, fetch the next
    // instruction without polling for interrupts. A pending request
    // therefore cannot preempt that instruction.
    bool m_no_poll = false;
    // VM2: a second timeout is a double fault until the first handler
    // opcode is fetched successfully, even across instructions or snapshots.
    bool m_vm2_timeout = false;
    void vm2_bus_error();
    bool m_flags_written = false; // current instruction only, even if NZVC did not change
    void vm2_copy_registers(bool psw_write = true);
    void vm2_push_frame();


    void advance_pc();
    uint16_t fetch();
    uint16_t read_stream(uint16_t address);
    uint16_t read_word_checked(uint16_t address);
    void write_word_checked(uint16_t address, uint16_t value);

    void set_flag(uint16_t flag, bool value);
    bool get_flag(uint16_t flag) const;
    void set_nz(uint16_t value, bool is_byte);

    pdp11operand decode_operand(unsigned int spec, bool is_byte, unsigned int & cycles);
    bool m_bus_reuse = false;    // transient write half of this operand, never an address heuristic
    uint16_t read_operand(pdp11operand & op, bool is_byte);
    void write_operand(const pdp11operand & op, bool is_byte, uint16_t value);

    // What an instruction does with its operand, which decides the bus cycle
    // it spends on it and therefore how long it takes
    enum operand_access { OP_NONE, OP_READ, OP_WRITE, OP_MODIFY };
    unsigned int access_cycles(const pdp11operand & op, operand_access access);
    unsigned int single_op_cycles(const pdp11operand & op, operand_access access);

    // Bus cycles, which depend on how long the memory takes to answer, and the
    // times built from them. Set by set_reply_delay().
    unsigned int C_DATI;        // a read                   7T + tn
    unsigned int C_DATO;        // a write alone (MOV, push) 10T + tn
    unsigned int C_DATIO;       // a read-modify-write     13T + 2tn
    unsigned int C_TRAP;        // trap or interrupt entry
    unsigned int C_HALT;        // entry into the halt mode
    unsigned int MODE_CYCLES[8];    // address computation of each mode
    unsigned int C_REPLY;       // tn itself, the reply_delay they were built from

    void push(uint16_t value);
    uint16_t pop();
    void do_trap(uint16_t vector);
    void enter_halt_mode(uint16_t vector, bool report = true);
    bool vm2_sel() const { return has_console && (sel_present || halt_sel != 0); }
    bool device_irq_masked(bool halt) const {
        // N1806 PLI terms for EVNT and VIRQ require an inactive HALT
        // pin even in console mode, where HALT itself cannot enter.
        return (context.PSW & PDP11::F_MASK) || (vm1806 && halt && vm2_sel() && context.halt_mode);
    }
    // On a ВМ2 with SEL, context.halt_mode holds PSW bit 8. Stacking
    // includes it. Console vectors, START and STEP restore it from the PSW.
    // N1806 USER vectors load just the low byte.
    // RTI and RTT restore it only for return addresses 160000-177777
    // (load_psw_return), regardless of the SEL base.
    uint16_t psw_word() const;
    void load_psw_word(uint16_t value);
    void load_psw_return(uint16_t value);
    uint16_t sel_base() const { return (uint16_t)(halt_sel & 0177400); }
    bool check_interrupts(unsigned int & cycles);
    void do_branch(uint16_t command, bool condition, unsigned int & cycles);

    bool execute_single(uint16_t command, unsigned int & cycles);
    bool execute_double(uint16_t command, unsigned int & cycles);
    bool execute_misc(uint16_t command, unsigned int & cycles, bool trace);

public:
    // The ВМ2 reads the initial PC/PSW pair here when start_from_vector
    // is set. Test rigs can start directly at this PC. The ВМ3 and F-11
    // use it as the initial PC. The ВМ1 normally reads its board register.
    uint16_t start_address;
    bool start_from_vector;
    // The ВМ1 processor number (pins nPA0 and nPA1) selects the
    // startup register at 177716 + 020 * number.
    unsigned int cpu_number = 0;
    // ВМ3 board switch selects console entry on reset
    bool start_in_halt = false;

    // Vector of HALT and the console request for a VM2 without SEL
    // (no sel parameter and halt_sel == 0); the VM1 and VM3 do not use it
    uint16_t halt_vector;

    pdp11core(int family_type);
    virtual ~pdp11core(){};

    // Clock periods the memory takes to answer a bus cycle (tn), 2 by default
    void set_reply_delay(unsigned int periods);

    // Chip variant within the VM2 family. Restored from the machine
    // configuration, independent of the board's SEL and reset state.
    bool vm1806 = false;
    bool branch_condition(uint16_t command) const;

    // N1806: PC2 can diverge from the address of the prefetched words.
    // The bus loads this scratch copy on opcode DIN. Only the fetch
    // latch survives the instruction, including a stop or a snapshot.
    struct StreamPC {
        uint16_t first = 0;  // next word if two remain
        uint16_t target = 0; // final continuation
        uint8_t words = 0;
        uint16_t next() const { return words == 2 ? first : target; }
    } m_stream_pc;

    // Console vector base on the SEL pins (0160000 on UKNC).
    // The high byte supplies the vector base. Without sel_present,
    // zero halt_sel retains the legacy trap through halt_vector.
    unsigned int halt_sel = 0;
    // Zero is a valid board SEL register, distinct from no console.
    // A nonzero legacy halt_sel still enables the console on its own.
    bool sel_present = false;
    // No responder for an unaddressed VIRQ acknowledgement.
    // A responder can supply vector zero independently of this flag.
    bool virq_no_reply = false;

    // The board's startup register supplies this unaddressed read.
    // The ВМ2 console instruction RSEL (000020) loads it into R0.
    // On the ДВК-3 it holds 140000 plus the startup mode in the low
    // three bits. The monitor uses them to enter the console, boot
    // or run a program.
    unsigned int una_value = 0;

    // Drive the external HALT mode line through the CPU device. The
    // board may switch memory maps even for a single MFPM or MTPM access.
    virtual void on_halt_mode(bool state) { (void)state; }

    // Acknowledge the accepted vector (IAKO on the 1801 bus). The device
    // that supplied it must clear its request. Otherwise a one-shot event
    // such as channel ready on the УК-НЦ could be offered again after an
    // unrelated interrupt.
    virtual void on_virq_ack(uint16_t vector) { (void)vector; }

    // RESET asserts INIT on the bus. Devices reset their registers
    // while the processor continues execution.
    virtual void on_bus_init() {}

    // Software FIS starts bus activity before entering the console,
    // without reporting a HALT request to the debugger.
    virtual void on_fis_entry() {}

    // A traced JSR can enter 014 before the target replaces the link.
    virtual bool trace_jsr_link() const { return false; }

    // Report a trap or interrupt to CPU::trap_taken() so the debugger
    // can stop on entry. The pc argument is the interrupted program's
    // return address. For a HALT request, TRAP_HALT matches CATCH_HALT
    // and lies outside the 16-bit vector range.
    static const unsigned int TRAP_HALT = 0x10000u;
    virtual void on_trap(unsigned int vector, uint16_t pc) { (void)vector; (void)pc; }
    // Report console entry on СТОП (nIRQ1), HALT or a ВМ3 double fault.
    // Old snapshots can also request entry after STEP. START and STEP
    // normally resume execution. ВМ2 software FIS and ВМ3 console startup
    // after reset bypass this notification.
    void report_halt() { on_trap(TRAP_HALT, context.R[PDP11::REG_PC]); }

    // The CPU device handles bus cycles. Addresses are 16 bits on the
    // ВМ1 and ВМ2. The ВМ3 and F-11 MMU paths supply 22-bit physical
    // addresses. Bit 22 selects console shadow memory (SEL) on the ВМ3.
    virtual uint16_t read_word(uint32_t address) = 0;
    virtual void write_word(uint32_t address, uint16_t value) = 0;
    virtual uint8_t read_byte(uint32_t address) = 0;
    virtual void write_byte(uint32_t address, uint8_t value) = 0;

    virtual void reset();
    virtual pdp11context * get_context();
    virtual uint16_t get_pc();

    // Save pending requests and execution flags outside pdp11context.
    // A snapshot taken between instructions must preserve the last poll
    // and any pending requests or the CPU may miss an interrupt.
    struct saved_latches {
        bool     step_pending;
        bool     is_virq;
        uint16_t virq_vector;
        bool     is_irq2;
        bool     is_irq3;
        bool     is_halt_req;
        bool     halt_pin;
        bool     is_aclo;
        uint8_t  irq_seen;
        bool     abort;
        bool     no_trace;
        bool     no_poll;
        bool     vm2_timeout;
    };
    void get_latches(saved_latches &s) const;
    void set_latches(const saved_latches &s);

    // For the ВМ3 and F-11, snapshots store VM3_STATE_WORDS words outside
    // the context. Saved mode SPs come first, then kernel and user PARs,
    // kernel and user PDRs, SR0, SR2, SR3, HPAR and the console SP (m_hsp).
    enum { VM3_STATE_WORDS = 4 + 32 + 4 + 1 };
    bool is_vm3() const { return vm3; }
    bool is_f11() const { return f11; }
    // optional F-11 floating-point adapter, enabled by fp in the config
    bool has_fp = false;
    enum { FP_STATE_WORDS = 6 * 4 + 3 };
    void get_fp(uint16_t * out) const;
    void set_fp(const uint16_t * in);
    // Debugger probes never raise faults or update SR0 or PDRs.
    // UINT32_MAX is outside the physical address space, including SEL.
    bool vm3_peek_address(uint16_t va, uint32_t &pa)
    {
        pa = vm3_translate(va, false, true);
        return pa != UINT32_MAX;
    }
    void get_vm3(uint16_t * out) const;
    void set_vm3(const uint16_t * in);

    // Scripts can read the last vector, the PC at entry and the total count.
    uint16_t m_trap_vector = 0;
    uint16_t m_trap_pc = 0;
    unsigned int m_trap_count = 0;
    // Record a vector and notify the debugger. HALT requests use report_halt().
    void note_trap(uint16_t vector, uint16_t pc)
    {
        m_trap_vector = vector;
        m_trap_pc = pc;
        m_trap_count++;
        on_trap(vector, pc);
    }

    // Keep a ring of recent instruction addresses to trace how execution
    // reached a fault. Record the PC once per instruction, before fetching it.
    enum { HISTORY_SIZE = 256 };
    uint16_t m_history[HISTORY_SIZE] = {};
    unsigned int m_history_pos = 0;
    // Save the ring on console entry before the monitor's polling
    // loop overwrites the live history.
    uint16_t m_halt_history[HISTORY_SIZE] = {};
    unsigned int m_halt_history_pos = 0;
    void snapshot_history()
    {
        for (unsigned int i = 0; i < HISTORY_SIZE; i++) m_halt_history[i] = m_history[i];
        m_halt_history_pos = m_history_pos;
    }

    virtual void set_virq(bool state, uint16_t vector);
    virtual void set_irq2(bool state);
    virtual void set_irq3(bool state);
    virtual void set_aclo(bool state);
    virtual void set_halt(bool state);

    unsigned int execute();

    // The device uses these fields for bus and instruction timing.
    // m_stream marks an instruction stream read (opcode, index word,
    // immediate operand or absolute address). The remaining fields
    // describe the last execute() call.
    bool m_stream = false;
    enum { LAST_NONE, LAST_INSN, LAST_INTERRUPT, LAST_IDLE };
    unsigned int m_last_kind = LAST_NONE;
    uint16_t m_last_command = 0;
    bool m_last_trapped = false;        // it ended in a trap: reserved, bus error, trace
    unsigned int m_trace_cycles = 0;    // instruction cost, only during trace entry
    bool m_last_console = false;        // ВМ1 entered or left the console: no template
    bool m_last_taken = false;          // a branch or SOB whose condition held
    bool m_last_iako = false;           // LAST_INTERRUPT: a vectored one, with IAKO
    bool m_last_iako_timeout = false;
    // Synchronous VM2 only. Bits 0..2 as in m_irq_seen, 3 HALT, 4 valid, 5 RESET refill.
    uint8_t m_bus_poll = 0;
    unsigned int m_iako_count = 0;
    unsigned int m_iako_timeouts = 0;
    // ВМ2 timing counts n steps for ASH/ASHC left by n and n - 1 for a
    // right shift by n. DIV sets m_last_div_v on overflow or division by zero.
    unsigned int m_last_shift = 0;
    int m_last_shift_n = 0;             // ВМ3 signed shift count (negative for right shifts)
    bool m_last_div_v = false;
    uint16_t m_eis_first = 0; // first write to the pair, consumed by live_tail
};
