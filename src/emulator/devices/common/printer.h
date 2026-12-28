// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: A printer on the lines of a parallel port

#pragma once

#include "connector.h"
#include "byte_tap.h"

// Parallel printer with ~data and ~strobe inputs
// and ~busy, ~ready and ~online outputs. Accepted bytes
// appear in output/text and in the I/O Ports window
// for saving to a file. No physical printing takes place.
//
// Latch a byte on rising ~strobe (invert active-low wiring
// with !). Set busy = 1 and ready = 0 for char_time,
// then return to ready. On ДВК-4 the КР1801ВП1-033
// drops strobe when ready (request nAC-A) falls and
// interrupts when ready returns. The БК БОС routine
// at port 177714 waits for input bit 14, raises
// output bit 14 and waits for ready to drop. On УК-НЦ
// the ВВ55 reads busy as the acknowledgement on PB7.
//
// A printer disconnected via plug, plugged or its
// socket ignores strobes and drives all outputs low.
class Printer : public PluggableDevice, public ByteTap
{
private:
    Interface i_data;
    Interface i_strobe;
    Interface i_busy;
    Interface i_ready;
    Interface i_online;
    Interface i_ack, i_init;
    unsigned m_ack_ticks = 0;         // optional pulse at the end of BUSY
    bool m_ack = false;
    void cancel();

    uint64_t m_char_ticks = 0;          // byte time in domain clocks
    bool m_busy = false;
    int64_t m_left = 0;                 // remaining busy time
    unsigned int m_printed = 0;

    void update_lines(bool all = false);

protected:
    void plug_changed() override;

public:
    Printer(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;
    void state_restored() override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    const char * plug_title() const override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    std::vector<DeviceCommandInfo> get_device_commands() override;
    emulator::Result send_command(const std::string &command, const std::string &parameters) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_printer(InterfaceManager *im, EmulatorConfigDevice *cd);
