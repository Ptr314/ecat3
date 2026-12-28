// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: ДВК power panel: power-up sequence of АИП and АСП

#pragma once

#include "emulator/core.h"

// The ДВК panel powers the supply and enables bus
// startup. Wait for POWER GOOD, release АИП (supply
// fault, DCLO) 13 ms later, then АСП (mains fault,
// ACLO) after another 10 ms. «Сброс» pulls АИП low.
// Based on the author's Arduino panel replica DVK_Control.
//
// Bus levels indicate healthy power when high and a fault
// when low. Connect directly to CPU ~dclo and ~aclo.
//
// Two toolbar switches model the panel. «Пульт» holds
// ОСТ low on CPU ~halt, forcing console mode until
// released. «Прерывания» drives a 50 Hz square wave
// on ПРТ while powered. This supplies the line clock
// to CPU ~irq2, directly to ВМ3 even on МС1201.04.
// Only the FPGA replica has the LKS register (dvk-lks).
//
// The POWER GOOD delay also lets the separate КСМ
// terminal initialize. Without it the first monitor
// prompt arrived before firmware could receive characters.
class DVKPanel: public ComputerDevice
{
private:
    enum Phase { PH_WAIT_PG, PH_WAIT_AIP, PH_WAIT_ASP, PH_ON, PH_RESET };

    Interface i_aip;            // АИП high for good supply
    Interface i_asp;            // АСП high for good mains
    Interface i_ost;            // ОСТ low with «Пульт» on
    Interface i_prt;            // ПРТ 50 Hz square wave

    bool m_halt = false;        // «Пульт» switch
    bool m_prt = false;         // «Прерывания» switch
    unsigned int m_prt_half = 1;    // ПРТ half period in clocks
    unsigned int m_prt_ticks = 0;
    // Toolbar switch images from machine files
    std::string m_halt_icon;
    std::string m_prt_icon;

    unsigned int m_pg_ticks = 1;
    unsigned int m_aip_ticks = 1;
    unsigned int m_asp_ticks = 1;
    unsigned int m_reset_ticks = 1;

    unsigned int m_phase = PH_ON;
    unsigned int m_ticks = 0;   // clocks in current phase

    void set_phase(unsigned int phase);
    void update_prt();

public:
    DVKPanel(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void clock(unsigned int counter) override;

    DeviceOptions get_device_options() override;
    void set_device_option(unsigned option_id, unsigned value_id) override;
    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    std::vector<DeviceCommandInfo> get_device_commands() override;
    emulator::Result send_command(const std::string &command, const std::string &parameters) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_dvk_panel(InterfaceManager *im, EmulatorConfigDevice *cd);
