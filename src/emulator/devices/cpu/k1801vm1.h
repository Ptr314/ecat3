// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Emulator interface for the К1801ВМ1, К1801ВМ2, КМ1801ВМ3 and F-11

#pragma once

#include "emulator/core.h"
#include "pdp11core.h"
#include "vm1_timing.h"

class k1801vm1;

// Library wrapper
class K1801VM1Core: public pdp11core
{
private:
    k1801vm1 * emulator_device;

    // With timing = legacy, each bus cycle includes a reply delay
    // tn (reply_delay). For each nonzero delay from a WaitSource
    // (the wait parameter), add the difference from tn to bus_extra.
    // The formulas omit strobe positions. Estimate each cycle's start
    // by summing the preceding bus cycle lengths, excluding internal
    // CPU work.
    void bus_cycle(uint32_t address, bool write);

public:
    unsigned int bus_offset = 0;    // bus clocks elapsed since the instruction began
    int bus_extra = 0;              // sum of (reply - tn) for this instruction

    K1801VM1Core(k1801vm1 * emulator_device, int family_type);
    unsigned legacy_fetch_clocks() const { return C_DATI; }
    virtual uint16_t read_word(uint32_t address) override;
    virtual void write_word(uint32_t address, uint16_t value) override;
    virtual uint8_t read_byte(uint32_t address) override;
    virtual void write_byte(uint32_t address, uint8_t value) override;
    // The device drives halt_mode when the core selects or leaves
    // the console address space.
    virtual void on_halt_mode(bool state) override;
    virtual void on_virq_ack(uint16_t vector) override;
    virtual void on_bus_init() override;
    void on_fis_entry() override;
    bool trace_jsr_link() const override;
    bool flags_written() const { return m_flags_written; }
    bool accept_reset();
    bool poll_deferred() const { return m_no_poll; }
    bool stepped_virq() const {
        // Only VIRQ won the write's poll. HALT, EVNT, IRQ3 and ACLO
        // all take precedence, and P masks VIRQ.
        return (m_bus_poll & 15) == 4 && !(context.PSW & PDP11::F_MASK) &&
               !is_aclo && !context.halt_mode && !m_step_pending;
    }
    void refetch_halt();
    // The VM2 keeps PSW bit 8 separately, even on boards without SEL.
    uint16_t debug_psw() const {
        if (!has_console) return context.PSW;
        return (context.PSW & 0377) | (context.halt_mode ? 0400 : 0);
    }
    unsigned evnt() const { return is_irq2 ? 1 : 0; }
    bool waiting_request() const {
        return ((m_bus_poll & 8) && !context.halt_mode) ||
               ((m_bus_poll & 7) && !device_irq_masked(m_bus_poll & 8));
    }
    bool sampled_request(bool vector = false) const {
        if (m_no_poll || deferred_rtt() || m_step_pending) return false;
        // A newly loaded PSW can select trace or unmask a latched
        // power failure before the target fetch (START, RTI, vector).
        if (vector && vm1806 && vm2_sel() &&
            ((context.PSW & PDP11::F_T) ||
             (is_aclo && !(context.halt_mode && (context.PSW & PDP11::F_MASK))))) return true;
        return ((m_bus_poll & 8) && vm2_sel() && !context.halt_mode) ||
               ((m_bus_poll & 7) && !device_irq_masked(m_bus_poll & 8));
    }
    uint8_t pins(unsigned event) const {
        return 16 | (halt_pin ? 8 : 0) | (is_virq ? 4 : 0) | (is_irq3 ? 2 : 0) | event;
    }
    void sample_pins(unsigned event) { m_bus_poll = pins(event); }
    void clear_evnt() { is_irq2 = false; }
    void cancel_reset() { m_no_poll = false; }
    virtual void on_trap(unsigned int vector, uint16_t pc) override;
};

// Emulator device
class k1801vm1 : public CPU
{
private:
    // The last bus timeout, for scripts hunting holes in a memory map
    unsigned int m_timeouts = 0;
    int m_family = 0;
    unsigned int m_timeout_address = 0;
    unsigned int m_timeout_pc = 0;
    // Count falling edges on ~irq2 (EVNT) even when interrupts are
    // masked, so scripts can check that mains timer pulses reach the CPU.
    unsigned int m_irq2_edges = 0;
    bool m_irq2_late = false;
    // Count assertions and releases of ~aclo, even during reset.
    unsigned int m_aclo_asserts = 0;
    unsigned int m_aclo_releases = 0;

    Interface i_virq;               // vectored interrupt request
    Interface i_vector;             // vector supplied by the requesting device
    Interface i_irq2;               // request with the fixed vector 0100
    Interface i_irq3;               // fixed vector 0270 on the ВМ1 and ВМ2
    Interface i_halt;               // console (halt mode) request
    // DCLO holds the CPU in reset. Execution starts once both ~dclo and
    // ~aclo are inactive. On the УК-НЦ the peripheral processor (PPU)
    // controls ~dclo through bit 5 of register 177716. The boot ROM is
    // on the PPU bus, so the PPU starts the central processor.
    Interface i_dclo;

    // A falling edge on ~aclo requests a power-fail interrupt through
    // vector 024 unless the CPU is held in reset. On the ВМ1 and ВМ2
    // an unmasked ACLO takes priority over HALT and device requests.
    // The ВМ3 and F-11 check HALT first, then ACLO, then devices.
    // On the УК-НЦ, bit 15 of PPU register 177716 asserts ~aclo at 0
    // and releases it at 1. To signal transfer completion, the resident
    // hard disk driver writes its handler address to the CPU's vector
    // 024 and pulses the line low.
    Interface i_aclo;

    // On machines that switch memory maps, halt_mode drives the mapper's
    // ~config input. On the УК-НЦ, ~config[0] selects 64 KiB of RAM in
    // console mode. In USER mode the top 8 KiB form the I/O page.
    Interface i_halt_mode;

    // To acknowledge VIRQ, drive the accepted vector on IAKO and
    // then return to zero. The device that supplied the vector drops
    // its request. An unconnected line triggers no callbacks.
    Interface i_iako;

    // RESET pulses bus INIT high and then low. With bus_sync enabled,
    // live_init_to() drives each edge at its scheduled time. Peripherals
    // wired to ~init reset their registers on the pulse.
    Interface i_init;

    // Stays true after DCLO clears if ACLO is still asserted.
    bool m_held_in_reset = false;
    bool m_dclo_active = false;     // true while ~dclo is low

    // Releasing ~aclo after ~dclo lets the CPU start.
    // A running CPU ignores the release.
    bool m_aclo_active = false;

    friend class K1801VM1Core;
    K1801VM1Core * core;
    static const unsigned VM2_HALT_ENTRY = 90, VM2_FIS_ENTRY = 110;
    bool m_bus_sync = false;
    bool m_evnt_armed = true;
    struct Fetch {
        unsigned address = 0, word = 0, buffered = 0; // bit 16 marks a second ready word
        pdp11core::StreamPC pc2; // pending N1806 stream addresses
        bool hold_cpc = false;
        bool slow_branch = false; // N1806 sequential fetch without a final flag write
        uint8_t go_delay = 0; // remaining IA73 pace beyond decode + 2 CLC
        uint8_t early_poll = 0; // next decode overlaps DOUT
        bool valid = false, halt = false, timeout = false, abort_sel = false;
        uint8_t init_delay = 0; // CLC from delayed (PC) reread release to pending INIT
    } m_opcode;
    uint64_t m_reset_fall = 0; // absolute INIT release when RESET overlaps the preceding transfer
    // N1806 operand microsteps. All times in ticks from the previous ACK.
    struct Operand1806 {
        unsigned go = 0, ready = 0;
        unsigned src = 0, dst = 0, dst_step = 0;
        unsigned branch_step = 0, go_delay = 0;
        bool control = false;
        bool begin(Vm1BusTiming::Vm2Plan &p, const Vm1BusTiming &bus, const Fetch &op);
        void issue_control(Vm1BusTiming::Vm2Plan &p);
        void issue(Vm1BusTiming::Vm2Plan &p, bool continuation = false);
    };
    // Transient between execute() and finish_live(). No callbacks or pointers
    // survive an instruction boundary.
    struct Live {
        Vm1BusTiming::Vm2Plan plan;
        Operand1806 operand;
        bool operands = false;
        Fetch stream[4];
        bool split_pc = false; // the first sequential word after a PC write
        unsigned count = 0, next = 0, pc = 0, clocked = 0;
        unsigned fetch_ack = 0; // N1806 stream reply in ticks from m_start
        unsigned buffered = 0, evnt = 0;
        unsigned sel_ready = 0;
        bool abort_sel = false, hold_cpc = false;
        bool evnt_sampled = false;
        unsigned repeat = 0; // stream positions that read the same literal again
        uint64_t origin = 0;
        unsigned init_edge = 0, init_width = 0, poll_at = 0;
        bool decoded = false, fault = false, standalone = false;
        bool console_entry = false, reset_fault = false;
    } live;
    unsigned m_bus_reads = 0, m_bus_writes = 0;
    unsigned live_access(unsigned address, unsigned width, bool write, unsigned value,
                         bool stream, bool continuation);
    // The key is the fetched opcode after console translation, never
    // its address. No memory contents or bus state survive in a plan.
    struct LiveForm {
        Vm1BusTiming::Vm2Plan plan;
        unsigned repeat = 0;
        unsigned opcode = 0x10000;
        void prepare(unsigned form);
    };
    static const unsigned LIVE_FORMS = 512;
    std::vector<LiveForm> m_live_forms;
    void live_begin(const LiveForm &form);
    void live_begin(unsigned form);
    void live_refetch();
    void live_clock_to(unsigned clocks);
    void live_stream(const Fetch &f);
    void live_trap(unsigned vector);
    void live_irq_sel();
    void live_read_sel(unsigned gap, unsigned width);
    void live_discard_fetch();
    void live_init_to(unsigned offset);
    void live_trace_sel(unsigned gap, unsigned width);
    void live_console_entry(bool fis);
    void live_prefix(bool finish, bool one_word = false, bool ahead = false);
    void live_repeat_fetch();
    void live_retire(unsigned address);
    void live_internal();
    void live_fault();
    void live_advance(unsigned offset);
    void live_clock(unsigned offset);
    template<bool write, bool from_plan = false>
    unsigned live_cycle(unsigned address, unsigned width, unsigned value,
                        bool continuation, unsigned role, bool speculative = false);
    template<bool from_plan>
    void live_fetch_into(Fetch &dest, unsigned address, unsigned role);
    Fetch live_fetch(unsigned address, unsigned role);
    bool live_trace_transfer();
    bool live_tail();
    unsigned finish_live(unsigned legacy);
    static uint16_t vm2_console_form(uint16_t w);
    BusObserver *m_bus_observer = nullptr;

    // The vm1 and vm2 timing models use bus cycle templates from chip
    // simulations (see vm1_timing.h). Both УК-НЦ processors use vm2.
    // This pointer is null for timing = legacy and timing = vm3.
    Vm1BusTiming * m_timing = nullptr;
    bool m_timing_vm2 = false;      // shared VM2 bus engine for vm2 and vm1806
    unsigned int timed_cycles(unsigned int legacy);
    unsigned int timed_cycles_vm2(unsigned int legacy, uint16_t pc);
    // With timing = vm3, look up the КМ1801ВМ3 instruction form in
    // vm3_timing_table.inc (tools/vm3-timing). The ДВК-4 uses one DRAM
    // controller, the КР1801ВП1-119. A single delay of reply_clocks
    // CLC periods from DIN/DOUT to RPLY suffices, so this model omits
    // the chain of individual bus cycles used for the ВМ1 and ВМ2.
    bool m_timing_vm3 = false;
    unsigned int m_reply_clocks = 4;
    unsigned int vm3_cycles(unsigned int legacy);

    bool debug_address(unsigned int address, uint32_t &pa) const;

    virtual void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

public:
    k1801vm1(InterfaceManager *im, EmulatorConfigDevice *cd, int family_type);
    virtual ~k1801vm1();

    virtual emulator::Result load_config(SystemData *sd) override;
    virtual void reset(bool cold) override;
    virtual unsigned int execute() override;
    // A CPU held in reset consumes eight clocks per execute() call
    // even when the debugger has stopped it.
    bool frozen() const override { return !m_held_in_reset && m_debug == DEBUG_STOPPED; }

    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

    // Byte bus cycles can have side effects. The debugger and disassembler
    // read through peek_mem() instead.
    virtual unsigned int read_mem(unsigned int address) override;
    virtual void write_mem(unsigned int address, unsigned int data) override;

    // Word access, the native width of the bus
    unsigned int read_mem_word(unsigned int address);
    void write_mem_word(unsigned int address, unsigned int data);

    // An unanswered МПИ bus cycle times out. The usual trap vector is 004.
    bool bus_timeout();
    void bus_address(unsigned int address, bool write, unsigned int width, bool continuation);
    void bus_complete(unsigned int address, bool write, unsigned int width, unsigned int data);
    // Read the last responder's timing data from the mapper to avoid
    // repeating a bus access that could have side effects.
    Vm1BusTiming * timing() { return m_timing; }
    const BusReply * last_reply() { return (mm->last_device != nullptr) ? mm->last_device->bus_reply : nullptr; }
    // Use the mapper's wait source when a device has neither wait nor
    // bus_timing. On the УК-НЦ the PPU's ROM and registers reply through
    // the video controller. The shared channels incur this delay on
    // the PPU bus and answer the CPU immediately.
    WaitSource * wait_of(AddressableDevice * d)
    {
        if (d == nullptr || d->wait_source != nullptr) return (d != nullptr) ? d->wait_source : nullptr;
        // A bus-timing device supplies its own reply.
        return (d->bus_reply != nullptr) ? nullptr : mm->wait_source;
    }
    WaitSource * last_wait() { return wait_of(mm->last_device); }
    // Record the ВМ2 mode before the instruction. With SEL, a console
    // bus timeout uses offset 004 from the SEL page base without a
    // stack frame, even if the vector switches the CPU to USER mode.
    bool m_halt_before = false;
    void note_timeout(unsigned int address);
    // ВМ3 and F-11 MMU registers in the debugger.
    std::vector<std::string> mmu_register_names() const;
    int mmu_word(const std::string &name, bool &is_current) const;
    void set_mmu_register(const std::string &name, unsigned int value);
    void set_halt_mode(bool state);
    void virq_acknowledged(unsigned int vector);
    void bus_init();

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;

    virtual std::vector<std::pair<std::string, std::string>> get_registers() override;
    virtual std::vector<std::pair<std::string, std::string>> get_flags() override;
    virtual unsigned int get_pc() override;
    int last_write_clocks() const override { return (m_timing != nullptr) ? m_timing->m_write_at : -1; }
    virtual unsigned int get_command() override;
    unsigned int debug_space() const override { return 0x10000; }
    // On the ВМ3 and F-11, the physical mapper cannot identify the
    // device at a 16-bit debugger address until the CPU translates it.
    MemoryMapper * direct_mapper() const override { return core->is_vm3() ? nullptr : mm; }
    unsigned int peek_mem(unsigned int address) override;
    bool poke_mem(unsigned int address, unsigned int value) override;
    bool mem_writable(unsigned int address) override;
    virtual DisAsm * create_disasm(const std::string &data_path, emulator::Result &res) override;

    virtual void set_context_value(const std::string &name, unsigned int value) override;
    std::vector<std::string> get_context_names() override;
    std::vector<CpuRegister> get_register_values() override;
    bool set_flag(const std::string &name, bool value) override;
    bool get_sp(unsigned int &sp) override;
    bool stack_address(int i, unsigned int &address) override;
    bool waiting() override;
    unsigned int register_radix() const override { return 8; }
    bool reports_traps() const override { return true; }
    std::vector<unsigned int> get_history() override;
};

ComputerDevice * create_k1801vm1(InterfaceManager *im, EmulatorConfigDevice *cd);
ComputerDevice * create_k1801vm2(InterfaceManager *im, EmulatorConfigDevice *cd);
ComputerDevice * create_k1801vm3(InterfaceManager *im, EmulatorConfigDevice *cd);
ComputerDevice * create_km1811vm1(InterfaceManager *im, EmulatorConfigDevice *cd);
