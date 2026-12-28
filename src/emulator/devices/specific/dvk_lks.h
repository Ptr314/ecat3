// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Line clock with the LKS register (177546), МС1201.04

#pragma once

#include "emulator/core.h"

// МС1201.04 line clock with LKS register (DEC KW11-L
// style). Bit 6 enables interrupts (read/write).
// Each pulse sets tick bit 7, cleared by writing zero.
// If enabled, each pulse reaches CPU EVNT (~irq,
// vector 100, level 6). Reset disables interrupts
// and sets bit 7 as in the replica (mc1201-04.v).
//
// Real hardware takes timing from bus ПРТ (panel
// «Прерывания» switch). Set frequency = 0 to disable
// the internal clock and tick on rising ~prt.
class DVKLKS: public AddressableDevice
{
private:
    Interface i_irq;            // active-high request pulse
    Interface i_init;           // bus INIT
    Interface i_prt;            // bus ПРТ when frequency = 0

    bool m_ie = false;
    bool m_monitor = true;
    unsigned int m_period = 1;
    unsigned int m_ticks = 0;
    bool m_pulse = false;
    unsigned int m_count = 0;
    bool m_internal = true;     // internal generator (nonzero frequency)

    void tick();

public:
    DVKLKS(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    unsigned int get_value(unsigned int address) override;
    unsigned get_direct(unsigned address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value_word(unsigned int address, unsigned int value, bool force=false) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_dvk_lks(InterfaceManager *im, EmulatorConfigDevice *cd);
