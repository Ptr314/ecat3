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

// An address nobody answers ends the cycle with a timeout on the bus, which
// aborts the current instruction and traps through vector 4. The firmware of
// the БК relies on it to find out which ROM blocks are actually installed.
// A word at an odd address reaches the bus as it is (see
// pdp11core::read_word_checked()); the cycle is timed as the one at the even
// address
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

// Такты от начала цикла шины до строба данных (DIN, DOUT): оценка, по ней
// память узнаёт, в какой момент её спросили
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

// The PDP-11 family decodes bit fields instead of whole opcode bytes and
// therefore brings its own decoder rather than a table file; the ВМ2 and the
// ВМ3 have the EIS instructions on top
DisAsm * k1801vm1::create_disasm(MAYBE_UNUSED const std::string &data_path, emulator::Result &res)
{
    res = emulator::Result::ok();
    // The console instructions are the ВМ1's START/STEP and the whole ВМ2
    // set; the ВМ3 has none (000007-000077 are reserved there)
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

    // Адрес пуска задаёт плата, не кристалл. ВМ1 читает его сам из регистра
    // 177716 + 020 * номер процессора (cpu_number, входы nPA0/nPA1) - его
    // start_address не касается. ВМ2 берёт его из регистра SEL: параметр sel
    // - это значение регистра, вектор пуска - его старший байт, векторы
    // пультового режима - от того же байта, а безадресное чтение (000020)
    // отдаёт регистр целиком. Прежние start_address, start_vector, halt_sel
    // и una_value остались для испытательных стендов и старых снимков
    core->start_address = (uint16_t)read_confg_value(cd, "start_address", false, (unsigned int)0100000);
    core->start_from_vector = read_confg_value(cd, "start_vector", false, false);
    core->cpu_number = read_confg_value(cd, "cpu_number", false, (unsigned int)0) & 3;
    core->halt_vector = (uint16_t)read_confg_value(cd, "halt_vector", false, (unsigned int)PDP11::V_BUS_ERROR);
    // Clock periods the memory takes to answer, which sets the length of every
    // bus cycle: 2 on a 3 MHz БК0010, more where the memory is slower to reply
    core->set_reply_delay(read_confg_value(cd, "reply_delay", false, (unsigned int)2));

    // Which clock count this processor keeps. legacy: the formulas above,
    // built from reply_delay. vm1, vm2: every bus cycle placed in time from a
    // simulation of the chip (К1801ВМ1 or КМ1801ВМ2), with each memory
    // replying as its BusReply or its WaitSource says
    const std::string timing = read_confg_value(cd, "timing", false, std::string("legacy"));
    delete m_timing;
    m_timing = nullptr;
    if (timing == "vm1")
        m_timing = new Vm1BusTiming(clock);
    else if (timing == "vm2")
        m_timing = new Vm1BusTiming(clock, Vm1BusTiming::CHIP_VM2);
    else if (timing != "legacy" && timing != "vm3")
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "{CPU|" + std::string(QT_TRANSLATE_NOOP("CPU", "Unknown timing")) + "} " + name + ": " + timing);
    m_timing_vm2 = (timing == "vm2");
    m_bus_sync = read_confg_value(cd, "bus_sync", false, false);
    if (m_bus_sync && (!m_timing_vm2 || m_family != PDP11_FAMILY_1801VM2))
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "bus_sync requires 1801vm2 timing = vm2");
    if (m_bus_sync) m_live_forms.resize(LIVE_FORMS);
    m_timing_vm3 = (timing == "vm3");
    // Через сколько тактов CLC память отвечает на DIN/DOUT (timing = vm3).
    // Ответ ДОЗУ МС1201.04 даёт КР1801ВП1-119 (D14, ERPLY через D38/D40),
    // модели его нет; 4 - быстродействие МС1201.03/.04 в 800 тысяч команд
    // регистр-регистр в секунду на 5,5 МГц (MOV R,R на модели ВМ3 - 7 тактов)
    m_reply_clocks = read_confg_value(cd, "reply_clocks", false, (unsigned int)4);

    // Legacy halt_sel enables the console only when nonzero. Explicit
    // sel also enables it at zero. Neither parameter applies to the VM1.
    core->halt_sel = read_confg_value(cd, "halt_sel", false, (unsigned int)0);
    core->sel_present = false;
    // Регистр начального пуска для пультовой команды 000020. По умолчанию -
    // адрес пуска без режима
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
    // ВМ3: после пуска сразу в пульт - переключатель платы на «пульт»
    core->start_in_halt = read_confg_value(cd, "start_halt", false, false);
    // F-11: адаптер плавающей запятой
    core->has_fp = m_family == PDP11_FAMILY_F11 && read_confg_value(cd, "fp", false, false);

    // Линию режима надо выставить сразу: сообщается она только при смене, а
    // диспетчер адресов читает её с первого же обращения. Незаданный интерфейс
    // остаётся в _FFFF, и разряд режима читался бы единицей всегда
    set_halt_mode(core->get_context()->halt_mode);

    return emulator::Result::ok();
}

void k1801vm1::reset(bool cold)
{
    m_reset_fall = 0;
    i_init.change(0); // INIT is inactive before the first RESET pulse.
    CPU::reset(cold);
    // Сам режим выставит ядро в core->reset(), на первом же execute(): пуск
    // по вектору - это вход в пультовый режим, и линия поднимется оттуда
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

    //Latched requests: a snapshot taken between two instructions with one
    //pending has to bring it back, or the machine simply loses the interrupt
    pdp11core::saved_latches s;
    core->get_latches(s);
    w.b("step_pending", s.step_pending);
    w.b("virq", s.is_virq);
    w.u("virq_vector", s.virq_vector);
    w.b("irq2", s.is_irq2);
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

    //Where the chain of bus cycles stands against the 037 cycle: without it a
    //restored БК0011М would run with another phase of the windows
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
                if (m_opcode.valid && m_opcode.hold_cpc) w.b("fetch_hold_cpc", true);
                w.u("fetch_address", m_opcode.address);
                w.u("fetch_word", m_opcode.word);
                if (m_opcode.valid && m_opcode.buffered) w.u("fetch_buffered", m_opcode.buffered, 17);
                if (m_opcode.valid && m_opcode.init_delay) w.u("fetch_init_delay", m_opcode.init_delay);
                if (m_reset_fall) w.n64("reset_fall", m_reset_fall);
            }
        }
    }

    //The ring of executed addresses is what LOG cpu.history prints: a
    //diagnostic, not machine state, and 256 lines of it in every snapshot
    //would be pure noise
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
        //A WAIT first after the load polls from the instruction before it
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
                r.u("fetch_address", m_opcode.address);
                r.u("fetch_word", m_opcode.word);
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
    if (field == "psw")             { out.values.push_back(core->get_context()->PSW | ((m_family == PDP11_FAMILY_1801VM2 && core->get_context()->halt_mode) ? 0400 : 0)); return true; }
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
        // Накопители, затем FPS, FEC и FEA, как в снимке
        const unsigned int status = pdp11core::FP_STATE_WORDS - 3;
        if (field == "ac")
            for (unsigned int i = 0; i < status; i++) out.values.push_back(f[i]);
        else
            out.values.push_back(f[status + ((field == "fps") ? 0 : (field == "fec") ? 1 : 2)]);
        return true;
    }
    if (field == "history" || field == "halt_history") {
        // Без диапазона - всё кольцо; history(n) - последние n команд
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

// У ВМ3 отладчик видит память так же, как процессор: через диспетчер, в
// пульте - теневую. Адрес физический, если он уже шире 16 разрядов
unsigned int k1801vm1::peek_mem(unsigned int address)
{
    if (core->is_vm3() && address <= 0xFFFF)
        return mm->get_direct(core->vm3_peek_address((uint16_t)address)) & 0xFF;
    return CPU::peek_mem(address);
}

bool k1801vm1::poke_mem(unsigned int address, unsigned int value)
{
    if (core->is_vm3() && address <= 0xFFFF)
        return mm->poke(core->vm3_peek_address((uint16_t)address), value);
    return CPU::poke_mem(address, value);
}

bool k1801vm1::mem_writable(unsigned int address)
{
    if (core->is_vm3() && address <= 0xFFFF)
        return mm->writable(core->vm3_peek_address((uint16_t)address));
    return CPU::mem_writable(address);
}

unsigned int k1801vm1::get_command()
{
    //Asked by the debugger and by LOG cpu.command, not by the processor. A
    //bus cycle here would leave a timeout for the next instruction to trap on
    //and a record in the timing chain that no instruction made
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
        c->PSW = (uint16_t)value;
    else if (name.size() == 2 && name[0] == 'R' && name[1] >= '0' && name[1] <= '5')
        c->R[name[1] - '0'] = (uint16_t)value;
    else if (core->is_vm3())
        set_mmu_register(name, value);
}

//----------------------- memory management in the debugger -----------------//

//The ВМ3 and the F-11 show their memory management after PSW in the debugger's
//list. LOG cpu.registers keeps get_registers() as it was: the tests log it, and
//scripts read the same state from the fields sps, mmu, par and pdr

//The register names in the order of the list, "" where a gap separates groups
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

//The word of get_vm3() a register of the list is kept in, -1 for none. The
//stack pointer of the current mode is R6 and not that word: is_current tells
int k1801vm1::mmu_word(const std::string &name, bool &is_current) const
{
    is_current = false;
    if (name == "KSP" || name == "USP") {
        //Two pointers, chosen by bit 15 of the mode (vm3_sp_index())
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

//A write from the debugger takes the whole word, as a snapshot restores it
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
    for (const std::string &n : mmu_register_names())
        if (!n.empty()) names.push_back(n);
    return names;
}

std::vector<CpuRegister> k1801vm1::get_register_values()
{
    std::vector<CpuRegister> r = CPU::get_register_values();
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
        if (!m_bus_sync) core->set_irq2(active);
        break;
    case CALLBACK_IRQ3:
        core->set_irq3(active);
        break;
    case CALLBACK_HALT:
        core->set_halt(active);
        break;
    case CALLBACK_DCLO:
        // Held down while the line is active; released, the processor starts
        // over from its start address. The line idles inactive, so a machine
        // that leaves ~dclo unconnected runs exactly as before. Released while
        // ~aclo is still active, it is the power-up sequence (the ДВК panel
        // drops АИП 10 ms before АСП): the processor starts once ~aclo goes
        // too, and that release is the start, not a power-fail interrupt
        m_dclo_active = active;
        if (active) {
            m_held_in_reset = true;
        } else if (m_held_in_reset && !m_aclo_active) {
            m_held_in_reset = false;
            reset_mode = true;
        }
        break;
    case CALLBACK_ACLO:
        // Прерывание по аварии сети (вектор 024) даёт появление линии - срез
        // nACLO, раннее оповещение о пропадании питания (описание ВМ1,
        // детектор aclo_fall модели ВМ2; так же и в UKNCBTL). Снятие линии -
        // это пуск: после сброса по DCLO процессор ждёт его, чтобы начать
        // работу, а у работающего оно ничего не делает (у ВМ1 вход ACIN
        // нужен только для начального пуска). Пока процессор держат сбросом,
        // запрос не встаёт. Не подключённая линия стоит снятой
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
    // Power-fail asserted: this processor runs nothing, but the machine around
    // it does, so it spends idle bus cycles rather than no time at all - the
    // same thing a WAIT instruction does (pdp11core::C_IDLE). Returning 0 here
    // is what a processor stopped by the debugger does, and that is a different
    // situation on purpose: there emulated time is meant to freeze. On a УК-НЦ
    // the central processor is held like this from power-on until the
    // peripheral one releases it, and the machine has to keep running meanwhile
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

    //Cycles a DMA controller has taken off the bus, see CPU::hold()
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
    if (m_bus_sync) {
        // Start each instruction with an empty bus plan and stream.
        // A constant template avoids building a temporary on every step.
        static const Live empty{};
        live = empty;
        live.origin = m_timing->m_now;
        if (m_timing->m_flags2 & Vm1BusTiming::F2_REFETCH) live_refetch();
    }
    unsigned int cycles = core->execute();
    if (vm1_timed) {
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
        // PC1 advances on the opcode fetch. The console freezes these
        // copies on HALT entry, before fetching the monitor's first word.
        auto *ctx = core->get_context();
        if (!ctx->halt_mode) {
            ctx->console_pc = (uint16_t)(core->get_pc() + (m_opcode.valid && !m_opcode.timeout && !m_opcode.hold_cpc ? 2 : 0));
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

// timing = vm3: команда, для формы которой стенд снял время, идёт его;
// прерывание, ловушка и неснятая форма - по старым формулам
unsigned int k1801vm1::vm3_cycles(unsigned int legacy)
{
    if (core->m_last_kind != pdp11core::LAST_INSN || core->m_last_trapped) return legacy;
    const unsigned int f = Vm1BusTiming::form2_of(core->m_last_command, core->m_last_taken, core->m_last_div_v);
    if (f >= Vm1BusTiming::F2_COUNT || VM3_FORM_CLOCKS[f] == 0) return legacy;
    // Время снято при ответе через VM3_REF_REPLY тактов; от задержки оно не
    // линейно (при малой шина прячется за микропрограммой), поэтому другая
    // задержка - поправкой по наклону, снятому между REF и REF + 2
    int c = VM3_FORM_CLOCKS[f]
        + ((int)VM3_FORM_SLOPE2[f] * ((int)m_reply_clocks - (int)VM3_REF_REPLY)) / 2;
    if (c < 1) c = 1;
    const uint16_t w = core->m_last_command;
    // ASH и ASHC: влево на n - 3n - 3 такта сверх формы, вправо на n - 3n + 3
    // (стенд: сдвиги 0, 5, 10 влево и 5 вправо)
    if ((w & 0177000) == 0072000 || (w & 0177000) == 0073000) {
        const int n = core->m_last_shift_n;
        if (n > 0) c += (int)VM3_SHIFT_CLOCKS * n - (int)VM3_SHIFT_CLOCKS;
        else if (n < 0) c += (int)VM3_SHIFT_CLOCKS * -n + (int)VM3_SHIFT_CLOCKS;
    }
    return (unsigned int)c;
}

// The clocks the last core->execute() took under timing = vm1. Anything the
// table has no template for - an instruction that ended in a trap, WAIT idling -
// keeps the count of the old formulas and only moves the chain along
unsigned int k1801vm1::timed_cycles(unsigned int legacy)
{
    const uint16_t pc = (uint16_t)core->get_pc();
    if (m_timing_vm2) return timed_cycles_vm2(legacy, pc);
    unsigned int form = Vm1BusTiming::F_COUNT;
    bool skip_opcode = false;
    // Вход в пультовое исключение и возврат из него - свои циклы шины (RMW
    // 0177716, 0177674/0177676), которых нет ни в одном шаблоне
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

// Пультовые команды ВМ2 (их шаблонов модель не снимала) - формы с тем же
// ходом шины. Числа - тест HALT Alex_K (CHLT, PHLT) на двух машинах: чтение
// и запись КРСК/КРСП стоят как MOV R0,R0, RSEL - как чтение без ожидания
// (безадресное, отвечает плата), MFUS и MTUS - как MOV (R5)+,R0 и MOV
// R0,(R5) (их цикл памяти записан), START и STEP - как MOV #n,R0: лишнее
// чтение из памяти кода. 000030 идёт своим счётом (pdp11core)
// ВМ2: такты входа в пульт командой HALT и командой FIS (тест CHINT)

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

// The same under timing = vm2: the forms of the ВМ2, the steps of an ASH or
// ASHC shift on top of its template, and the memory of the next opcode with
// its WaitSource
unsigned int k1801vm1::timed_cycles_vm2(unsigned int legacy, uint16_t pc)
{
    unsigned int form = Vm1BusTiming::F2_COUNT;
    unsigned int extra = 0;
    bool skip_opcode = false;
    if (!core->m_last_console) {
        switch (core->m_last_kind) {
        case pdp11core::LAST_INSN:
            // HALT, уводящий в пульт, стека не трогает: не шаблон BPT, а
            // VM2_HALT_ENTRY ниже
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
    // Вход в пульт командой HALT и командой FIS (FADD..FDIV через вектор
    // 010) шаблона не имеет: тест HALT Alex_K (CHINT) на обеих машинах даёт
    // с последующим START 122 и 143 такта, START - 35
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
    //I is the priority of the processor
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
