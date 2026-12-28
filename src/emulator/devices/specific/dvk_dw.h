// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: ДВК DW hard disk controller (КЗД 3.057.316)

#pragma once

#include "emulator/devices/common/dw_controller.h"
#include "emulator/devices/common/virq_line.h"

// ДВК DW hard disk controller (КЗД 3.057.316). The Э-85 design and firmware
// carry over, so DWController handles registers, commands and execution
// per Э-85 ТО5. Here the МПИ interface maps register word indices into 16
// words at 174000-174037 (second ДВК-4 board at 174040). SI denotes РСНУ.
//
// SI mask 100 enables interrupts. Э-85 masks them in its interrupt
// controller instead. A NAND combines ЗОА and ЗОБ into one vector
// (300, vector parameter). Firmware asserts both signals. Hardware
// clears ЗОБ on access to 174000 or 174010 and ЗОА on 174006 or 174016
// (Alex_K, КЗД schematic). Acknowledgement leaves them intact. The
// request remains active while enabled with either signal asserted.
// Enabling then interrupts immediately (TESTDW resets, delays,
// enables and waits). A handler ignoring the registers will run
// again. Enable latch D48.2 is write-only and reads as zero in SI.
// НУ clears it on bus INIT or writing SI mask 10. Reset wins
// for 110, leaving interrupts disabled (Alex_K, КЗД schematic).
//
// While busy only SI responds, as on Э-85. Other
// accesses trap through vector 4 (DWController).
//
// Like Patronov's DW_System54.DSK, images store sequential blocks.
// Track sector numbers start at zero as on Э-85 and equal block plus one
// modulo sectors per track. DW.SYS uses (block + 1) & 15 and monitors
// 279 and 134 boot sector 1 (block 0). Missing numbers fail lookup.
// Configure heads (up to 8, default 4), sectors (up to 16) and cylinders.
class DVKDW: public DWController
{
private:
    Interface i_virq;
    Interface i_vector;
    Interface i_virq_in;
    Interface i_vector_in;
    VirqLine m_irq;
    Interface i_iako;

    unsigned int m_vector = 0300;
    bool m_ie = false;

    void update_irq();

protected:
    bool geometry_ok() const override;
    bool image_sector(unsigned int id, unsigned int &index) const override;
    unsigned int reg_of(unsigned int address) const override;
    void request_changed(unsigned int request, bool up) override;
    void bus_init() override;
    void status_written(unsigned int value) override;

public:
    DVKDW(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;
    void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;
};

ComputerDevice * create_dvk_dw(InterfaceManager *im, EmulatorConfigDevice *cd);
