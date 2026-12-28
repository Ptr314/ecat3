// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: УК-НЦ programmable timer

#include "uknc_timer.h"
#include "emulator/utils.h"

#define REG_STATE       0       // 177710
#define REG_RELOAD      1       // 177712
#define REG_COUNTER     2       // 177714

#define F_RUN           0001    // bit 0 run
#define F_DIV_MASK      0006    // bits 1-2 count period
#define F_OVERFLOW      0010    // bit 3 overflow
#define F_EVENT_IRQ     0020    // bit 4 external event interrupt enable
#define F_EVENT         0040    // bit 5 external event ready
#define F_READY         (F_ZERO | F_EVENT)
#define F_ZERO_IRQ      0100    // bit 6 zero interrupt enable
#define F_ZERO          0200    // bit 7 zero ready

// Hardware-owned bits ignore software writes.
#define F_READ_ONLY     (F_OVERFLOW | F_EVENT | F_ZERO)

#define COUNTER_MASK    07777   // 12-bit counter

#define CALLBACK_EVENT  1

// Bits 1-2 divide the base rate for nominal 2, 4, 8 or 16 us periods.
static const unsigned int TIMER_DIVIDERS[4] = {1, 2, 4, 8};

UKNCTimer::UKNCTimer(InterfaceManager *im, EmulatorConfigDevice *cd):
      AddressableDevice(im, cd)
    , i_virq(this, im, 1, "virq", MODE_W)
    , i_vector(this, im, 16, "vector", MODE_W)
    , i_virq_in(this, im, 1, "virq_in", MODE_R, CALLBACK_EVENT + 1)
    , i_vector_in(this, im, 16, "vector_in", MODE_R)
    , m_irq(i_virq, i_vector)
    , i_event(this, im, 1, "event", MODE_R, CALLBACK_EVENT)
    , i_event_enable(this, im, 1, "event_enable", MODE_R)
{
    m_clocked = true;   // clock() is overridden
    can_read = true;
    can_write = true;
    addresable_size = 6;
}

emulator::Result UKNCTimer::load_config(SystemData *sd)
{
    emulator::Result res = AddressableDevice::load_config(sd);
    if (!res) return res;

    // Base step in domain clocks. 12 ПП clocks take 1.92 us
    // before further division by status bits 1-2. period
    // gives the manual's nominal value in microseconds.
    m_base_cycles = read_confg_value(cd, "base_cycles", false, (unsigned int)12);
    if (m_base_cycles == 0) m_base_cycles = 12;
    m_period_us = read_confg_value(cd, "period", false, (unsigned int)2);
    if (m_period_us == 0) m_period_us = 2;

    m_vector_zero  = read_confg_value(cd, "zero_vector",  false, (unsigned int)0304);
    m_vector_event = read_confg_value(cd, "event_vector", false, (unsigned int)0310);

    return emulator::Result::ok();
}

void UKNCTimer::reset(MAYBE_UNUSED bool cold)
{
    m_flags = 0;
    m_reload = 0;
    m_counter = 0;
    m_latch = 0;
    m_event_load = false;
    m_divider = 0;
    m_acc = 0;
    m_zeroes = 0;
    m_events = 0;
    m_irq.clear();
    update_irq();
}

//--------------------------- Counting --------------------------------------//

void UKNCTimer::base_tick()
{
    if ((m_flags & F_RUN) == 0) return;         // stopped

    m_divider++;
    if (m_divider < TIMER_DIVIDERS[(m_flags & F_DIV_MASK) >> 1]) return;
    m_divider = 0;

    // Hold zero for one step then go directly to N - 1. This timer
    // always cycles. An external event also causes a reload. In
    // the reverse-engineered ХМ2-001 (docs-external/UKNC/BMK_texts,
    // «таймер»), one step spans eight internal clocks.
    // Clock 0 loads the buffer on zero or event, clock 4
    // decrements and clock 7 handles zero and event. Loading
    // and decrementing in one step yields N - 1. With reload 1
    // the counter therefore reaches zero every step. Titus's
    // TSSND2 restarts with 1 and reads 177714 to clear the first
    // ready before taking the interrupt. It needs the second zero.
    if (m_counter == 0 || m_event_load) {
        m_event_load = false;
        m_counter = (m_reload - 1) & COUNTER_MASK;
    } else
        m_counter = (m_counter - 1) & COUNTER_MASK;
    log_step();
    if (m_counter != 0) return;

    // Reaching zero with zero ready still set
    // signals overflow. Latch zero unless an earlier
    // event already froze the current value.
    if (m_flags & F_ZERO) m_flags |= F_OVERFLOW;
    if ((m_flags & F_READY) == 0) m_latch = 0;
    m_flags |= F_ZERO;
    m_zeroes++;
    update_irq();
}

double UKNCTimer::counter_step_cycles() const
{
    return (double)m_base_cycles * TIMER_DIVIDERS[(m_flags & F_DIV_MASK) >> 1];
}

double UKNCTimer::counter_phase_cycles() const
{
    //The prescaler has completed m_divider base steps
    //and accumulated m_acc clocks in the current one.
    return (double)m_divider * m_base_cycles + m_acc;
}

void UKNCTimer::clock(unsigned int counter)
{
    m_acc += counter;
    while (m_acc >= m_base_cycles) {
        m_acc -= m_base_cycles;
        base_tick();
    }
}

void UKNCTimer::interface_callback(unsigned int callback_id, MAYBE_UNUSED unsigned int new_value, MAYBE_UNUSED unsigned int old_value)
{
    if (callback_id == CALLBACK_EVENT) {
        // An external transition sets event ready and latches
        // the count if no previous result is pending.
        // The counter reloads and continues on the next
        // step (reverse-engineered ХМ2-001). ROM reads edge
        // intervals at 130600 with MOV @#177714,R5. Measuring
        // from the edge excludes handler latency. Check
        // the actual bit change since a multiplexer may invoke
        // the callback when only an unselected input changes.
        if (((new_value ^ old_value) & 1) == 0) return;
        if ((i_event_enable.value & 1) == 0) return;
        if ((m_flags & F_READY) == 0) m_latch = m_counter & COUNTER_MASK;
        m_event_load = true;
        m_flags |= F_EVENT;
        m_events++;
        update_irq();
    } else {
        // Recompute the vector offered after a downstream change.
        update_irq();
    }
}

//--------------------------- Interrupts -----------------------------------//

void UKNCTimer::update_irq()
{
    // The timer precedes downstream requests on the bus. Among its own
    // requests external event (310) precedes zero (304), per ХМ2-001 reverse
    // engineering (docs-external/UKNC/BMK_texts, «векторные прерывания VIRQ»).
    unsigned int own = 0;
    if ((m_flags & F_EVENT) && (m_flags & F_EVENT_IRQ))      own = m_vector_event;
    else if ((m_flags & F_ZERO) && (m_flags & F_ZERO_IRQ))   own = m_vector_zero;
    m_irq.offer(VirqLine::chain(own, i_virq_in, i_vector_in));
}

//--------------------------- Bus access -----------------------------------//

unsigned int UKNCTimer::get_value_word(unsigned int address)
{
    return read_register(address, false);
}

// Debugger and LOG reads neither clear flags nor reload the counter.
unsigned UKNCTimer::get_direct(unsigned address)
{
    const unsigned int w = read_register(address & ~1u, true);
    return (address & 1)? ((w >> 8) & 0xFF) : (w & 0xFF);
}

unsigned int UKNCTimer::read_register(unsigned int address, bool peek)
{
    switch (address >> 1) {
    case REG_STATE: {
        const unsigned int v = m_flags;
        // Reading status clears overflow.
        if (!peek) m_flags &= ~F_OVERFLOW;
        return v;
    }
    case REG_COUNTER: {
        // Only three registers are visible on МПИ. The
        // current-value register holds zero until read clears
        // ready, while the internal counter continues from N - 1.
        // Titus's ПП instruction timing tests read zero after
        // a sequence that exceeded the interval and elapsed
        // timing otherwise. If an external event latched first,
        // the register keeps the count sampled at that edge.
        const unsigned int v = (m_flags & F_READY)? m_latch : (m_counter & COUNTER_MASK);
        if (peek) return v;
        // Reading clears both ready flags and resumes tracking without
        // changing the counter. Titus's hardware test sees N - 1 after
        // zero. After an event the counter may already have reloaded.
        if (m_flags & F_READY) {
            m_flags &= ~F_READY;
            update_irq();
        }
        return v;
    }
    default:
        // Buffer register 177712 is write-only.
        // Reads time out on the bus via mode
        // = w, strict = 1 in the memory map.
        return _FFFF;
    }
}

void UKNCTimer::set_value_word(unsigned int address, unsigned int value, MAYBE_UNUSED bool force)
{
    switch (address >> 1) {
    case REG_STATE: {
        // A stopped-to-running transition loads the counter from the buffer.
        if ((value & F_RUN) && (m_flags & F_RUN) == 0) {
            m_counter = m_reload & COUNTER_MASK;
            m_event_load = false;
        }

        // Hardware owns ready and overflow flags.
        m_flags = (m_flags & F_READ_ONLY) | (value & ~F_READ_ONLY & 0377);
        m_divider = 0;
        update_irq();
        break;
    }
    case REG_RELOAD:
        m_reload = value & COUNTER_MASK;
        // While stopped the counter follows the buffer. The ROM
        // clears the buffer and checks for zero in the counter.
        if ((m_flags & F_RUN) == 0) m_counter = m_reload;
        break;
    default:
        // Ignore writes to the current-value register.
        break;
    }
}

unsigned int UKNCTimer::get_value(unsigned int address)
{
    // Status is byte-wide. ROM reads it with TSTB.
    const unsigned int w = get_value_word(address & ~1u);
    return (address & 1)? ((w >> 8) & 0xFF) : (w & 0xFF);
}

void UKNCTimer::set_value(unsigned int address, unsigned int value, bool force)
{
    if (address & 1) {
        // The high status byte is unused.
        if ((address >> 1) != REG_STATE)
            set_value_word(address & ~1u, (value & 0xFF) << 8, force);
        return;
    }
    // Accept low-byte writes normally.
    // CLRB @#177710 stops the timer.
    set_value_word(address & ~1u, value & 0xFF, force);
}

//--------------------------- Script fields ---------------------------------//

void UKNCTimer::save_state(StateWriter &w)
{
    AddressableDevice::save_state(w);
    w.u("flags", m_flags);
    w.u("reload", m_reload);
    w.u("counter", m_counter);
    w.u("latch", m_latch);
    w.b("event_load", m_event_load);
    w.n("divider", m_divider);
    // Clocks within the step. Ignore the legacy
    // acc key which used millionths of a clock.
    w.n("phase", m_acc);
    w.n("zeroes", m_zeroes);
    w.n("events", m_events);
    //What is being offered on the shared request line, so that a request
    //already made is not made a second time
    w.u("offered", m_irq.offered());
}

emulator::Result UKNCTimer::load_state(const StateReader &r)
{
    emulator::Result res = AddressableDevice::load_state(r);
    if (!res) return res;
    r.u("flags", m_flags);
    r.u("reload", m_reload);
    r.u("counter", m_counter);
    // In older snapshots the counter stopped on events and doubled as the latch.
    if (!r.u("latch", m_latch)) m_latch = (m_flags & F_ZERO)? 0 : m_counter;
    m_event_load = false;
    r.b("event_load", m_event_load);
    r.u("divider", m_divider);
    r.u("phase", m_acc);
    if (m_acc >= m_base_cycles) m_acc = 0;
    r.u("zeroes", m_zeroes);
    r.u("events", m_events);
    uint32_t offered = 0;
    if (r.u("offered", offered)) m_irq.set_offered(offered);
    return emulator::Result::ok();
}

std::vector<DeviceFieldInfo> UKNCTimer::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = AddressableDevice::get_device_fields();
    r.push_back({"state",   "Регистр состояния 177710",                  false});
    r.push_back({"reload",  "Буферный регистр 177712, уставка",          false});
    r.push_back({"counter", "Текущее значение счётчика 177714",          false});
    r.push_back({"period",  "Период счёта в микросекундах",              false});
    r.push_back({"running", "1, когда таймер считает",                   false});
    r.push_back({"zeroes",  "Сколько раз счётчик обнулялся с пуска",     false});
    r.push_back({"events",  "Сколько внешних событий принято с пуска",   false});
    r.push_back({"vector",  "Вектор, предложенный процессору, или 0",    false});
    return r;
}

bool UKNCTimer::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    out.numeric = true;
    out.width = 16;
    if (field == "state")   { out.values.push_back(m_flags);   return true; }
    if (field == "reload")  { out.values.push_back(m_reload);  return true; }
    if (field == "counter") { out.values.push_back(m_counter); return true; }
    if (field == "zeroes")  { out.values.push_back(m_zeroes);  return true; }
    if (field == "events")  { out.values.push_back(m_events);  return true; }
    if (field == "vector")  { out.values.push_back(m_irq.offered()); return true; }
    if (field == "running") { out.values.push_back((m_flags & F_RUN)? 1 : 0); return true; }
    if (field == "period")  {
        out.values.push_back(m_period_us * TIMER_DIVIDERS[(m_flags & F_DIV_MASK) >> 1]);
        return true;
    }
    out.numeric = false;
    out.width = 0;
    return AddressableDevice::get_field(field, from, to, out);
}

ComputerDevice * create_uknc_timer(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new UKNCTimer(im, cd);
}
