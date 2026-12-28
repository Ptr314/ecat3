// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: УК-НЦ programmable timer

#pragma once

#include "emulator/core.h"
#include "emulator/devices/common/virq_line.h"

// Keep recent counter values for the speaker. Peripheral
// instructions typically take ten to twenty clocks, so two
// 12-clock steps can fall within one instruction. A 32-entry
// history covers long instructions and catch-up after stops.
#define UKNC_TIMER_STEP_LOG 32

// The programmable timer of the УК-НЦ, registers 177710-177714 on the
// peripheral processor's bus. A 12 bit counter running down at 2, 4, 8 or
// 16 us per step; on zero it raises a flag, optionally interrupts through
// vector 304, and reloads itself from the buffer register - there is no
// one-shot mode, it is always cyclic.
//
// The nominal 2 us step takes 12 ПП clocks at 6.25 MHz
// (1.92 us). Titus's TSTMR v0.1d measured 2600 nominal
// 8 us steps per 19.968 ms frame and a 1.920 us minimum
// on 1515ХМ1-031. Hold zero for a full step then go to N
// - 1 (reload 99 gives ... 1, 0, 98, 97 ...). The period
// stays N steps. Reload 1 produces zero ready every step.
//
//   177710  Status    read/write byte
//   177712  Buffer    write-only 12-bit reload value
//   177714  Current   read-only 12-bit value
//
// Register 177710:
//
//   bit 0     Run (1) or stop (0). A rising edge loads the counter
//             from the buffer register.
//   bits 1-2  Nominal period of 2, 4, 8 or 16 us.
//   bit 3     Overflow if zero recurs with bit 7 still set.
//             Read-only, cleared by reading 177710.
//   bit 4     External event interrupt enable, vector 310.
//   bit 5     External event ready. Read-only, cleared by reading 177714.
//             The visible value freezes while the counter continues.
//   bit 6     Zero interrupt enable, vector 304.
//   bit 7     Zero ready. Read-only,
//             cleared by reading 177714.
//
// The prototype manual reverses bit 0 (low starts,
// high stops). The machine ROM identifies CLR
// @#177710 as stopping the programmable timer and MOV
// #101,@#177710 as starting it. Follow the ROM.
class UKNCTimer: public AddressableDevice
{
private:
    unsigned int m_flags = 0;           // 177710
    unsigned int m_reload = 0;          // 177712, 12 bits
    unsigned int m_counter = 0;         // 12-bit internal counter
    // 177714 holds a copy of the count at the first pending
    // zero or event. Read that frozen value while either
    // flag is set, otherwise read the running counter.
    unsigned int m_latch = 0;
    // An event schedules reload from the buffer on the next step.
    bool m_event_load = false;

    unsigned int m_divider = 0;         // prescaler within selected period
    unsigned int m_acc = 0;             // clocks accumulated towards next step
    unsigned int m_base_cycles = 12;    // base step in domain clocks
    unsigned int m_period_us = 2;       // nominal microseconds per base step (period field)

    unsigned int m_zeroes = 0;          // zero crossings

    // Interrupt vectors
    unsigned int m_vector_zero = 0304;
    unsigned int m_vector_event = 0310;

    // Active-low interrupt request to the CPU as
    // on the 1801 bus. Pass downstream requests from
    // virq_in when the timer has none of its own
    // so multiple sources can share a CPU input.
    Interface i_virq;
    Interface i_vector;
    Interface i_virq_in;
    Interface i_vector_in;
    VirqLine m_irq;

    // An edge sets bit 5. The tape input on this
    // machine requires event_enable high (177716 bit 2).
    // An open enable permits events. The counter
    // reloads and continues while 177714 holds the edge
    // sample. ROM uses the latched count to measure
    // the half-period between tape transitions.
    Interface i_event;
    Interface i_event_enable;
    unsigned int m_events = 0;          // accepted event count

    void base_tick();                   // one base clock step
    void update_irq();

    // Recent counter values in a ring. The speaker uses
    // these taps but runs only once per instruction.
    // A 55 kHz rest waveform can cycle more than once
    // between observations. Supply all intervening steps
    // to preserve the waveform without per-step device calls.
    unsigned int m_step_log[UKNC_TIMER_STEP_LOG];
    uint64_t m_steps = 0;               // steps since machine startup
    void log_step() { m_step_log[m_steps % UKNC_TIMER_STEP_LOG] = m_counter; m_steps++; }

public:
    UKNCTimer(InterfaceManager *im, EmulatorConfigDevice *cd);

    // Current count. Bits 8-12 of 177716 select
    // speaker taps on this counter, so the reload
    // value determines pitch too. See UKNCSound.
    unsigned int counter() const { return m_counter; }

    // steps() advances monotonically per count step.
    // step_value(0) returns the latest result and step_value(1)
    // its predecessor, up to UKNC_TIMER_STEP_LOG entries.
    uint64_t steps() const { return m_steps; }
    unsigned int step_value(unsigned int back) const
        { return m_step_log[(m_steps - 1 - back) % UKNC_TIMER_STEP_LOG]; }

    // Clocks per step and elapsed clocks within
    // the step. The speaker weights levels
    // by duration. A 12-clock step rarely aligns
    // with an instruction of ten to twenty clocks.
    double counter_step_cycles() const;
    double counter_phase_cycles() const;

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    unsigned int get_value(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    unsigned int get_value_word(unsigned int address) override;
    unsigned get_direct(unsigned address) override;
    unsigned int read_register(unsigned int address, bool peek);
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_uknc_timer(InterfaceManager *im, EmulatorConfigDevice *cd);
