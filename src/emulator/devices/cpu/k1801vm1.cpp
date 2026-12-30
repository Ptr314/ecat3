// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: К1801ВМ1 / К1801ВМ2 / КМ1801ВМ3 / КМ1811ВМ1 emulator interface class

#include "k1801vm1.h"
#include "emulator/disasm_pdp11.h"
#include "emulator/utils.h"

namespace {
#include "vm3_timing_table.inc"
}

#define CALLBACK_VIRQ   1
#define CALLBACK_IRQ2   2
#define CALLBACK_IRQ3   3
#define CALLBACK_HALT   4
#define CALLBACK_DCLO   5
#define CALLBACK_ACLO   6

// ---------------------------  Library wrapper --------------------------------

K1801VM1Core::K1801VM1Core(k1801vm1 * emulator_device, int family_type):
    pdp11core(family_type)
{
    this->emulator_device = emulator_device;
}

// An unanswered bus cycle times out and aborts the instruction. The БК
// firmware uses the resulting trap through vector 004 to probe for ROMs.
// The ВМ1 and ВМ2 put odd word addresses on the bus unchanged, but use
// the aligned address for timing (see pdp11core::read_word_checked()).
uint16_t K1801VM1Core::read_word(uint32_t address)
{
    if (emulator_device->m_bus_sync && !emulator_device->reset_mode) {
        const unsigned v = emulator_device->live_access(address, 16, false, 0, m_stream, false);
        if (emulator_device->bus_timeout()) m_abort = true;
        return (uint16_t)v;
    }
    emulator_device->bus_address(address, false, 16, false);
    uint16_t v = (uint16_t)emulator_device->read_mem_word(address);
    emulator_device->bus_complete(address, false, 16, v);
    if (emulator_device->bus_timeout()) m_abort = true;
    if (Vm1BusTiming * t = emulator_device->timing()) t->record(address & 0xFFFE, false, m_stream, emulator_device->last_reply(), emulator_device->last_wait());
    else bus_cycle(address & ~1u, false);
    return v;
}

void K1801VM1Core::write_word(uint32_t address, uint16_t value)
{
    if (emulator_device->m_bus_sync && !emulator_device->reset_mode) {
        emulator_device->live_access(address, 16, true, value, false, m_bus_reuse);
        if (emulator_device->bus_timeout()) m_abort = true;
        return;
    }
    emulator_device->bus_address(address, true, 16, m_bus_reuse);
    emulator_device->write_mem_word(address, value);
    emulator_device->bus_complete(address, true, 16, value);
    if (emulator_device->bus_timeout()) m_abort = true;
    if (Vm1BusTiming * t = emulator_device->timing()) t->record(address & 0xFFFE, true, false, emulator_device->last_reply(), emulator_device->last_wait());
    else bus_cycle(address & ~1u, true);
}

uint8_t K1801VM1Core::read_byte(uint32_t address)
{
    if (emulator_device->m_bus_sync && !emulator_device->reset_mode) {
        const unsigned v = emulator_device->live_access(address, 8, false, 0, m_stream, false);
        if (emulator_device->bus_timeout()) m_abort = true;
        return (uint8_t)v;
    }
    emulator_device->bus_address(address, false, 8, false);
    uint8_t v = (uint8_t)emulator_device->read_mem(address);
    emulator_device->bus_complete(address, false, 8, v);
    if (emulator_device->bus_timeout()) m_abort = true;
    if (Vm1BusTiming * t = emulator_device->timing()) t->record(address & 0xFFFE, false, m_stream, emulator_device->last_reply(), emulator_device->last_wait());
    else bus_cycle(address, false);
    return v;
}

void K1801VM1Core::write_byte(uint32_t address, uint8_t value)
{
    if (emulator_device->m_bus_sync && !emulator_device->reset_mode) {
        emulator_device->live_access(address, 8, true, value, false, m_bus_reuse);
        if (emulator_device->bus_timeout()) m_abort = true;
        return;
    }
    emulator_device->bus_address(address, true, 8, m_bus_reuse);
    emulator_device->write_mem(address, value);
    emulator_device->bus_complete(address, true, 8, value);
    if (emulator_device->bus_timeout()) m_abort = true;
    if (Vm1BusTiming * t = emulator_device->timing()) t->record(address & 0xFFFE, true, false, emulator_device->last_reply(), emulator_device->last_wait(), true);
    else bus_cycle(address, true);
}

// Estimated clocks from the start of a bus cycle to DIN or DOUT.
// The memory's WaitSource uses this offset to time its reply.
#define BUS_STROBE  2

void K1801VM1Core::bus_cycle(uint32_t address, bool write)
{
    int cycle = (int)(write ? C_DATO : C_DATI);
    if (WaitSource * w = emulator_device->last_wait()) {
        const unsigned int reply = w->wait_states(address, write, bus_offset + BUS_STROBE);
        if (reply != 0) {
            const int extra = (int)reply - (int)C_REPLY;
            bus_extra += extra;
            cycle += extra;
        }
    }
    if (cycle > 0) bus_offset += (unsigned int)cycle;
}

void K1801VM1Core::on_virq_ack(uint16_t vector)
{
    emulator_device->virq_acknowledged(vector);
}

void K1801VM1Core::on_bus_init()
{
    emulator_device->bus_init();
}

void K1801VM1Core::on_halt_mode(bool state)
{
    emulator_device->set_halt_mode(state);
}

static_assert(pdp11core::TRAP_HALT == CATCH_HALT, "the core and the debugger name the console entry alike");

void K1801VM1Core::on_trap(unsigned int vector, uint16_t pc)
{
    if (emulator_device->m_bus_sync) emulator_device->live_trap(vector);
    emulator_device->trap_taken(vector, pc);
}

// ---------------------------  Emulator device --------------------------------

k1801vm1::k1801vm1(InterfaceManager *im, EmulatorConfigDevice *cd, int family_type):
    CPU(im, cd)
    , i_virq(this, im, 1, "virq", MODE_R, CALLBACK_VIRQ)
    , i_vector(this, im, 16, "vector", MODE_R)
    , i_irq2(this, im, 1, "irq2", MODE_R, CALLBACK_IRQ2)
    , i_irq3(this, im, 1, "irq3", MODE_R, CALLBACK_IRQ3)
    , i_halt(this, im, 1, "halt", MODE_R, CALLBACK_HALT)
    , i_dclo(this, im, 1, "dclo", MODE_R, CALLBACK_DCLO)
    , i_aclo(this, im, 1, "aclo", MODE_R, CALLBACK_ACLO)
    , i_halt_mode(this, im, 1, "halt_mode", MODE_W)
    , i_iako(this, im, 16, "iako", MODE_W)
    , i_init(this, im, 1, "init", MODE_W)
{
    core = new K1801VM1Core(this, family_type);
    m_family = family_type;
}

k1801vm1::~k1801vm1()
{
    delete core;
    delete m_timing;
}

// PDP-11 opcodes use bit fields, so the disassembler needs its own
// decoder. The ВМ2, ВМ3 and F-11 also support EIS instructions.
DisAsm * k1801vm1::create_disasm(MAYBE_UNUSED const std::string &data_path, emulator::Result &res)
{
    res = emulator::Result::ok();
    // The ВМ1 supports START and STEP. The ВМ2 has the full console set.
    // The ВМ3 reserves 000007-000077. On the F-11, 000007 is MFPT.
    DisAsmPDP11::Console console = DisAsmPDP11::CONSOLE_NONE;
    if (m_family == PDP11_FAMILY_1801VM1) console = DisAsmPDP11::CONSOLE_VM1;
    else if (m_family == PDP11_FAMILY_1801VM2) console = DisAsmPDP11::CONSOLE_VM2;
    return new DisAsmPDP11(m_family != PDP11_FAMILY_1801VM1, console, m_family == PDP11_FAMILY_F11, core->has_fp);
}

emulator::Result k1801vm1::load_config(SystemData *sd)
{
    emulator::Result res = CPU::load_config(sd);
    if (!res) return res;
    const std::string observer = cd->get_parameter("bus_observer", false).value;
    if (!observer.empty()) {
        m_bus_observer = dynamic_cast<BusObserver*>(im->dm->get_device_by_name(observer, false));
        if (m_bus_observer == nullptr)
            return emulator::Result::error(emulator::ErrorCode::ConfigError, "CPU bus_observer must implement BusObserver");
    }

    // The board supplies the startup address. On a normal reset the ВМ1
    // reads the register at 177716 + 020 * cpu_number (pins nPA0/nPA1).
    // Its high byte supplies the PC's high byte. Only the start_vector
    // override makes the ВМ1 read a vector at start_address.
    // On the ВМ2, sel specifies the entire SEL register. Its high byte
    // selects both the startup vector and the base of the console vectors.
    // RSEL (000020) reads the whole register in an unaddressed bus cycle.
    // Test rigs and old snapshots still use the separate start_address,
    // start_vector, halt_sel and una_value settings.
    core->start_address = (uint16_t)read_confg_value(cd, "start_address", false, (unsigned int)0100000);
    core->start_from_vector = read_confg_value(cd, "start_vector", false, false);
    core->cpu_number = read_confg_value(cd, "cpu_number", false, (unsigned int)0) & 3;
    core->halt_vector = (uint16_t)read_confg_value(cd, "halt_vector", false, (unsigned int)PDP11::V_BUS_ERROR);
    // The legacy bus formulas assume a memory reply after reply_delay
    // clocks, typically 2 on a 3 MHz БК0010 and more for slower memory.
    core->set_reply_delay(read_confg_value(cd, "reply_delay", false, (unsigned int)2));

    // The vm1 and vm2 models time each bus cycle using templates from
    // simulations of the К1801ВМ1 and КМ1801ВМ2. Each memory supplies
    // its reply through BusReply or WaitSource. The vm3 model uses an
    // instruction timing table (see vm3_cycles()).
    const std::string timing = read_confg_value(cd, "timing", false, std::string("legacy"));
    core->vm1806 = (timing == "vm1806");
    m_timing_vm2 = (timing == "vm2" || core->vm1806);
    delete m_timing;
    m_timing = nullptr;
    if (timing == "vm1")
        m_timing = new Vm1BusTiming(clock);
    else if (m_timing_vm2)
        // The experimental vm1806 profile still uses the KM1801VM2 templates.
        m_timing = new Vm1BusTiming(clock, Vm1BusTiming::CHIP_VM2);
    else if (timing != "legacy" && timing != "vm3")
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{CPU|" + std::string(QT_TRANSLATE_NOOP("CPU", "Unknown timing")) + "} " + name + ": " + timing);
    m_bus_sync = read_confg_value(cd, "bus_sync", false, false);
    if (core->vm1806 && (m_family != PDP11_FAMILY_1801VM2 || !m_bus_sync))
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "timing = vm1806 requires 1801vm2 with bus_sync = 1");
    if (m_bus_sync && (!m_timing_vm2 || m_family != PDP11_FAMILY_1801VM2))
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "bus_sync requires 1801vm2 timing = vm2 or vm1806");
    if (m_bus_sync) m_live_forms.resize(LIVE_FORMS);
    m_timing_vm3 = (timing == "vm3");
    // With timing = vm3, reply_clocks counts CLC cycles from DIN/DOUT
    // to the memory reply. On the МС1201.04 the КР1801ВП1-119 DRAM
    // controller (D14) sends ERPLY through D38/D40. We have no model
    // of D14, so we use 4 clocks to approximate the published rate of
    // 800,000 register-to-register instructions per second on the
    // МС1201.03/.04. MOV R,R takes 7 clocks at 5.5 MHz in the ВМ3 model.
    m_reply_clocks = read_confg_value(cd, "reply_clocks", false, (unsigned int)4);

    // Legacy halt_sel enables the console only when nonzero. Explicit
    // sel also enables it at zero. Neither parameter applies to the VM1.
    core->halt_sel = read_confg_value(cd, "halt_sel", false, (unsigned int)0);
    core->sel_present = false;
    // The legacy RSEL (000020) value defaults to start_address alone,
    // without any board mode bits added.
    core->una_value = read_confg_value(cd, "una_value", false, (unsigned int)core->start_address);
    const std::string sel = read_confg_value(cd, "sel", false, std::string(""));
    if (!sel.empty() && m_family == PDP11_FAMILY_1801VM2) {
        const unsigned int v = parse_numeric_value(sel) & 0177777;
        core->sel_present = true;
        core->halt_sel = v;
        core->una_value = v;
        core->start_address = (uint16_t)(v & 0177400);
        core->start_from_vector = true;
    }
    core->virq_no_reply = m_family == PDP11_FAMILY_1801VM2 &&
        read_confg_value(cd, "virq_no_reply", false, false);
    if (core->virq_no_reply && !core->sel_present && core->halt_sel == 0)
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{CPU|virq_no_reply requires SEL}: " + name);
    // On the ВМ3, start_halt starts the console monitor at reset,
    // as with the board switch set to "пульт" (console).
    core->start_in_halt = read_confg_value(cd, "start_halt", false, false);
    // Enable the FP11 floating-point adapter on the F-11.
    core->has_fp = m_family == PDP11_FAMILY_F11 && read_confg_value(cd, "fp", false, false);

    // Drive halt_mode now. The mapper samples it on the first access,
    // and the core reports only changes. An undriven interface would
    // keep its initial _FFFF value and select the console map.
    set_halt_mode(core->get_context()->halt_mode);

    return emulator::Result::ok();
}

void k1801vm1::reset(bool cold)
{
    m_reset_fall = 0;
    i_init.change(0); // INIT is inactive before the first RESET pulse.
    CPU::reset(cold);
    // The first execute() after reset release calls core->reset().
    // On a vectored start the ВМ2 asserts halt_mode before reading
    // the vector so the mapper selects the console address space.
}

void k1801vm1::save_state(StateWriter &w)
{
    CPU::save_state(w);

    pdp11context * c = core->get_context();
    w.array("R", c->R, 8);
    w.u("PSW", c->PSW);
    w.b("halted", c->halted);
    w.b("halt_mode", c->halt_mode);
    w.b("stop", c->stop);
    w.u("console_pc", c->console_pc);
    w.u("console_psw", c->console_psw);

    // A snapshot taken between instructions must preserve pending
    // requests or the CPU will miss the interrupt on resume.
    pdp11core::saved_latches s;
    core->get_latches(s);
    w.b("step_pending", s.step_pending);
    w.b("virq", s.is_virq);
    w.u("virq_vector", s.virq_vector);
    w.b("irq2", s.is_irq2);
    if (m_irq2_late) w.b("irq2_late", true);
    w.b("irq3", s.is_irq3);
    w.u("irq_seen", s.irq_seen);
    w.b("halt_req", s.is_halt_req);
    w.b("halt_pin", s.halt_pin);
    w.b("aclo", s.is_aclo);
    w.b("abort", s.abort);
    w.b("no_trace", s.no_trace);
    w.b("no_poll", s.no_poll);
    w.b("vm2_timeout", s.vm2_timeout);
    w.n("iako_count", core->m_iako_count);
    w.n("iako_timeouts", core->m_iako_timeouts);

    w.b("held_in_reset", m_held_in_reset);
    w.b("dclo_active", m_dclo_active);
    w.b("aclo_active", m_aclo_active);

    if (core->is_vm3()) {
        uint16_t v[pdp11core::VM3_STATE_WORDS];
        core->get_vm3(v);
        w.array("vm3", v, pdp11core::VM3_STATE_WORDS);
    }
    if (core->has_fp) {
        uint16_t f[pdp11core::FP_STATE_WORDS];
        core->get_fp(f);
        w.array("fp", f, pdp11core::FP_STATE_WORDS);
    }

    // Preserve the phase of the bus cycles relative to the ВП1-037.
    // Otherwise the БК0011М memory access windows shift on resume.
    if (m_timing) {
        w.n64("timing_now", m_timing->m_now);
        w.n64("timing_start", m_timing->m_start);
        if (m_timing->m_wait_poll != 0) w.n64("timing_wait_poll", m_timing->m_wait_poll);
        if (m_timing->m_release != 0) {
            w.n64("timing_release", m_timing->m_release);
            w.u("timing_release_tail", m_timing->m_release_tail);
        }
        if (m_timing_vm2) {
            w.n64("timing_s0", m_timing->m_s0);
            w.u("timing_kind", m_timing->m_kind2);
            w.u("timing_flags", m_timing->m_flags2);
            if (m_bus_sync) {
                if (core->m_bus_poll) w.u("bus_poll", core->m_bus_poll);
                if (!m_evnt_armed) w.b("evnt_armed", false);
                if (m_opcode.valid && m_opcode.early_poll) w.u("fetch_poll", m_opcode.early_poll);
                w.n("bus_reads", m_bus_reads);
                w.n("bus_writes", m_bus_writes);
                w.n("timeouts", m_timeouts);
                w.u("timeout_address", m_timeout_address);
                w.u("timeout_pc", m_timeout_pc);
                w.n("irq2_edges", m_irq2_edges);
                w.n("aclo_asserts", m_aclo_asserts);
                w.n("aclo_releases", m_aclo_releases);
                w.n("trap_count", core->m_trap_count);
                w.u("trap_vector", core->m_trap_vector);
                w.u("trap_pc", core->m_trap_pc);
                w.b("fetch_valid", m_opcode.valid);
                w.b("fetch_halt", m_opcode.halt);
                w.b("fetch_timeout", m_opcode.timeout);
                if (m_opcode.valid && m_opcode.abort_sel) w.b("fetch_abort", true);
                if (m_opcode.valid && m_opcode.slow_branch) w.b("fetch_slow_branch", true);
                if (m_opcode.valid && m_opcode.go_delay) w.u("fetch_go_delay", m_opcode.go_delay);
                if (m_opcode.valid && m_opcode.hold_cpc) w.b("fetch_hold_cpc", true);
                w.u("fetch_address", m_opcode.address);
                w.u("fetch_word", m_opcode.word);
                if (m_opcode.valid && m_opcode.pc2.words) {
                    w.u("fetch_pc2", m_opcode.pc2.target);
                    w.u("fetch_pc2_words", m_opcode.pc2.words);
                    if (m_opcode.pc2.words == 2 && m_opcode.pc2.first != (uint16_t)(m_opcode.address + 2))
                        w.u("fetch_pc2_first", m_opcode.pc2.first);
                }
                if (m_opcode.valid && m_opcode.buffered) w.u("fetch_buffered", m_opcode.buffered, 17);
                if (m_opcode.valid && m_opcode.init_delay) w.u("fetch_init_delay", m_opcode.init_delay);
                if (m_reset_fall) w.n64("reset_fall", m_reset_fall);
            }
        }
    }

    // LOG cpu.history reads a diagnostic ring of 256 instruction
    // addresses. Execution does not depend on it, so omit it from
    // snapshots.
}

emulator::Result k1801vm1::load_state(const StateReader &r)
{
    emulator::Result res = CPU::load_state(r);
    if (!res) return res;

    pdp11context * c = core->get_context();
    r.array("R", c->R, 8);
    r.u("PSW", c->PSW);
    r.b("halted", c->halted);
    r.b("halt_mode", c->halt_mode);
    r.b("stop", c->stop);
    r.u("console_pc", c->console_pc);
    r.u("console_psw", c->console_psw);

    pdp11core::saved_latches s;
    core->get_latches(s);
    r.b("step_pending", s.step_pending);
    r.b("virq", s.is_virq);
    r.u("virq_vector", s.virq_vector);
    r.b("irq2", s.is_irq2);
    m_irq2_late = false;
    r.b("irq2_late", m_irq2_late);
    r.b("irq3", s.is_irq3);
    r.u("irq_seen", s.irq_seen);
    r.b("halt_req", s.is_halt_req);
    r.b("halt_pin", s.halt_pin);
    r.b("aclo", s.is_aclo);
    r.b("abort", s.abort);
    r.b("no_trace", s.no_trace);
    r.b("no_poll", s.no_poll);
    r.b("vm2_timeout", s.vm2_timeout);
    r.u("iako_count", core->m_iako_count);
    r.u("iako_timeouts", core->m_iako_timeouts);
    core->set_latches(s);

    r.b("held_in_reset", m_held_in_reset);
    r.b("dclo_active", m_dclo_active);
    r.b("aclo_active", m_aclo_active);
    if (core->is_vm3()) {
        uint16_t v[pdp11core::VM3_STATE_WORDS] = {};
        if (r.array("vm3", v, pdp11core::VM3_STATE_WORDS)) core->set_vm3(v);
    }
    if (core->has_fp) {
        uint16_t f[pdp11core::FP_STATE_WORDS] = {};
        if (r.array("fp", f, pdp11core::FP_STATE_WORDS)) core->set_fp(f);
    }
    if (m_timing) {
        r.n64("timing_now", m_timing->m_now);
        r.n64("timing_start", m_timing->m_start);
        m_timing->m_wait_poll = 0;
        r.n64("timing_wait_poll", m_timing->m_wait_poll);
        // If WAIT comes first after restore, its poll depends on the
        // previous instruction's bus release time and tail.
        m_timing->m_release = 0;
        r.n64("timing_release", m_timing->m_release);
        unsigned int release_tail = 0;
        r.u("timing_release_tail", release_tail);
        m_timing->m_release_tail = (uint8_t)release_tail;
        if (m_timing_vm2) {
            unsigned int kind = 0;
            r.n64("timing_s0", m_timing->m_s0);
            r.u("timing_kind", kind);
            m_timing->m_kind2 = (uint8_t)(kind < 3 ? kind : 0);
            unsigned int flags = Vm1BusTiming::F2_PREV_DATA_FREE;
            r.u("timing_flags", flags);
            m_timing->m_flags2 = (uint8_t)(flags & (m_bus_sync ? 31 : 7));
            if (m_bus_sync) {
                m_opcode = Fetch();
                core->m_bus_poll = 0;
                r.u("bus_poll", core->m_bus_poll);
                m_evnt_armed = true;
                r.b("evnt_armed", m_evnt_armed);
                r.u("fetch_poll", m_opcode.early_poll);
                r.u("bus_reads", m_bus_reads);
                r.u("bus_writes", m_bus_writes);
                r.u("timeouts", m_timeouts);
                r.u("timeout_address", m_timeout_address);
                r.u("timeout_pc", m_timeout_pc);
                r.u("irq2_edges", m_irq2_edges);
                r.u("aclo_asserts", m_aclo_asserts);
                r.u("aclo_releases", m_aclo_releases);
                r.u("trap_count", core->m_trap_count);
                r.u("trap_vector", core->m_trap_vector);
                r.u("trap_pc", core->m_trap_pc);
                r.b("fetch_valid", m_opcode.valid);
                r.b("fetch_halt", m_opcode.halt);
                r.b("fetch_timeout", m_opcode.timeout);
                r.b("fetch_abort", m_opcode.abort_sel);
                r.b("fetch_hold_cpc", m_opcode.hold_cpc);
                unsigned delay = 0;
                r.b("fetch_slow_branch", m_opcode.slow_branch);
                r.u("fetch_go_delay", delay);
                if (delay > 4 || (delay && !m_opcode.slow_branch) ||
                    (m_opcode.slow_branch && (!core->vm1806 || !m_opcode.valid || m_opcode.timeout)))
                    return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid N1806 branch state");
                m_opcode.go_delay = (uint8_t)delay;
                r.u("fetch_address", m_opcode.address);
                r.u("fetch_word", m_opcode.word);
                unsigned pc2 = 0, words = 0;
                // Older ASH snapshots always use the sequential address first.
                unsigned first = (uint16_t)(m_opcode.address + 2);
                const bool has_first = r.u("fetch_pc2_first", first);
                const bool has_pc2 = r.u("fetch_pc2", pc2);
                if (r.u("fetch_pc2_words", words) != has_pc2 ||
                    (has_first && (words != 2 || first > 0xffff)) ||
                    (has_pc2 && (!core->vm1806 || !m_opcode.valid || m_opcode.timeout ||
                                 pc2 > 0xffff || words < 1 || words > 2)))
                    return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid N1806 PC2 state");
                m_opcode.pc2.first = (uint16_t)first;
                m_opcode.pc2.target = (uint16_t)pc2;
                m_opcode.pc2.words = (uint8_t)words;
                // Older writers omitted the valid bit but emitted the key
                // only for a full buffer, even when the second word was 0.
                if (r.u("fetch_buffered", m_opcode.buffered)) m_opcode.buffered |= 0x10000;
                r.u("fetch_init_delay", m_opcode.init_delay);
                m_reset_fall = 0;
                r.n64("reset_fall", m_reset_fall);
                if (s.irq_seen > 7 || core->m_bus_poll > 63 || m_opcode.early_poll > 31 ||
                    kind > 2 || flags > 31 || release_tail > 255 ||
                    m_opcode.buffered > 0x1ffff || m_opcode.address > 0xffff || m_opcode.word > 0xffff ||
                    (!m_opcode.valid && (m_opcode.buffered || m_opcode.init_delay || m_opcode.early_poll ||
                                         m_opcode.abort_sel || m_opcode.hold_cpc)))
                    return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid VM2 fetch state");
            }
        }
        m_timing->state_restored();
    }
    return emulator::Result::ok();
}

unsigned int k1801vm1::read_mem(unsigned int address)
{
    unsigned int v = mm->read(address) & 0xFF;
    note_timeout(address);
    return v;
}

void k1801vm1::write_mem(unsigned int address, unsigned int data)
{
    mm->write(address, data & 0xFF);
    note_timeout(address);
}

unsigned int k1801vm1::read_mem_word(unsigned int address)
{
    unsigned int v = ((address & 1) ? mm->read_word_odd(address) : mm->read_word(address)) & 0xFFFF;
    note_timeout(address & ~1u);
    return v;
}

void k1801vm1::write_mem_word(unsigned int address, unsigned int data)
{
    if (address & 1) mm->write_word_odd(address, data & 0xFFFF);
    else mm->write_word(address, data & 0xFFFF);
    note_timeout(address & ~1u);
}

void k1801vm1::bus_address(unsigned int address, bool write, unsigned int width, bool continuation)
{
    if (m_bus_observer != nullptr)
        m_bus_observer->bus_address(address, write, width, continuation, mm->responds(address, write ? MODE_W : MODE_R));
}
void k1801vm1::bus_complete(unsigned int address, bool write, unsigned int width, unsigned int data)
{
    if (m_bus_observer != nullptr) m_bus_observer->bus_complete(address, write, width, data, !mm->no_device);
}

bool k1801vm1::bus_timeout()
{
    return mm->no_device;
}

void k1801vm1::virq_acknowledged(unsigned int vector)
{
    i_iako.change(vector & 0xFFFF);
    i_iako.change(0);
}

void k1801vm1::bus_init()
{
    if (m_bus_sync) {
        live_discard_fetch();
        return;
    }
    i_init.change(1);
    i_init.change(0);
}

void k1801vm1::set_halt_mode(bool state)
{
    if (m_bus_sync && !reset_mode) {
        if (state && live.hold_cpc && !live.fault && !m_halt_before &&
            (!core->m_last_command || (core->m_last_command & 0177740) == 0075000))
            core->get_context()->console_pc = (uint16_t)live.pc;
        // MFUS/MTUS select USER for data alone. START/STEP discard a
        // console stream word before the target in the restored map.
        if (!state && live.decoded && !live.fault)
            live_prefix(false);
        if (state && core->m_last_iako_timeout && !live.fault) {
            live.plan.form = Vm1BusTiming::F2_INTERRUPT_VIRQ;
            live.plan.n = Vm1BusTiming::steps2_of(live.plan.form, &live.plan.steps);
            live_prefix(false);
        }
    }
    i_halt_mode.change(state? 1 : 0);
}

void k1801vm1::note_timeout(unsigned int address)
{
    if (!mm->no_device) return;
    m_timeouts++;
    m_timeout_address = address & (core->is_vm3() ? 0x7FFFFFu : 0xFFFFu);
    m_timeout_pc = core->get_pc();
}

std::vector<DeviceFieldInfo> k1801vm1::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = CPU::get_device_fields();
    if (m_family == PDP11_FAMILY_1801VM2)
        r.push_back({"vm1806", "Experimental N1806VM2 profile selected", false});
    if (m_bus_sync) {
        r.push_back({"fetch_buffered", "VM2 second ready word, bit 16 valid", false});
        r.push_back({"fetch_poll", "VM2 priority sample during preceding DOUT", false});
        r.push_back({"fetch_abort", "VM2 required fetch pending timeout SEL", false});
        r.push_back({"fetch_hold_cpc", "VM2 target DIN inhibited the CPC update", false});
        r.push_back({"evnt_armed", "VM2 EVNT latch ready for the next edge", false});
        r.push_back({"bus_poll", "VM2 sampled IRQ2/IRQ3/VIRQ/HALT, bit 4 valid, bit 5 RESET refill", false});
        r.push_back({"bus_accesses", "VM2 answered reads and writes including prefetch", false});
        r.push_back({"fetch_init_delay", "Pending INIT after PC source reread (CLC from release)", false});
    }
    if (m_timing_vm2)
        r.push_back({"bus_clocks", "VM2 elapsed CLC and bus anchor CLC (low, high 32 bits each)", false});
    r.push_back({"timeouts",        "Number of bus timeouts since start",       false});
    r.push_back({"timeout_address", "Address of the last bus timeout",          false});
    r.push_back({"timeout_pc",      "PC of the instruction that timed out last", false});
    r.push_back({"traps",           "Number of traps and interrupts taken",     false});
    r.push_back({"irq2_requests",   "Requests that came on ~irq2 (EVNT), taken or not", false});
    r.push_back({"aclo_edges",      "Edges of ~aclo: asserted, released", false});
    r.push_back({"trap_vector",     "Vector of the last trap or interrupt",     false});
    r.push_back({"trap_pc",         "PC saved by the last trap or interrupt",   false});
    r.push_back({"sel",             "Value of the board SEL register", false});
    r.push_back({"sel_present",     "VM2 console SEL is present, including zero and legacy halt_sel", false});
    r.push_back({"psw",             "Full PSW word, including the VM2 HALT bit", false});
    r.push_back({"cpc",             "VM2 console PC copy", false});
    r.push_back({"cpsw",            "VM2 console PSW copy", false});
    r.push_back({"halt_mode",       "Console address space is selected", false});
    r.push_back({"iako_count",      "Vectored acknowledge cycles, answered or not", false});
    r.push_back({"iako_timeouts",   "Vectored acknowledge cycles without a reply", false});
    r.push_back({"history",         "Addresses of the last commands executed, oldest first (from,to count back from the newest)", true});
    r.push_back({"halt_history",    "The same ring as it was at the last entry into the console (halt) mode", true});
    if (core->is_vm3()) {
        r.push_back({"mmu",  "ВМ3: SR0, SR2, SR3, HPAR", false});
        r.push_back({"sps",  "ВМ3: указатели стека ядра и пользователя (вне текущего режима)", false});
        r.push_back({"par",  "ВМ3: PAR ядра 0-7, затем пользователя 0-7", false});
        r.push_back({"pdr",  "ВМ3: PDR ядра 0-7, затем пользователя 0-7", false});
    }
    if (core->has_fp) {
        r.push_back({"fps",  "FP11: регистр состояния", false});
        r.push_back({"fec",  "FP11: код последней ошибки", false});
        r.push_back({"fea",  "FP11: адрес команды с последней ошибкой", false});
        r.push_back({"ac",   "FP11: накопители AC0-AC5, по четыре слова", false});
    }
    return r;
}

bool k1801vm1::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    out.numeric = true;
    out.width = 16;
    if (field == "vm1806" && m_family == PDP11_FAMILY_1801VM2) {
        out.values.push_back(core->vm1806);
        return true;
    }
    if (field == "fetch_buffered" && m_bus_sync) {
        out.width = 32;
        out.values = {m_opcode.valid ? m_opcode.buffered : 0u};
        return true;
    }
    if (field == "fetch_poll" && m_bus_sync) {
        out.values = {m_opcode.valid ? unsigned(m_opcode.early_poll) : 0u};
        return true;
    }
    if (field == "fetch_abort" && m_bus_sync) {
        out.values = {unsigned(m_opcode.valid && m_opcode.abort_sel)};
        return true;
    }
    if (field == "fetch_hold_cpc" && m_bus_sync) {
        out.values = {unsigned(m_opcode.valid && m_opcode.hold_cpc)};
        return true;
    }
    if (field == "evnt_armed" && m_bus_sync) {
        out.values = {unsigned(m_evnt_armed)};
        return true;
    }
    if (field == "bus_poll" && m_bus_sync) {
        out.values = {unsigned(core->m_bus_poll)};
        return true;
    }
    if (field == "fetch_init_delay" && m_bus_sync) {
        out.values = {m_opcode.valid ? unsigned(m_opcode.init_delay) : 0u};
        return true;
    }
    if (field == "bus_accesses" && m_bus_sync) {
        out.width = 32;
        out.values = {m_bus_reads, m_bus_writes};
        return true;
    }
    if (field == "bus_clocks" && m_timing_vm2) {
        out.width = 32;
        for (uint64_t ticks : {m_timing->m_now, m_timing->m_start}) {
            const uint64_t clocks = ticks / Vm1BusTiming::TICKS_PER_CLOCK;
            out.values.push_back(static_cast<unsigned int>(clocks));
            out.values.push_back(static_cast<unsigned int>(clocks >> 32));
        }
        return true;
    }
    if (field == "timeouts")        { out.values.push_back(m_timeouts);        return true; }
    if (field == "timeout_address") { out.values.push_back(m_timeout_address); return true; }
    if (field == "timeout_pc")      { out.values.push_back(m_timeout_pc);      return true; }
    if (field == "traps")           { out.values.push_back(core->m_trap_count);  return true; }
    if (field == "aclo_edges")      { out.values.push_back(m_aclo_asserts); out.values.push_back(m_aclo_releases); return true; }
    if (field == "irq2_requests")   { out.values.push_back(m_irq2_edges);        return true; }
    if (field == "trap_vector")     { out.values.push_back(core->m_trap_vector); return true; }
    if (field == "trap_pc")         { out.values.push_back(core->m_trap_pc);     return true; }
    if (field == "sel")             { out.values.push_back(core->una_value); return true; }
    if (field == "sel_present")     { out.values.push_back(m_family == PDP11_FAMILY_1801VM2 && (core->sel_present || core->halt_sel != 0)); return true; }
    if (field == "psw")             { out.values.push_back(core->debug_psw()); return true; }
    if (field == "cpc")             { out.values.push_back(core->get_context()->console_pc); return true; }
    if (field == "cpsw")            { out.values.push_back(core->get_context()->console_psw); return true; }
    if (field == "halt_mode")       { out.values.push_back(core->get_context()->halt_mode); return true; }
    if (field == "iako_count")      { out.values.push_back(core->m_iako_count); return true; }
    if (field == "iako_timeouts")   { out.values.push_back(core->m_iako_timeouts); return true; }
    if (core->is_vm3() && (field == "mmu" || field == "sps" || field == "par" || field == "pdr")) {
        uint16_t v[pdp11core::VM3_STATE_WORDS];
        core->get_vm3(v);
        unsigned int from_i = 0, count = 0;
        if (field == "sps") { from_i = 0; count = 4; }
        else if (field == "par") { from_i = 4; count = 16; }
        else if (field == "pdr") { from_i = 20; count = 16; }
        else { from_i = 36; count = 4; }
        for (unsigned int i = 0; i < count; i++) out.values.push_back(v[from_i + i]);
        return true;
    }
    if (core->has_fp && (field == "ac" || field == "fps" || field == "fec" || field == "fea")) {
        uint16_t f[pdp11core::FP_STATE_WORDS];
        core->get_fp(f);
        // Snapshot order is AC0-AC5 followed by FPS, FEC and FEA.
        const unsigned int status = pdp11core::FP_STATE_WORDS - 3;
        if (field == "ac")
            for (unsigned int i = 0; i < status; i++) out.values.push_back(f[i]);
        else
            out.values.push_back(f[status + ((field == "fps") ? 0 : (field == "fec") ? 1 : 2)]);
        return true;
    }
    if (field == "history" || field == "halt_history") {
        // With no range, return the entire ring. history(n) returns the
        // last n instruction addresses, oldest first, up to the ring size.
        const bool halt = (field == "halt_history");
        const uint16_t * ring = halt ? core->m_halt_history : core->m_history;
        const unsigned int pos = halt ? core->m_halt_history_pos : core->m_history_pos;
        const unsigned int size = pdp11core::HISTORY_SIZE;
        unsigned int n = (from == 0 && to == 0)? size : ((from > size)? size : from);
        for (unsigned int i = n; i > 0; i--)
            out.values.push_back(ring[(pos - i) & (size - 1)]);
        return true;
    }
    out.width = 0;
    out.numeric = false;
    return CPU::get_field(field, from, to, out);
}

std::vector<std::pair<std::string, std::string>> k1801vm1::get_registers()
{
    pdp11context * c = core->get_context();
    return {
        {"R0", oct_str(c->R[0], 6)},
        {"R1", oct_str(c->R[1], 6)},
        {"R2", oct_str(c->R[2], 6)},
        {"R3", oct_str(c->R[3], 6)},
        {"R4", oct_str(c->R[4], 6)},
        {"R5", oct_str(c->R[5], 6)},
        {"-1", ""},
        {"SP", oct_str(c->R[6], 6)},
        {"PC", oct_str(c->R[7], 6)},
        {"-2", ""},
        {"PSW", oct_str(c->PSW, 6)}
    };
}

std::vector<std::pair<std::string, std::string>> k1801vm1::get_flags()
{
    pdp11context * c = core->get_context();
    return {
        {"C", std::to_string(((c->PSW & PDP11::F_C) != 0) ? 1 : 0)},
        {"V", std::to_string(((c->PSW & PDP11::F_V) != 0) ? 1 : 0)},
        {"Z", std::to_string(((c->PSW & PDP11::F_Z) != 0) ? 1 : 0)},
        {"N", std::to_string(((c->PSW & PDP11::F_N) != 0) ? 1 : 0)},
        {"T", std::to_string(((c->PSW & PDP11::F_T) != 0) ? 1 : 0)},
        {"I", std::to_string(((c->PSW & PDP11::F_MASK) != 0) ? 1 : 0)}
    };
}

// The debugger translates 16-bit addresses through the ВМ3 or F-11 MMU
// without raising faults or updating SR0 or the PDRs. In ВМ3 console
// mode the low 32 KiB select shadow memory. Wider addresses are already
// physical. Use the mapper's debug accessors to avoid bus side effects.
bool k1801vm1::debug_address(unsigned int address, uint32_t &pa) const
{
    if (core->is_vm3() && address <= 0xFFFF)
        return core->vm3_peek_address((uint16_t)address, pa);
    pa = address;
    return true;
}

unsigned int k1801vm1::peek_mem(unsigned int address)
{
    uint32_t pa;
    return debug_address(address, pa) ? CPU::peek_mem(pa) : 0xFF;
}

bool k1801vm1::poke_mem(unsigned int address, unsigned int value)
{
    uint32_t pa;
    return debug_address(address, pa) && CPU::poke_mem(pa, value);
}

bool k1801vm1::mem_writable(unsigned int address)
{
    uint32_t pa;
    return debug_address(address, pa) && CPU::mem_writable(pa);
}

unsigned int k1801vm1::get_command()
{
    // The debugger and LOG cpu.command need a peek. A real fetch could
    // leave a timeout for the next instruction and add a spurious bus
    // cycle to the timing model.
    const unsigned int pc = get_pc() & 0xFFFE;
    return peek_mem(pc) | (peek_mem(pc + 1) << 8);
}

unsigned int k1801vm1::get_pc()
{
    return core->get_pc();
}

void k1801vm1::set_context_value(const std::string &name, unsigned int value)
{
    pdp11context * c = core->get_context();

    if (name == "PC") {
        if (m_reset_fall) {
            m_reset_fall = 0;
            i_init.change(0);
            core->cancel_reset();
        }
        c->R[PDP11::REG_PC] = (uint16_t)value;
        m_opcode.valid = false;
        if (m_bus_sync) {
            m_timing->drop_refetch();
            m_timing->m_flags2 &= ~(Vm1BusTiming::F2_DECODED | Vm1BusTiming::F2_BUFFER_FULL);
            core->m_bus_poll = 0;
        }
    }
    else if (name == "SP")
        c->R[PDP11::REG_SP] = (uint16_t)value;
    else if (name == "PSW")
        // Editing the flags must not copy the displayed HALT bit into the low-byte register.
        c->PSW = (uint16_t)(m_family == PDP11_FAMILY_1801VM2 ? value & 0377 : value);
    else if (m_family == PDP11_FAMILY_1801VM2 && name == "CPC")
        c->console_pc = (uint16_t)value;
    else if (m_family == PDP11_FAMILY_1801VM2 && name == "CPSW")
        c->console_psw = (uint16_t)value;
    else if (name.size() == 2 && name[0] == 'R' && name[1] >= '0' && name[1] <= '5')
        c->R[name[1] - '0'] = (uint16_t)value;
    else if (core->is_vm3())
        set_mmu_register(name, value);
}

//----------------------- memory management in the debugger -----------------//

// On the ВМ3 and F-11 the debugger lists MMU registers after PSW.
// Keep the format of LOG cpu.registers stable for regression tests.
// Scripts can read the MMU state through sps, mmu, par and pdr.

// Names in display order. An empty string separates register groups.
std::vector<std::string> k1801vm1::mmu_register_names() const
{
    static const char * const sets[4] = {"KPAR", "KPDR", "UPAR", "UPDR"};
    std::vector<std::string> r;
    if (!core->is_vm3()) return r;
    r.push_back("");
    r.push_back("KSP");
    r.push_back("USP");
    r.push_back("");
    r.push_back("SR0");
    r.push_back("SR2");
    r.push_back("SR3");
    if (!core->is_f11()) r.push_back("HPAR");
    for (int s = 0; s < 4; s++) {
        r.push_back("");
        for (int page = 0; page < 8; page++) r.push_back(std::string(sets[s]) + (char)('0' + page));
    }
    return r;
}

// Return the register's word index in get_vm3(), or -1 for an unknown
// name. If is_current is set, the active stack pointer lives in R6.
int k1801vm1::mmu_word(const std::string &name, bool &is_current) const
{
    is_current = false;
    if (name == "KSP" || name == "USP") {
        // PSW bit 15 selects the active stack pointer (see vm3_sp_index()).
        const int word = (name == "KSP") ? 0 : 3;
        const unsigned int mode = (core->get_context()->PSW >> 14) & 3;
        is_current = (((mode & 2) ? 3 : 0) == word);
        return word;
    }
    if (name == "SR0") return 36;
    if (name == "SR2") return 37;
    if (name == "SR3") return 38;
    if (name == "HPAR" && !core->is_f11()) return 39;
    if (name.size() == 5 && name[4] >= '0' && name[4] <= '7') {
        const int page = name[4] - '0';
        const std::string set = name.substr(0, 4);
        if (set == "KPAR") return 4 + page;
        if (set == "UPAR") return 12 + page;
        if (set == "KPDR") return 20 + page;
        if (set == "UPDR") return 28 + page;
    }
    return -1;
}

// Debugger writes replace the entire word, just as snapshot loads do.
void k1801vm1::set_mmu_register(const std::string &name, unsigned int value)
{
    bool is_current;
    const int word = mmu_word(name, is_current);
    if (word < 0) return;
    if (is_current) {
        core->get_context()->R[PDP11::REG_SP] = (uint16_t)value;
        return;
    }
    uint16_t v[pdp11core::VM3_STATE_WORDS];
    core->get_vm3(v);
    v[word] = (uint16_t)value;
    core->set_vm3(v);
}

std::vector<std::string> k1801vm1::get_context_names()
{
    std::vector<std::string> names = CPU::get_context_names();
    if (m_family == PDP11_FAMILY_1801VM2) {
        names.push_back("CPC");
        names.push_back("CPSW");
        return names;
    }
    for (const std::string &n : mmu_register_names())
        if (!n.empty()) names.push_back(n);
    return names;
}

std::vector<CpuRegister> k1801vm1::get_register_values()
{
    std::vector<CpuRegister> r = CPU::get_register_values();
    if (m_family == PDP11_FAMILY_1801VM2) {
        const pdp11context *c = core->get_context();
        for (CpuRegister &reg : r)
            if (reg.name == "PSW") reg.value = core->debug_psw();
        r.push_back({"", 0, 0});
        r.push_back({"CPC", c->console_pc, 16});
        r.push_back({"CPSW", c->console_psw, 16});
        return r;
    }
    if (!core->is_vm3()) return r;
    uint16_t v[pdp11core::VM3_STATE_WORDS];
    core->get_vm3(v);
    for (const std::string &name : mmu_register_names()) {
        CpuRegister reg;
        reg.name = name;
        reg.value = 0;
        reg.bits = 0;
        bool is_current;
        const int word = name.empty() ? -1 : mmu_word(name, is_current);
        if (word >= 0) {
            reg.value = is_current ? core->get_context()->R[PDP11::REG_SP] : v[word];
            reg.bits = 16;
        }
        r.push_back(reg);
    }
    return r;
}

void k1801vm1::interface_callback(unsigned int callback_id, unsigned int new_value, MAYBE_UNUSED unsigned int old_value)
{
    // The bus signals of the 1801 series are active low
    bool active = (new_value & 1) == 0;

    switch (callback_id) {
    case CALLBACK_VIRQ:
        core->set_virq(active, (uint16_t)i_vector.value);
        break;
    case CALLBACK_IRQ2:
        if (active && (old_value & 1) != 0) m_irq2_edges++;
        if (active && m_timing && !m_timing_vm2 && !core->evnt() && im->event_age < m_timing->m_poll_age)
            m_irq2_late = true;
        else if (!m_bus_sync) core->set_irq2(active);
        break;
    case CALLBACK_IRQ3:
        core->set_irq3(active);
        break;
    case CALLBACK_HALT:
        core->set_halt(active);
        break;
    case CALLBACK_DCLO:
        // DCLO holds the CPU in reset. An unconnected ~dclo stays inactive.
        // On power-up the ДВК panel releases АИП (~dclo) 10 ms before АСП
        // (~aclo). Restart at the startup address once both lines are
        // inactive. Releasing ACLO at this point causes no interrupt.
        m_dclo_active = active;
        if (active) {
            m_held_in_reset = true;
        } else if (m_held_in_reset && !m_aclo_active) {
            m_held_in_reset = false;
            reset_mode = true;
        }
        break;
    case CALLBACK_ACLO:
        // The falling edge of nACLO warns of impending power loss and
        // requests interrupt 024 (ВМ1 description, aclo_fall in the ВМ2
        // model, also UKNCBTL). While held in reset, count the edge but
        // raise no request. After DCLO, the CPU waits for ACLO to clear
        // before starting. A running CPU ignores that release. The ВМ1
        // uses ACIN only at startup. An unconnected ACLO stays inactive.
        if (active && !m_aclo_active) m_aclo_asserts++;
        if (!active && m_aclo_active) m_aclo_releases++;
        if (active) {
            if (!m_aclo_active && !m_held_in_reset) core->set_aclo(true);
            m_aclo_active = true;
        } else if (m_aclo_active) {
            m_aclo_active = false;
            if (m_held_in_reset && !m_dclo_active) {
                m_held_in_reset = false;
                reset_mode = true;
            }
        }
        break;
    }
}

unsigned int k1801vm1::execute()
{
    // A CPU held in reset still consumes eight clocks per idle step,
    // as in WAIT (pdp11core.cpp, C_IDLE). Returning zero would freeze
    // emulated time as a debugger stop does. On the УК-НЦ the peripheral
    // processor must keep running so it can release the central processor
    // after power-up.
    if (m_held_in_reset) {
        if (m_timing) m_timing->idle(8);
        return 8;
    }

    if (reset_mode)
    {
        m_opcode.valid = false;
        if (m_bus_sync) {
            // Preserve the odd power-on anchor and the absolute DRAM phase.
            const uint64_t clc = m_timing->m_now / Vm1BusTiming::TICKS_PER_CLOCK;
            m_timing->restart_vm2((clc | 1) * Vm1BusTiming::TICKS_PER_CLOCK);
        }
        core->reset();
        m_irq2_late = false;
        m_evnt_armed = true;
        core->m_bus_poll = 0;
        // A board with no IAKO responder holds VIRQ as a level, including
        // across DCLO. Reset must not consume it without an acknowledge.
        if (core->virq_no_reply) core->set_virq((i_virq.value & 1) == 0, (uint16_t)i_vector.value);
        reset_mode = false;
        if (m_timing) {
            m_timing->discard();
            m_timing->m_wait_poll = 0;
        }
    }

    if (m_debug == DEBUG_STOPPED)
        return 0;

    // Account for bus cycles taken by a DMA controller (see CPU::hold()).
    unsigned int held = take_hold();
    if (held > 0) {
        if (m_timing) m_timing->idle(held);
        return held;
    }

    if (m_debug != DEBUG_OFF) debug_before();
    core->bus_offset = 0;
    core->bus_extra = 0;
    if (m_timing_vm2) m_halt_before = core->get_context()->halt_mode;
    const bool vm1_timed = m_timing && !m_timing_vm2;
    const bool waiting = vm1_timed && core->get_context()->halted;
    bool stepped = false;
    if (m_bus_sync) {
        // Start each instruction with an empty bus plan and stream.
        // A constant template avoids building a temporary on every step.
        static const Live empty{};
        live = empty;
        live.origin = m_timing->m_now;
        if (m_timing->m_flags2 & Vm1BusTiming::F2_REFETCH) live_refetch();
        // STEP suppresses the poll before one instruction. An overlapping
        // RESET also suppresses it, but has its own pending INIT release.
        stepped = core->vm1806 && core->poll_deferred() && !m_reset_fall;
    }
    unsigned int cycles = core->execute();
    if (vm1_timed) {
        // A late edge was not eligible at the poll that selected this instruction.
        if (m_irq2_late) {
            core->set_irq2(true);
            m_irq2_late = false;
        }
        // WAIT idles in steps of 8 clocks, and an interrupt that came inside a
        // step was seen at its end: the БК frame interrupt reached the handler
        // 0-7 clocks late, by where the program had entered WAIT. The palette
        // demos time the beam from it (Babylona's calibration and picture are
        // the same code, and they drew a word apart). The step ends on the next
        // event of the devices instead, and the entry starts at the poll of the
        // chip that sees the request (Vm1BusTiming::wait_begun())
        if (core->m_last_kind == pdp11core::LAST_IDLE && cycles > 1) {
            const unsigned int e = im->dm->clocks_to_event(this);
            if (e < cycles) cycles = (e > 0) ? e : 1;
        } else if (core->m_last_kind == pdp11core::LAST_INTERRUPT) {
            if (waiting) m_timing->wait_interrupted();
        } else if (core->m_last_kind == pdp11core::LAST_INSN && core->m_last_command == 0000001
                   && !core->m_last_trapped && core->get_context()->halted) {
            m_timing->wait_begun();
        }
    }
    if (m_bus_sync) {
        cycles = finish_live(cycles);
        if (i_irq2.linked) live_clock_to(cycles);
        auto *ctx = core->get_context();
        if (stepped && live.plan.refetch && m_opcode.valid && !m_opcode.timeout &&
            core->stepped_virq()) {
            // N1806 PFITST: DOUT completed, but no frame or IAKO follows.
            // The normal stopped state still clocks the board until DCLO.
            ctx->stop = true;
            m_opcode.valid = false;
            m_timing->drop_refetch();
        }
        // PC1 advances on the opcode fetch. The console freezes these
        // copies on HALT entry, before fetching the monitor's first word.
        if (!ctx->halt_mode) {
            ctx->console_pc = m_opcode.valid && m_opcode.pc2.words ? m_opcode.pc2.target
                : (uint16_t)(core->get_pc() + (m_opcode.valid && !m_opcode.timeout && !m_opcode.hold_cpc ? 2 : 0));
            ctx->console_psw = ctx->PSW & 0377;
        }
    }
    else if (m_timing) cycles = timed_cycles(cycles);
    else if (m_timing_vm3) cycles = vm3_cycles(cycles);
    else if (core->bus_extra != 0) {
        const int c = (int)cycles + core->bus_extra;
        cycles = (c > 0) ? (unsigned int)c : 1;
    }

    if (m_debug != DEBUG_OFF) debug_after();

    return cycles;
}

// With timing = vm3, use the time measured on the chip model for each
// instruction form. Interrupts, traps and unmeasured forms keep the
// legacy cycle count.
unsigned int k1801vm1::vm3_cycles(unsigned int legacy)
{
    if (core->m_last_kind != pdp11core::LAST_INSN || core->m_last_trapped) return legacy;
    const unsigned int f = Vm1BusTiming::form2_of(core->m_last_command, core->m_last_taken, core->m_last_div_v);
    if (f >= Vm1BusTiming::F2_COUNT || VM3_FORM_CLOCKS[f] == 0) return legacy;
    // The bench measured each form at a delay of VM3_REF_REPLY clocks.
    // Short bus cycles overlap microcode execution, so the time varies
    // nonlinearly with the delay. For other delays use the slope measured
    // between VM3_REF_REPLY and VM3_REF_REPLY + 2.
    int c = VM3_FORM_CLOCKS[f]
        + ((int)VM3_FORM_SLOPE2[f] * ((int)m_reply_clocks - (int)VM3_REF_REPLY)) / 2;
    if (c < 1) c = 1;
    const uint16_t w = core->m_last_command;
    // The ASH and ASHC forms assume a zero shift. For n > 0, add 3n - 3
    // clocks for n steps left or 3n + 3 for n steps right. The bench
    // tested left shifts by 0, 5 and 10 and a right shift by 5.
    if ((w & 0177000) == 0072000 || (w & 0177000) == 0073000) {
        const int n = core->m_last_shift_n;
        if (n > 0) c += (int)VM3_SHIFT_CLOCKS * n - (int)VM3_SHIFT_CLOCKS;
        else if (n < 0) c += (int)VM3_SHIFT_CLOCKS * -n + (int)VM3_SHIFT_CLOCKS;
    }
    return (unsigned int)c;
}

// Compute the cycles taken by the last core->execute() for timing = vm1.
// If no template applies (e.g. a trap or an idle WAIT), advance the bus
// clock by the legacy cycle count.
unsigned int k1801vm1::timed_cycles(unsigned int legacy)
{
    const uint16_t pc = (uint16_t)core->get_pc();
    if (m_timing_vm2) return timed_cycles_vm2(legacy, pc);
    unsigned int form = Vm1BusTiming::F_COUNT;
    bool skip_opcode = false;
    // No template covers the ВМ1 console entry and return cycles.
    // Both perform a read-modify-write (RMW) at 0177716 and access
    // the saved PC and PSW at 0177674 and 0177676.
    if (!core->m_last_console) {
        switch (core->m_last_kind) {
        case pdp11core::LAST_INSN:
            if (!core->m_last_trapped) {
                form = Vm1BusTiming::form_of(core->m_last_command, core->m_last_taken);
                skip_opcode = true;
            }
            break;
        case pdp11core::LAST_INTERRUPT:
            form = core->m_last_iako ? Vm1BusTiming::F_INTERRUPT_VIRQ : Vm1BusTiming::F_INTERRUPT;
            break;
        default:
            break;
        }
    }
    if (form < Vm1BusTiming::F_COUNT) {
        AddressableDevice * d = mm->peek_read_device(pc);
        const int c = m_timing->finish(form, (d != nullptr) ? d->bus_reply : nullptr, skip_opcode);
        if (c >= 0) return (unsigned int)c;
    }
    m_timing->discard();
    m_timing->idle(legacy);
    return legacy;
}

// The chip model supplied no templates for ВМ2 console instructions.
// Use forms with matching bus traffic, based on Alex_K's CHLT and PHLT
// tests on two УК-НЦ machines. Reads and writes of КРСК and КРСП take
// as long as MOV R0,R0. RSEL is an unaddressed read that the board
// answers without a wait. MFUS and MTUS use MOV (R5)+,R0 and MOV R0,(R5)
// respectively, with the actual data cycle already recorded. START and
// STEP read one extra word from code memory, as MOV #n,R0 does.
// pdp11core times 000030 separately. See timed_cycles_vm2() for the
// HALT and FIS entry times from CHINT.

uint16_t k1801vm1::vm2_console_form(uint16_t w)
{
    if (w < 0000010 || w > 0000037) return w;
    if (w <= 0000017) return 0012700;               // START, STEP
    if (w == 0000020) return 0011000;               // RSEL
    if (w == 0000021) return 0012500;               // MFUS
    if (w == 0000030) return w;
    if (w == 0000031) return 0010015;               // MTUS
    return 0010000;                                 // RCPC, RCPS, WCPC, WCPS
}

// For timing = vm2, use ВМ2 templates, add the ASH/ASHC shift steps
// and look up the WaitSource for the next opcode fetch.
unsigned int k1801vm1::timed_cycles_vm2(unsigned int legacy, uint16_t pc)
{
    unsigned int form = Vm1BusTiming::F2_COUNT;
    unsigned int extra = 0;
    bool skip_opcode = false;
    if (!core->m_last_console) {
        switch (core->m_last_kind) {
        case pdp11core::LAST_INSN:
            // HALT enters the console without touching the stack.
            // Skip the BPT template and use VM2_HALT_ENTRY below.
            if (core->m_last_command == 0 && !m_halt_before && i_halt_mode.value != 0) {
            } else if (!core->m_last_trapped) {
                const uint16_t w = vm2_console_form(core->m_last_command);
                form = Vm1BusTiming::form2_of(w, core->m_last_taken,
                                              (w & 0177000) == 0071000 && core->m_last_div_v);
                if ((w & 0176000) == 0072000) extra = core->m_last_shift * Vm1BusTiming::VM2_SHIFT_CLOCKS;
                skip_opcode = true;
            } else if (!m_halt_before &&
                       (core->m_trap_vector == PDP11::V_BUS_ERROR || core->m_trap_vector == PDP11::V_RESERVED)) {
                // A reserved code takes as long as BPT, a bus timeout as
                // long plus the wait for RPLY (Alex_K's BR tests on both
                // processors of the УК-НЦ). What the instruction did before
                // the trap is lost in the template
                m_timing->keep_last_data(4);
                form = Vm1BusTiming::F2_TRAP;
                if (core->m_trap_vector == PDP11::V_BUS_ERROR) extra = Vm1BusTiming::VM2_BUS_TIMEOUT;
                skip_opcode = true;
            }
            break;
        case pdp11core::LAST_INTERRUPT:
            form = core->m_last_iako ? Vm1BusTiming::F2_INTERRUPT_VIRQ : Vm1BusTiming::F2_INTERRUPT;
            break;
        default:
            break;
        }
    }
    if (form < Vm1BusTiming::F2_COUNT) {
        AddressableDevice * d = mm->peek_read_device(pc);
        const int c = m_timing->finish(form, (d != nullptr) ? d->bus_reply : nullptr, skip_opcode,
                                       wait_of(d), pc, extra, core->m_last_iako_timeout);
        if (c >= 0) return (unsigned int)c;
    }
    // There is no template for console entry by HALT or software FIS
    // (FADD through FDIV via vector 010). On two УК-НЦ machines, Alex_K's
    // CHINT measured about 122 clocks for HALT + START and 143 clocks
    // for FIS + START. START alone took about 35 clocks in CHLT. The
    // batch model uses 90 and 110 clocks for entry alone. With bus_sync
    // enabled, finish_live() accounts for the individual bus cycles.
    if (core->m_last_kind == pdp11core::LAST_INSN && !m_halt_before && i_halt_mode.value != 0) {
        const uint16_t w = core->m_last_command;
        if (w == 0) legacy = VM2_HALT_ENTRY;
        else if ((w & 0177740) == 0075000) legacy = VM2_FIS_ENTRY;
    }
    m_timing->discard();
    m_timing->drop_refetch();
    m_timing->idle(legacy);
    return legacy;
}

ComputerDevice * create_k1801vm1(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new k1801vm1(im, cd, PDP11_FAMILY_1801VM1);
}

ComputerDevice * create_k1801vm2(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new k1801vm1(im, cd, PDP11_FAMILY_1801VM2);
}

ComputerDevice * create_k1801vm3(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new k1801vm1(im, cd, PDP11_FAMILY_1801VM3);
}

ComputerDevice * create_km1811vm1(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new k1801vm1(im, cd, PDP11_FAMILY_F11);
}

bool k1801vm1::set_flag(const std::string &name, bool value)
{
    // I controls PSW bit 7, the interrupt mask on the ВМ1 and ВМ2
    // and the high bit of the priority field on the ВМ3 and F-11.
    static const char * names[] = {"C", "V", "Z", "N", "T", "I"};
    static const uint16_t bits[] = {PDP11::F_C, PDP11::F_V, PDP11::F_Z, PDP11::F_N, PDP11::F_T, PDP11::F_MASK};
    pdp11context * c = core->get_context();
    for (unsigned int i = 0; i < 6; i++)
        if (name == names[i]) {
            c->PSW = value ? (uint16_t)(c->PSW | bits[i]) : (uint16_t)(c->PSW & ~bits[i]);
            return true;
        }
    return false;
}

bool k1801vm1::get_sp(unsigned int &sp)
{
    sp = core->get_context()->R[PDP11::REG_SP];
    return true;
}

bool k1801vm1::stack_address(int i, unsigned int &address)
{
    address = (core->get_context()->R[PDP11::REG_SP] + 2 * i) & 0xFFFF;
    return true;
}

bool k1801vm1::waiting()
{
    return core->get_context()->halted;
}

std::vector<unsigned int> k1801vm1::get_history()
{
    std::vector<unsigned int> r;
    const unsigned int size = pdp11core::HISTORY_SIZE;
    for (unsigned int i = size; i > 0; i--)
        r.push_back(core->m_history[(core->m_history_pos - i) & (size - 1)]);
    return r;
}
