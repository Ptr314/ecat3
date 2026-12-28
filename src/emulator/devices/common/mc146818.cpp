// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: MC146818 (КР512ВИ1) real time clock with battery RAM

#include <algorithm>
#include <cstring>
#include <ctime>

#include "mc146818.h"
#include "emulator/utils.h"

#define REG_SEC     0
#define REG_ASEC    1
#define REG_MIN     2
#define REG_AMIN    3
#define REG_HOUR    4
#define REG_AHOUR   5
#define REG_DOW     6
#define REG_DAY     7
#define REG_MONTH   8
#define REG_YEAR    9
#define REG_A       10
#define REG_B       11
#define REG_C       12
#define REG_D       13

#define A_UIP       0200
#define B_SET       0200
#define B_PIE       0100
#define B_AIE       0040
#define B_UIE       0020
#define B_SQWE      0010            // square wave output enable
#define B_DM        0004            // 1 - binary, 0 - BCD
#define B_24H       0002
#define B_DSE       0001            // daylight saving, not modelled
#define C_IRQF      0200
#define C_PF        0100
#define C_AF        0040
#define C_UF        0020

#define TICKS_HZ        32768u
#define UIP_TICKS       (8u + 65u)  // 244 us lead + 1984 us update at 32768 Hz

MC146818::MC146818(InterfaceManager *im, EmulatorConfigDevice *cd):
      AddressableDevice(im, cd)
    , i_irq(this, im, 1, "irq", MODE_W)
    , i_sqw(this, im, 1, "sqw", MODE_W)
    , i_osc_enable(this, im, 1, "osc_enable", MODE_R)
{
    m_clocked = true;
    can_read = true;
    can_write = true;
    addresable_size = 128;
    clear_chip();
}

// What a chip holds when its power comes back
void MC146818::clear_chip()
{
    memset(m_regs, 0, sizeof(m_regs));
    m_regs[REG_A] = 040;            // 32768 Hz
    m_regs[REG_B] = B_DM | B_24H;
    m_regs[REG_DAY] = 1;
    m_regs[REG_MONTH] = 1;
    m_regs[REG_YEAR] = 88;
    m_regs[REG_DOW] = 6;
    m_valid = false;
    m_fraction = 0;
    m_second_ticks = 0;
}

emulator::Result MC146818::load_config(SystemData *sd)
{
    emulator::Result res = AddressableDevice::load_config(sd);
    if (!res) return res;
    m_register_step = read_confg_value(cd, "register_step", false, 2u);
    if (m_register_step != 1 && m_register_step != 2)
        return emulator::Result::error(emulator::ErrorCode::ConfigError,
            "mc146818: register_step must be 1 or 2");
    m_battery = read_confg_value(cd, "battery", false, false);
    m_valid = m_battery;
    const bool host_time = read_confg_value(cd, "host_time", false, false);
    // Calendar years in the editor are decimal even on octal machines.
    const std::string year = cd->get_parameter("force_year", false).value;
    if (!year.empty() && year != "-1") {
        const unsigned value = parse_numeric_value(year, 10);
        if (value > 99)
            return emulator::Result::error(emulator::ErrorCode::ConfigError,
                "mc146818: force_year must be -1 or 0..99");
        m_force_year = (int)value;
    }

    // Seed a powered chip once, in its initial binary, 24-hour mode.
    // Resets preserve guest writes and the divider keeps emulated time.
    if (m_battery && host_time && sd->use_host_time) {
        const std::time_t now = std::time(nullptr);
        const std::tm *local = now == std::time_t(-1) ? nullptr : std::localtime(&now);
        if (local) {
            m_regs[REG_SEC] = (uint8_t)local->tm_sec;
            m_regs[REG_MIN] = (uint8_t)local->tm_min;
            m_regs[REG_HOUR] = (uint8_t)local->tm_hour;
            m_regs[REG_DOW] = (uint8_t)(local->tm_wday + 1);
            m_regs[REG_DAY] = (uint8_t)local->tm_mday;
            m_regs[REG_MONTH] = (uint8_t)(local->tm_mon + 1);
            m_regs[REG_YEAR] = (uint8_t)(local->tm_year % 100);
        }
    }
    addresable_size = 64 * m_register_step;
    return emulator::Result::ok();
}

void MC146818::reset(bool cold)
{
    AddressableDevice::reset(cold);
    if (cold && !m_battery) clear_chip();
    // The reset pin: interrupts off, flags down. Time and RAM stay
    m_regs[REG_B] &= (uint8_t)~(B_PIE | B_AIE | B_UIE | B_SQWE);
    m_regs[REG_C] = 0;
    m_reads = m_writes = m_sqw_edges = m_interrupts = 0;
    update_irq();
    update_sqw();
}

unsigned int MC146818::index_of(unsigned int address) const
{
    return (address / m_register_step) & 077;
}

unsigned int MC146818::to_binary(unsigned int v) const
{
    return (m_regs[REG_B] & B_DM) ? v : ((v >> 4) * 10 + (v & 017));
}

unsigned int MC146818::from_binary(unsigned int v) const
{
    return (m_regs[REG_B] & B_DM) ? v : (((v / 10) << 4) | (v % 10));
}

void MC146818::advance_second()
{
    static const uint8_t DAYS[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    unsigned int s = to_binary(m_regs[REG_SEC]) + 1;
    if (s < 60) { m_regs[REG_SEC] = (uint8_t)from_binary(s); return; }
    m_regs[REG_SEC] = (uint8_t)from_binary(0);
    unsigned int m = to_binary(m_regs[REG_MIN]) + 1;
    if (m < 60) { m_regs[REG_MIN] = (uint8_t)from_binary(m); return; }
    m_regs[REG_MIN] = (uint8_t)from_binary(0);

    if (m_regs[REG_B] & B_24H) {
        unsigned int h = to_binary(m_regs[REG_HOUR]) + 1;
        if (h < 24) { m_regs[REG_HOUR] = (uint8_t)from_binary(h); return; }
        m_regs[REG_HOUR] = (uint8_t)from_binary(0);
    } else {
        const unsigned int pm = m_regs[REG_HOUR] & 0200;
        unsigned int h = to_binary(m_regs[REG_HOUR] & 0177) + 1;
        if (h == 12) {
            m_regs[REG_HOUR] = (uint8_t)(from_binary(12) | (pm ^ 0200));
            if (pm == 0) return;
        } else {
            if (h == 13) h = 1;
            m_regs[REG_HOUR] = (uint8_t)(from_binary(h) | pm);
            return;
        }
    }

    unsigned int dow = m_regs[REG_DOW] + 1;
    m_regs[REG_DOW] = (uint8_t)((dow > 7) ? 1 : dow);
    const unsigned int year = to_binary(m_regs[REG_YEAR]);
    const unsigned int month = to_binary(m_regs[REG_MONTH]);
    unsigned int last = (month >= 1 && month <= 12) ? DAYS[month - 1] : 31;
    if (month == 2 && (year & 3) == 0) last = 29;
    unsigned int d = to_binary(m_regs[REG_DAY]) + 1;
    if (d <= last) { m_regs[REG_DAY] = (uint8_t)from_binary(d); return; }
    m_regs[REG_DAY] = (uint8_t)from_binary(1);
    if (month < 12) { m_regs[REG_MONTH] = (uint8_t)from_binary(month + 1); return; }
    m_regs[REG_MONTH] = (uint8_t)from_binary(1);
    m_regs[REG_YEAR] = (uint8_t)from_binary((year + 1) % 100);
}

// A byte of 300-377 in an alarm register matches anything
bool MC146818::alarm_matches() const
{
    for (unsigned int i = 0; i < 3; i++) {
        const uint8_t alarm = m_regs[REG_ASEC + 2 * i];
        if ((alarm & 0300) != 0300 && alarm != m_regs[REG_SEC + 2 * i]) return false;
    }
    return true;
}

void MC146818::tick(unsigned int ticks)
{
    // DV=010 selects the 32768 Hz crystal. Count a different time base
    // only if it persists, not during a read-modify-write sequence.
    if ((m_regs[REG_A] & 0160) != 040) {
        if ((m_regs[REG_A] & 0140) != 0140 && (m_stalled_ticks += ticks) >= TICKS_HZ) {
            m_stalled_ticks = 0;
            note_unsupported("mc146818: a time base other than 32768 Hz");
        }
        return;
    }

    // One free-running divider. RS selects a tap even when SQWE is
    // clear. The 1 Hz carry starts UIP midway between PF events
    // (Motorola MC146818, fig. 16). UF follows the update, not PF.
    const unsigned period = period_ticks();
    while (ticks) {
        unsigned step = std::min(ticks, TICKS_HZ - m_second_ticks);
        if (m_regs[REG_A] & A_UIP)
            step = std::min(step, UIP_TICKS - m_second_ticks);
        if (period) {
            const unsigned half = period / 2;
            step = std::min(step, half - m_second_ticks % half);
        }
        m_second_ticks += step;
        ticks -= step;
        if (period && m_second_ticks % period == period / 2) m_regs[REG_C] |= C_PF;
        if (m_second_ticks == TICKS_HZ) {
            m_second_ticks = 0;
            if (!(m_regs[REG_B] & B_SET)) m_regs[REG_A] |= A_UIP;
        } else if ((m_regs[REG_A] & A_UIP) && m_second_ticks == UIP_TICKS) {
            m_regs[REG_A] &= (uint8_t)~A_UIP;
            advance_second();
            m_regs[REG_C] |= C_UF;
            if (alarm_matches()) m_regs[REG_C] |= C_AF;
        }
        update_irq();
        update_sqw();
    }
}

unsigned MC146818::period_ticks() const
{
    const unsigned rate = m_regs[REG_A] & 017;
    return rate == 0 ? 0 : 1u << (rate < 3 ? rate + 6 : rate - 1);
}

void MC146818::update_sqw()
{
    const unsigned period = period_ticks();
    // Initial divider phase is zero, low for the first half-period. This is a
    // deterministic model phase, not a measured power-on phase of a board.
    const unsigned int line = (m_regs[REG_B] & B_SQWE) &&
        (m_regs[REG_A] & 0160) == 040 && period && (m_second_ticks % period) >= period / 2;
    if (i_sqw.value != line) {
        if (line) ++m_sqw_edges;
        i_sqw.change(line);
    }
}

void MC146818::clock(unsigned int counter)
{
    if (!running()) return;
    m_fraction += (uint64_t)counter * TICKS_HZ;
    if (m_fraction < m_system_clock) return;
    const unsigned int ticks = (unsigned int)(m_fraction / m_system_clock);
    m_fraction -= (uint64_t)ticks * m_system_clock;
    tick(ticks);
}

void MC146818::update_irq()
{
    const unsigned int flags = m_regs[REG_C] & m_regs[REG_B] & (C_PF | C_AF | C_UF);
    if (flags != 0) m_regs[REG_C] |= C_IRQF;
    else m_regs[REG_C] &= (uint8_t)~C_IRQF;
    const unsigned int line = flags != 0 ? 1 : 0;
    if (i_irq.value != line) {
        if (line) m_interrupts++;
        i_irq.change(line);
    }
}

unsigned int MC146818::read_register(unsigned int index, bool direct)
{
    switch (index) {
    case REG_YEAR:
        // Xhomer-style Y2K workaround. Keep writes, leap years and rollover
        // on the underlying calendar, overriding only the value on the bus.
        return m_force_year < 0 ? m_regs[REG_YEAR] : from_binary(m_force_year);
    case REG_C: {
        const unsigned int v = m_regs[REG_C];
        if (!direct) {
            m_regs[REG_C] = 0;
            update_irq();
        }
        return v;
    }
    case REG_D: {
        const unsigned int v = m_valid ? 0200 : 0;
        if (!direct) m_valid = true;
        return v;
    }
    default:
        return m_regs[index];
    }
}

void MC146818::write_register(unsigned int index, unsigned int value)
{
    value &= 0xFF;
    switch (index) {
    case REG_A:
        m_stalled_ticks = 0;
        m_regs[REG_A] = (uint8_t)((m_regs[REG_A] & A_UIP) | (value & ~A_UIP));
        if ((value & 0140) == 0140) {
            // Divider held reset. The first update starts half a second
            // after release. The quartz itself keeps its fractional phase.
            m_second_ticks = TICKS_HZ / 2;
            m_regs[REG_A] &= (uint8_t)~A_UIP;
        }
        update_sqw();
        break;
    case REG_B:
        if (value & B_DSE) note_unsupported("mc146818: daylight saving");
        if (value & B_SET) {
            m_regs[REG_A] &= (uint8_t)~A_UIP;
            value &= ~B_UIE;
        }
        m_regs[REG_B] = (uint8_t)value;
        update_irq();
        update_sqw();
        break;
    case REG_C:
    case REG_D:
        break;
    default:
        m_regs[index] = (uint8_t)value;
        break;
    }
}

unsigned int MC146818::get_value_word(unsigned int address)
{
    ++m_reads;
    return read_register(index_of(address), false);
}

void MC146818::set_value_word(unsigned int address, unsigned int value, MAYBE_UNUSED bool force)
{
    ++m_writes;
    write_register(index_of(address), value);
}

unsigned MC146818::get_direct(unsigned address)
{
    if (m_register_step == 2 && (address & 1)) return 0;
    return read_register(index_of(address), true);
}

unsigned int MC146818::get_value(unsigned int address)
{
    if (m_register_step == 2 && (address & 1)) return 0;
    return get_value_word(address);
}

void MC146818::set_value(unsigned int address, unsigned int value, bool force)
{
    if (m_register_step == 2 && (address & 1)) return;
    set_value_word(address, value, force);
}

ConfigFields MC146818::get_config_fields()
{
    ConfigField f;
    f.name = "force_year";
    f.title = QT_TRANSLATE_NOOP("ConfigFields", "Fixed year (00-99, blank for automatic)");
    f.type = CONFIG_FIELD_STRING;
    return {f};
}

std::vector<DeviceFieldInfo> MC146818::get_device_fields()
{
    std::vector<DeviceFieldInfo> r = AddressableDevice::get_device_fields();
    r.push_back({"running", "Oscillator running", false});
    r.push_back({"sqw", "Square wave output", false});
    r.push_back({"sqw_edges", "SQW rising edges", false});
    r.push_back({"reads", "Guest register reads", false});
    r.push_back({"writes", "Guest register writes", false});
    r.push_back({"time",       "Registers 0-9: seconds, alarm, minutes, alarm, hours, alarm, day of week, day, month, year", false});
    r.push_back({"control",    "Registers A, B, C, D", false});
    r.push_back({"interrupts", "Interrupts requested", false});
    return r;
}

bool MC146818::get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out)
{
    out.numeric = true;
    out.width = 32;
    if (field == "running") { out.values.push_back(running()); return true; }
    if (field == "sqw") { out.values.push_back(i_sqw.value); return true; }
    if (field == "sqw_edges") { out.values.push_back(m_sqw_edges); return true; }
    if (field == "reads") { out.values.push_back(m_reads); return true; }
    if (field == "writes") { out.values.push_back(m_writes); return true; }
    out.width = 8;
    if (field == "time") {
        for (unsigned int i = REG_SEC; i <= REG_YEAR; i++) out.values.push_back(read_register(i, true));
        return true;
    }
    if (field == "control") {
        for (unsigned int i = REG_A; i <= REG_D; i++) out.values.push_back(read_register(i, true));
        return true;
    }
    if (field == "interrupts") {
        out.width = 16;
        out.values.push_back(m_interrupts);
        return true;
    }
    out.width = 0;
    out.numeric = false;
    return AddressableDevice::get_field(field, from, to, out);
}

void MC146818::save_state(StateWriter &w)
{
    AddressableDevice::save_state(w);
    w.array("regs", m_regs, sizeof(m_regs));
    w.b("valid", m_valid);
    w.n64("fraction", m_fraction);
    w.n("second_ticks", m_second_ticks);
    w.n("stalled_ticks", m_stalled_ticks);
    w.n("sqw_edges", m_sqw_edges);
    w.n("reads", m_reads);
    w.n("writes", m_writes);
    w.n("interrupts", m_interrupts);
}

emulator::Result MC146818::load_state(const StateReader &r)
{
    emulator::Result res = AddressableDevice::load_state(r);
    if (!res) return res;
    r.array("regs", m_regs, sizeof(m_regs));
    r.b("valid", m_valid);
    r.n64("fraction", m_fraction);
    r.u("second_ticks", m_second_ticks);
    // Old states raised UIP before carry. Do not resume a stale update.
    if (m_second_ticks >= UIP_TICKS) m_regs[REG_A] &= (uint8_t)~A_UIP;
    if (m_second_ticks >= TICKS_HZ || m_fraction >= m_system_clock)
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid RTC phase");
    r.u("stalled_ticks", m_stalled_ticks);
    if (m_stalled_ticks >= TICKS_HZ)
        return emulator::Result::error(emulator::ErrorCode::ConfigError, "Invalid RTC stalled clock");
    r.u("sqw_edges", m_sqw_edges);
    r.u("reads", m_reads);
    r.u("writes", m_writes);
    r.u("interrupts", m_interrupts);
    return emulator::Result::ok();
}

ComputerDevice * create_mc146818(InterfaceManager *im, EmulatorConfigDevice *cd)
{
    return new MC146818(im, cd);
}
