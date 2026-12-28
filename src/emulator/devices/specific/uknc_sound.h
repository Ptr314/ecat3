// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: УК-НЦ sound - the speaker line and the tone grid of register 177716

#pragma once

#include "emulator/core.h"
#include "emulator/devices/common/sound.h"
#include "libs/audio_filters.h"

class UKNCTimer;

// The sound of the УК-НЦ lives in the system register 177716 of the peripheral
// processor, and it is more than one bit. The technical description (table 32)
// gives:
//
//   bit 7      Speaker line. Low mutes all taps regardless of bits 8-12.
//              With bits 8-12 clear, software drives the waveform
//              directly by toggling bit 7.
//   bits 8-12  Bit 8 selects 60 Hz, 9 selects 250 Hz, 10 selects 500 Hz,
//              11 selects 1 kHz and 12 selects 8 kHz. Use active-low AND
//              and modulate the result with bit 7.
//
// The grid shares the timer divider. Its five taps are bits 9, 7, 6, 5
// and 2 of the counter of the programmable timer (177710-177714), and the
// device therefore has to be told which timer it listens to ("timer" in the
// configuration). The description names them 10, 8, 7, 6 and 3 - counting
// from one (Alex_K, whose SETKA1 and KBSND3 on UTEST.DSK play wrong or not at
// all with those read from zero; UKNCBTL reads them from zero). The
// frequencies of table 32 are what the taps give while the counter runs
// through all twelve of its bits with the 16 us step, and a program that loads
// the buffer register 177712 with something else moves the whole grid with it
// - which is how the machine plays music. «Замок гоблинов» keeps all five
// bits of the grid on all the time and writes the pitch of the note into
// 177712. A rest uses a reload value of 8, far above hearing. Take the grid
// from a divider of its own instead, and the same game turns into a 60 Hz
// rattle that never stops.
//
// The ROM itself uses the register both ways. A key press is a pulse on bit 7
// alone (`BIS #200,@#177716`, cleared 40 ms later by `BIC #17600`), and Ctrl-G
// sets bits 7 and 8 for 0.32 s - the slowest tap, at whatever the timer happens
// to be counting. The ROM leaves it running through all twelve bits with the
// 2 us step, so the bell comes out three steps of the grid above the 60 Hz of
// table 32: 500 kHz / 2^10, 488 Hz.
class UKNCSound: public GenericSound
{
private:
    // Bits 7-12 of the register: bit 0 here is the line, bits 1-5 the grid
    Interface i_input;

    // The counter the taps are picked from. It is clocked by the timer itself,
    // in the same domain; here it is only read
    UKNCTimer * m_timer;
    unsigned int grid() const;

    // Timer step count at the previous sound
    // calculation. Average the interval
    // from that count to the current one.
    uint64_t m_seen_steps;
    // Counter phase at the previous interval end
    // in clocks elapsed within the current step
    double m_prev_phase;

    // Filter at uniform counter steps (see calc_sound_value()).
    // The sample rate follows the timer period.
    // Hold the last filtered value m_grid_last
    // from interval start until the first step.
    ButterworthLowPassFilter m_grid_filter;
    double m_grid_rate;
    double m_grid_last;

    virtual int16_t calc_sound_value() override;
    bool level() const;
    bool level_at(unsigned int counter) const;
    // The level moves on its own only while a grid tap is on together with
    // the line; otherwise only a write to the register changes it
    void update_volatile();

public:
    UKNCSound(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;
    void state_restored() override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
};

ComputerDevice * create_uknc_sound(InterfaceManager *im, EmulatorConfigDevice *cd);
