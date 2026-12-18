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
// These formulas serve timing = legacy only (the УК-НЦ, the ДВК-1/2/3, the
// КМД board's processor). The БК machines use
// timing = vm1 (vm1_timing.h): measured on real БК0010s, a register to
// register operation takes 12 periods in RAM (the ВП1-037 window) and 8 from
// ROM.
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
    // ВМ2 держит INIT долго: на модели кристалла (cpu11, tools/vm2-timing)
    // RESET идёт 1042 такта CLC от своей выборки до следующей, на УК-НЦ - около
    // 1060 (тест IRQ Patron: 153 RESET за 20 мс при 8 МГц), у UKNCBTL 1073.
    // Без выборки команды (12 тактов при reply_delay 5)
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
        // Пуск по вектору у ВМ2: вектор начального пуска читается, как вектор
        // пультового прерывания, при поднятом SEL - режим выставляется ДО
        // чтения и сообщается наружу сразу: у машины, где от него зависит
        // карта памяти, монитор по этому адресу виден только в пульте (ДВК-3).
        // Дальше режим задаёт разряд 8 взятого PSW (0 - USER, 1 - HALT):
        // монитор ДВК-3 кладёт туда 740 и работает в пульте, прошивка КЦГД -
        // 340 и работает обычной программой
        if (has_console) {
            context.halt_mode = true;
            on_halt_mode(true);
        }
        context.R[PDP11::REG_PC] = read_word(start_address);
        if (has_console) load_psw_word(read_word(start_address + 2));
        else context.PSW = read_word(start_address + 2);
    } else if (vm1_console) {
        // Начальный пуск ВМ1 (микрокод 01-22 описания кристалла): чтение
        // регистра 177716 + 020 * номер процессора, PC - его старший байт,
        // PSW = 340. Регистр - на плате: у БК в нём 100000 или 140000, у СМК
        // и А16М старший байт даёт их ПЗУ, у ДВК-1/2 - перемычки (160000), у
        // платы КМД - 010000
        m_abort = false;
        const uint16_t sel1 = read_word((uint16_t)(0177716 + 020 * (cpu_number & 3)));
        m_abort = false;
        context.R[PDP11::REG_PC] = (uint16_t)(sel1 & 0177400);
        context.PSW = 0340;
    } else {
        // Испытательные стенды ВМ2 без вектора пуска: прямо со start_address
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

// RTI и RTT ВМ2: слово из стека задаёт режим, только когда возврат идёт в
// 160000-177777, иначе берётся младший байт и режим остаётся прежним. В
// модели кристалла такая проверка есть - признак dc_b7 (ax[15:13] == 111)
// уходит в микропрограмму условием br[7]; так же решает и UKNCBTL. Оба
// заводских случая это подтверждают: дисковый Бейсик УК-НЦ возвращается
// RTI из обычного режима в пультовый (PSW 000401, PC 166556), а ОС с диска
// ФОДОС при загрузке на ДВК-3 делает RTI со словом 052404 в стеке на
// 155654 и в пульт уходить не должна (там 140000-157777 - ПЗУ монитора)
void pdp11core::load_psw_return(uint16_t value)
{
    if (vm2_sel() && context.R[PDP11::REG_PC] < 0160000) context.PSW = (uint16_t)(value & 0377);
    else load_psw_word(value);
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

// Unlike the big PDP-11s, the 1801 series does not trap on an odd word
// address: the memory ignores the low address bit and the whole word at the
// even address is transferred. The ROMs rely on it, e.g. the БК0011М БЕЙСИК
// tests a byte variable with a word TST of its odd address, so a trap here
// makes every FOR loop end with "СТОП". The address goes to the bus as it
// is, though: a byte-wide device decoding A0 answers with its odd register
// (MemoryMapper::read_word_odd()), so read_word() gets it whole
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

uint16_t pdp11core::fetch()
{
    const bool was = m_abort;
    uint16_t value = read_stream(context.R[PDP11::REG_PC]);
    // ВМ3 при аварии на выборке оставляет PC на том слове, которое не
    // прочиталось: ловушка кладёт в стек его адрес
    if (!(vm3 && m_abort && !was)) context.R[PDP11::REG_PC] += 2;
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
        context.R[reg] += (reg == PDP11::REG_PC)? 2 : step;
        if (vm3 && reg != PDP11::REG_PC && m_inc_count < 4) {
            m_inc_reg[m_inc_count] = (uint8_t)reg;
            m_inc_step[m_inc_count++] = (uint8_t)step;
        }
        break;
    case 3:                                     // @(Rn)+ and @#absolute
        op.addr = (reg == PDP11::REG_PC) ? read_stream(context.R[reg]) : read_word_checked(context.R[reg]);
        context.R[reg] += 2;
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
        if (is_byte)
            context.R[op.reg] = (uint16_t)((context.R[op.reg] & 0xFF00) | (value & 0x00FF));
        else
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

void pdp11core::do_trap(uint16_t vector)
{
    if (vm3) { vm3_trap(vector); return; }
    // У ВМ1 тайм-аут при входе в исключение - новое исключение, а не останов.
    // Зависание шины и резервная команда - те исключения, повторный тайм-аут
    // в которых кристалл считает двойной ошибкой
    if (vm1_console) {
        vm1_trap(vector, (vector == PDP11::V_BUS_ERROR || vector == PDP11::V_RESERVED) ? 1 : 0);
        return;
    }

    // ВМ2: зависание магистрали в пультовом режиме - переход по вектору пульта
    // SEL+004 («по зависанию в HALT», так он подписан в исходнике прошивки
    // КЦГД), без сохранения: пультовая программа работает со стеком прерванной
    // программы, которого в пультовом пространстве может не быть (эмулятор FIS
    // монитора ДВК-3 читает операнды по MFPM, и тест 791403 даёт ему адрес
    // без памяти - запись в стек остановила бы процессор)
    if (vm2_sel() && context.halt_mode && vector == PDP11::V_BUS_ERROR) {
        note_trap(vector, context.R[PDP11::REG_PC]);
        enter_halt_mode(004, false);
        return;
    }

    uint16_t old_psw = psw_word();
    uint16_t old_pc  = context.R[PDP11::REG_PC];

    note_trap(vector, old_pc);

    m_abort = false;
    push(old_psw);
    push(old_pc);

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
    load_psw_word(psw);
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
    } else {
        do_trap(PDP11::V_BUS_ERROR);
    }
}

void pdp11core::enter_halt_mode(uint16_t vector, bool report)
{
    if (vm3) { (void)vector; vm3_enter_halt(report); return; }
    // Пультовый запрос (СТОП у БК, HALT) - до входа, с адресом прерванной
    // программы: на БК он кончится ловушкой через 004, и отладчик ловит обе
    if (report) report_halt();
    if (!context.halt_mode) snapshot_history();
    if (vm1_console) {
        // Команда HALT, запрос по nIRQ1 (клавиша СТОП у БК), START/STEP вне
        // пульта: у всех вектор 0160002, а ловушка через 004 получается сама
        (void)vector;
        m_step_pending = false;
        vm1_console_entry(0160002, 0);
        return;
    }

    const bool was = context.halt_mode;
    const uint16_t old_psw = psw_word();
    context.halt_mode = true;
    m_step_pending = false;

    if (vm2_sel()) {
        // Пультовый режим настоящего 1801: состояние прерванной программы
        // уходит не на стек, а в теневую пару КРСК/КРСП - пультовый монитор
        // достаёт его оттуда командами MFPC и MFPS. Вектор берётся от вывода
        // SEL, у УК-НЦ это 0160000
        if (!was || !(context.PSW & 0200)) {
            context.console_pc = context.R[PDP11::REG_PC];
            context.console_psw = old_psw;
        }

        // Режим сообщается наружу ДО чтения вектора. У машины, где от режима
        // зависит карта памяти, сам вектор лежит в ОЗУ, которое появляется
        // только в пультовом режиме: сообщив о смене после чтения, процессор
        // читал бы вектор по карте обычного режима и получал таймаут шины
        if (!was) on_halt_mode(true);

        // Вектор - в пультовом пространстве, от старшего байта SEL. Слово
        // состояния из вектора задаёт и режим: разряд 8
        const uint16_t base = (uint16_t)(sel_base() | vector);
        m_abort = false;
        const uint16_t pc = read_word(base);
        const uint16_t psw = read_word(base + 2);

        // Вход в пульт выводит процессор из WAIT, как и любая ловушка: иначе
        // СТОП во время ожидания оставил бы его стоять, а пультовый монитор
        // прерываний не принимает, и будить процессор стало бы некому
        context.halted = false;
        if (m_abort) {
            if (vector == 0174) context.stop = true;
            else vm2_bus_error();
        } else {
            context.R[PDP11::REG_PC] = pc;
            load_psw_word(psw);
        }

        // Выборка вектора - действие аппаратуры, а не команды: незакрытый
        // признак аварии шины от неё свалил бы в ловушку следующую команду
        m_abort = false;
    } else {
        // VM2 without SEL enters the console via an ordinary trap through
        // halt_vector
        do_trap(halt_vector);
        if (!was) on_halt_mode(true);
    }
}

//----------------------- Пультовый режим ВМ1 -------------------------------//

// Ловушка ВМ1 через вектор пользовательского режима: PSW и PC в стек, новые
// из вектора. depth - сколько исключений по зависанию сейчас обрабатывается:
// тайм-аут внутри такого исключения - уже двойная ошибка
void pdp11core::vm1_trap(uint16_t vector, int depth)
{
    const uint16_t old_psw = context.PSW;
    const uint16_t old_pc  = context.R[PDP11::REG_PC];

    note_trap(vector, old_pc);

    m_abort = false;
    push(old_psw);
    if (!m_abort) push(old_pc);
    if (!m_abort) context.R[PDP11::REG_PC] = read_word_checked(vector);
    // Разряды 10 и 11 ставит только вектор пультового исключения
    if (!m_abort) context.PSW = (uint16_t)(read_word_checked(vector + 2) & ~06000);
    context.halted = false;

    if (m_abort) {
        m_abort = false;
        vm1_timeout(depth);
    }
}

// Исключение по зависанию шины. Обычно это ловушка через 004, но при
// взведенных разрядах 10 или 11 PSW (внутри пультового обработчика) - снова
// пультовое исключение 0160002, а тайм-аут при обработке зависания - двойная
// ошибка, 0160006. Кристалл на третьем круге так и крутится вечно; эмулятор,
// как и прежде при сбое записи в стек, останавливает процессор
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

// Вход в пультовое исключение, микрокод из описания кристалла: RMW 0177716 с
// установкой разряда 3, PSW в 0177676, PC в 0177674, затем PC и PSW из
// вектора. Стек пользовательского режима не трогается. Адреса не зависят от
// номера процессора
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

// RTI и RTT у ВМ1: разряды 10 и 11 PSW сброшены, и пультового обработчика
// больше нет. Разряд 3 в 0177716 при этом остается взведенным - его снимают
// только START и STEP, - но флаг режима эмулятора его и не отражает
void pdp11core::vm1_leave_console_psw()
{
    context.PSW &= ~06000;
    if (context.halt_mode) {
        context.halt_mode = false;
        on_halt_mode(false);
    }
}

// START и STEP: PC из 0177674, PSW из 0177676, затем RMW 0177716 со сбросом
// разряда 3. STEP, как RTT, откладывает ловушку трассировки на команду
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
    // STEP, как RTT, кончается выборкой следующей команды без опроса
    // прерываний (микрокод 7A-6A): ловушка трассировки придёт после неё
    if (step) m_no_poll = true;
    if (context.halt_mode) {
        context.halt_mode = false;
        on_halt_mode(false);
    }
}

bool pdp11core::check_interrupts(unsigned int & cycles)
{
    if (vm3) return vm3_interrupts(cycles);

    // У ВМ2 запрос берётся, только если он был и на прошлом опросе: тот,
    // что встал за время последней команды, ждёт ещё одну (m_irq_seen).
    // Опрос запоминается до аварии сети и пульта: вход по ним - тоже опрос,
    // и запрос, видный на нём, на следующем уже не новый
    const uint8_t now = (uint8_t)((is_irq2 ? 1 : 0) | (is_irq3 ? 2 : 0) | (is_virq ? 4 : 0));
    const uint8_t ready = m_bus_poll ? (m_bus_poll & 7) :
                          has_console ? (now & m_irq_seen) : now;
    const bool halt_ready = m_bus_poll ? (m_bus_poll & 8) != 0 : halt_pin;
    m_irq_seen = now;

    // Разряд 10 PSW, который ставит вектор пультового исключения ВМ1,
    // запрещает все прерывания, кроме исключений самого процессора
    const bool vm1_masked = vm1_console && (context.PSW & 02000) != 0;

    // Авария сети старше пульта и всех устройств. У ВМ1 её запрещает только
    // разряд 10 PSW (описание кристалла), у ВМ2 - пультовый режим с
    // приоритетом 7 (qri[1] модели: psw[7] & psw[8])
    const bool aclo_masked = vm1_console ? vm1_masked
        : ((context.PSW & 0200) != 0 && (has_console ? context.halt_mode : (context.PSW & 0400) != 0));
    if (is_aclo && !aclo_masked) {
        is_aclo = false;
        do_trap(PDP11::V_POWER_FAIL);
        cycles += C_TRAP;
        return true;
    }

    // Внешний запрос пульта. На УК-НЦ его даёт периферийный процессор
    // разрядом 4 своего регистра 177716.
    //
    // У процессора с пультом (ВМ2, halt_sel) это уровень, как и в UKNCBTL: он
    // смотрит на линию перед каждой командой вне пультового режима. В самом
    // пультовом режиме запрос не обслуживается - там уже работает монитор, и
    // повторный вход затёр бы теневую пару КРСК/КРСП тем, что монитор
    // наработал сам (у УК-НЦ монитор ЦП, входя, посылает ПП Esc ГРАФ-], по
    // которой тот и ставит HALT). Но линия, которая всё ещё прижата, когда
    // монитор выходит командой RUN, вводит процессор в пульт снова.
    //
    // У ВМ1 вход nIRQ1 чувствителен к уровню (описание кристалла): пока
    // линия прижата и разряды 10 и 11 PSW сняты, запрос встаёт снова. Флаг
    // запроса блок прерываний защёлкивает, когда видит линию, и снимает,
    // когда запрос обработан: короткий импульс (клавиша СТОП БК - около
    // 6 мкс, короче иной команды) не теряется.
    //
    // Вектор у ВМ2 тот же, что у команды HALT, - 0170, как и в UKNCBTL.
    // Вектор 004 пультового режима - «зависание» магистрали: монитор УК-НЦ
    // входит по нему, не сохраняя регистров, и по СТОП печатал «ЗАВИСАНИЕ» с
    // адресом 000000 вместо адреса прерванной программы
    const bool console = vm2_sel();
    if (vm1_console) {
        // У ВМ1 запрос пульта запрещают разряды 10 и 11 PSW - пока работает
        // пультовый обработчик. Запрос при этом не теряется: линия ждет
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

    // Принятый запрос снимает свой разряд и в m_irq_seen: новый фронт той же
    // линии (каналы УК-НЦ поднимают его сразу после подтверждения) - новый
    // запрос, и ждёт так же
    if ((context.PSW & PDP11::F_MASK) == 0 && !vm1_masked) {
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
                push(psw_word());
                push(context.R[PDP11::REG_PC]);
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
    // F-11 берёт регистр-источник после разбора приёмника: MOV R0,(R0)+ пишет
    // уже увеличенный R0, MOV PC,X(R0) - PC+4 (ТО1, приложение 3, пункты 1, 2)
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

bool pdp11core::execute_misc(uint16_t command, unsigned int & cycles, bool trace)
{
    // Branches
    if ((command & 0177400) >= 0000400 && (command & 0177400) <= 0003400) {
        bool n = get_flag(PDP11::F_N), z = get_flag(PDP11::F_Z);
        bool v = get_flag(PDP11::F_V);
        bool cond = false;
        switch (command & 0177400) {
        case 0000400: cond = true; break;                       // BR
        case 0001000: cond = !z; break;                         // BNE
        case 0001400: cond = z; break;                          // BEQ
        case 0002000: cond = (n == v); break;                   // BGE
        case 0002400: cond = (n != v); break;                   // BLT
        case 0003000: cond = !z && (n == v); break;             // BGT
        default:      cond = z || (n != v); break;              // BLE
        }
        do_branch(command, cond, cycles);
        return true;
    }

    if ((command & 0177400) >= 0100000 && (command & 0177400) <= 0103400) {
        bool n = get_flag(PDP11::F_N), z = get_flag(PDP11::F_Z);
        bool v = get_flag(PDP11::F_V), c = get_flag(PDP11::F_C);
        bool cond = false;
        switch (command & 0177400) {
        case 0100000: cond = !n; break;                         // BPL
        case 0100400: cond = n; break;                          // BMI
        case 0101000: cond = !c && !z; break;                   // BHI
        case 0101400: cond = c || z; break;                     // BLOS
        case 0102000: cond = !v; break;                         // BVC
        case 0102400: cond = v; break;                          // BVS
        case 0103000: cond = !c; break;                         // BCC / BHIS
        default:      cond = c; break;                          // BCS / BLO
        }
        do_branch(command, cond, cycles);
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
        if ((command & 020) != 0) context.PSW |= flags;
        else context.PSW &= ~flags;
        return true;
    }

    // No operand instructions
    switch (command) {
    case 0000000:                                       // HALT
        cycles += C_HALT;
        // Вектор «по команде HALT»: у УК-НЦ 160170, то есть смещение 0170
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
        // Разряды 10 и 11 ВМ1 RTI и RTT сбрасывают, что бы ни лежало в стеке,
        // и пультовый обработчик, вышедший так, а не по START, из пульта ушел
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
        else if (!has_console) m_no_trace = true;
        return true;
    }
    default:
        break;
    }

    // Пультовые команды. В обычном режиме их нет ни у одного кристалла серии,
    // а в пультовом ВМ2 выполняет ими всю работу монитора: правит теневую пару
    // КРСК/КРСП, читает и пишет память прерванной программы и запускает её.
    // Коды взяты из ПЗУ УК-НЦ, где монитор объявляет их мнемоники:
    //   $RUN$ 12  $STEP$ 16  $MFPM$ 21  $MFPC$ 22  $MFPS$ 24
    //   $MTPM$ 31  $MTPC$ 32  $MTPS$ 34
    if (has_console && context.halt_mode) {
        // У ВМ2 КРСК и КРСП - не отдельная пара: кристалл пишет их вместе с
        // PC и словом состояния всякий раз, кроме случая, когда в слове
        // стоят оба разряда, 7 и 8 (модель cpu11, vm2_wb.v: pc_wr и
        // cpsw_stb). Вход в пульт по вектору со словом 0600 или 0740 их
        // замораживает - так они и хранят прерванную программу. А в пульте с
        // приоритетом 0 они повторяют PC и PSW: RCPC читает адрес следующей
        // команды, START и STEP никуда не переходят, WCPC и WCPS ничего не
        // оставляют. На этом стоит тест HALT Alex_K (CHLT, PHLT): копии
        // START подряд в пульте со словом 0400
        if (vm2_sel() && (context.PSW & 0200) == 0) {
            context.console_pc = context.R[PDP11::REG_PC];
            context.console_psw = (uint16_t)(context.PSW | 0400);
        }
        switch (command) {
        case 0000010:                                   // RUN (дешифратор: 10-13)
        case 0000011:
        case 0000012:
        case 0000013:
        case 0000014:                                   // STEP (14-17)
        case 0000015:
        case 0000016:
        case 0000017:
            // Запуск прерванной программы: режим снимается, PC и слово
            // состояния берутся из теневой пары. STEP отличается от RUN, как
            // RTT от RTI: первая команда выбирается без опроса прерываний, так
            // что запрос пульта, который ещё держат, не уводит обратно до неё.
            // В пульт после неё STEP сам не возвращает - так у ВМ1 по описанию,
            // и на этом стоят загрузчики KCGD81/KCGD82: их код в пульте
            // ставит КРСК на расшифровщик и уходит в него STEP'ом. Раньше
            // здесь был возврат в пульт после одной команды (догадка при
            // добавлении УК-НЦ), и он не давал выполниться даже ей
            cycles += C_HALT;
            context.R[PDP11::REG_PC] = context.console_pc;
            m_step_pending = false;
            if ((command & 014) == 014) m_no_poll = true;
            // Режим - разряд 8 КРСП (у прерванной программы он ноль)
            if (vm2_sel()) load_psw_word((uint16_t)context.console_psw);
            else {
                context.PSW = context.console_psw;
                context.halt_mode = false;
                on_halt_mode(false);
            }
            return true;
        case 0000021: {                                 // MFPM: (R5)+ -> R0
            cycles += C_DATI + C_ALU;
            // ПЗУ УК-НЦ объявляет обе команды как «(R5)+ --> R0 (режим USER)»:
            // обращение идёт в адресное пространство ПРЕРВАННОЙ программы, а
            // не пультового режима. Для машины, у которой карта зависит от
            // режима, это важно: пультовый монитор ЦП через MFPM/MTPM
            // разговаривает с каналами по 177560-177566, а в пультовом режиме
            // там ОЗУ. Наружу режим на время обращения снимается - то же, что
            // делает сам процессор своим выводом
            on_halt_mode(false);
            const uint16_t value = read_word_checked(context.R[5]);
            if (!m_abort) context.R[0] = value;
            on_halt_mode(true);
            context.R[5] += 2;
            return true;
        }
        case 0000030: {
            // Нормализация (в мониторе УК-НЦ не объявлена, у cpu11 -
            // «unknown»). По модели кристалла: R0 - счётчик с нуля; пока
            // разряд 7 младшего байта R2 ноль и счётчик меньше 0200, младший
            // байт R2 и R3 сдвигаются влево с C в разряд 0, R1 - с нулём.
            // После хотя бы одного шага R2 - этот байт с расширением знака.
            // Признаки: Z - сдвигов не было, N, V, C сброшены. Шаг стоит 24
            // такта (тест C030 Alex_K на машине и модель); постоянная
            // часть подобрана по C030 и P030 там же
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
        case 0000020:                                   // R0 <- регистр начального пуска
            // Безадресное чтение: ответ - регистр платы, не память
            cycles += C_DATI;
            context.R[0] = (uint16_t)una_value;
            return true;
        case 0000022:                                   // MFPC: КРСК -> R0
        case 0000023:                                   // (дешифратор: 22-23)
            cycles += C_ALU;
            context.R[0] = context.console_pc;
            return true;
        case 0000024:                                   // MFPS: КРСП -> R0
        case 0000025:                                   // (дешифратор: 24-27)
        case 0000026:
        case 0000027:
            cycles += C_ALU;
            context.R[0] = context.console_psw;
            return true;
        case 0000032:                                   // MTPC: R0 -> КРСК
        case 0000033:                                   // (дешифратор: 32-33)
            cycles += C_ALU;
            context.console_pc = context.R[0];
            return true;
        case 0000034:                                   // MTPS: R0 -> КРСП
        case 0000035:                                   // (дешифратор: 34-37)
        case 0000036:
        case 0000037:
            cycles += C_ALU;
            context.console_psw = context.R[0];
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
        // У ВМ1 это возврат из пультового исключения, аналог RTI и RTT: PC и
        // PSW из 0177674/0177676 и сброс разряда 3 в 0177716. Где этих ячеек
        // нет (на простой БК), тайм-аут дает ту же ловушку через 004
        if (vm1_console) {
            vm1_console_return(command >= 0000014);
            return true;
        }
        // ВМ2: пультовые команды вне пультового режима - резервный код,
        // ловушка через 010 (bkbtl-doc «1801vm1 vs 1801vm2»)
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

    // У ВМ2 слово состояния - младший байт: признаки, T, приоритет. Разряд 8 -
    // флаг пультового режима, он у нас отдельный (context.halt_mode), а
    // старших разрядов у кристалла нет. Слово, загруженное целиком (RTI, вектор,
    // КРСП при RUN), иначе несло их дальше - в стек ловушки и в КРСП при входе
    // в пульт: тест FIS 791403 (диск ФОДОС) получал на стеке 004012 вместо 012
    if (has_console) context.PSW &= 0377;

    // После RTT и STEP (m_no_poll) опрос прерываний перед следующей командой
    // пропускается; m_step_pending приходит только из старых снимков
    const bool no_poll = m_no_poll;
    m_no_poll = false;

    // F-11: WAIT под T-разрядом ловушки не даёт, а процессор встаёт так, что вывести его
    // может только короткий импульс АИП (Система команд, 6.5; приложение 3, пункт 8)
    if (f11 && context.halted && !is_aclo && get_flag(PDP11::F_T)) return C_IDLE;

    if (!m_step_pending && !no_poll && check_interrupts(cycles)) { m_last_kind = LAST_INTERRUPT; return cycles; }

    if (context.halted) return C_IDLE;          // WAIT, idling until an interrupt

    m_last_kind = LAST_INSN;

    bool trace = get_flag(PDP11::F_T) && !m_no_trace;
    const unsigned int traps_before = m_trap_count;
    const uint16_t psw_before = context.PSW;
    m_no_trace = false;

    m_abort = false;
    if (vm3) {
        // SR2 - адрес команды, пока авария его не заморозила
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
    // SR2 - адрес последней удачно выбранной команды, пока авария его не
    // заморозила (тест 35 FKTHB0)
    if (vm3 && !m_abort && (m_sr0 & 0160000) == 0) m_sr2 = fetch_pc;
    m_last_command = command;

    // FADD/FSUB/FMUL/FDIV у ВМ2 не аппаратные: команда уводит процессор в
    // пультовый режим по вектору 010, и арифметику делает пультовая программа
    // (у УК-НЦ её кладёт в ОЗУ ЦП периферийный процессор). Разряд 7 вывода SEL
    // говорит, что такой программы нет - тогда это резервная команда. Без
    // этого дисковый Бейсик УК-НЦ отвечает «Ошибка» на любое действие
    if (vm2_sel() && (command & 0177740) == 0075000 && !m_abort) {
        cycles += C_TRAP;
        if (halt_sel & 0200) {
            // Резервный код, как любой другой: шаблон ловушки (timing = vm2)
            do_trap(PDP11::V_RESERVED);
            m_last_trapped = true;
        } else {
            // Арифметика, а не пультовый запрос: catch(halt) на ней не встает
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
    // ВМ2 и ВМ3, как PDP-11: разряд T, поставленный командой RTI, даёт
    // ловушку сразу после неё; RTT откладывает её на команду. Для ВМ2 это
    // проверяет заводской тест КЦГД (KC.SAV, ошибка 15), для ВМ3 - FKABD0
    // ВМ1 так же: RTI кончается опросом прерываний (микрокод 2F-11), а RTT
    // и STEP - без него
    if ((vm3 || has_console || vm1_console) && command == 0000002 && get_flag(PDP11::F_T) && !context.halt_mode) trace = true;
    // VM2: RTT also suppresses the old T. The next instruction checks
    // the restored T itself, so do not set m_no_trace for it.
    if (has_console && command == 0000006) trace = false;
    // Команда-ловушка (BPT, IOT, EMT, TRAP) ловушку трассировки за собой не
    // тянет (у ВМ3 тест 101 FKABD0, у ВМ2 - 060 теста 791404 диска ФОДОС:
    // RTT, затем IOT)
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
        else if (vm2_sel()) vm2_bus_error();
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
        m_trace_cycles = cycles;
        cycles += C_TRAP;
        do_trap(PDP11::V_BPT);
        m_trace_cycles = 0;
        m_last_trapped = true;
    }

    // Только для старых снимков (m_step_pending сейчас не ставится).
    // Команда, запущенная по STEP, выполнена - процессор возвращается под
    // управление пультового монитора тем же вектором, которым входит по
    // команде HALT: обработчик у монитора общий на все векторы 160xxx и сам
    // разбирает, был это шаг или останов
    if (m_step_pending) {
        m_step_pending = false;
        cycles += C_HALT;
        enter_halt_mode((uint16_t)(vm2_sel()? 0170 : (halt_vector & 0377)));
    }

    return cycles;
}
