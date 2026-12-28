// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: УК-НЦ mouse, register 177400 of the peripheral processor

#pragma once

#include <atomic>

#include "emulator/core.h"
#include "emulator/devices/common/mouse.h"

// УК-НЦ mouse (github.com/Ptr314/ecat3/issues/62) at word
// 177400 on the peripheral bus. Reads return motion since
// the last read and buttons. Signed X in bits 1-7 grows
// right, bit 0 is right button. Signed Y in 9-15 grows up,
// bit 8 is left button. Limit each axis to +/-63 and retain
// excess. Never emit the adapter's unavailable code 100601
// (-64 on both axes with both buttons). Report square
// steps and leave pixel aspect correction to software.
//
// Enabled at startup. The toolbar can disable the mouse, causing
// its routed range to pass the address on. Without another
// responder 177400 times out as on an absent mouse. The window
// captures the host pointer only after a guest read (mouse_used()).
class UKNCMouse: public AddressableDevice, public HostMouse
{
private:
    MemoryMapper * m_mapper = nullptr;
    std::string m_icon;
    std::atomic<bool> m_on;
    // Only a read since reset permits
    // a window click to capture the pointer.
    std::atomic<bool> m_used;

    // Host window or script produces, emulation thread consumes
    std::atomic<int> m_dx;              // right positive, left negative
    std::atomic<int> m_dy;              // down positive, up negative
    std::atomic<unsigned> m_buttons;    // bit 0 left, bit 1 right

    unsigned m_last = 0;                // last word read
    unsigned m_reads = 0;

    static void add_pending(std::atomic<int> &axis, int delta);
    static int take(std::atomic<int> &axis);
    static unsigned compose(int dx, int dy, unsigned buttons);
    unsigned read_word();

public:
    UKNCMouse(InterfaceManager *im, EmulatorConfigDevice *cd);
    emulator::Result load_config(SystemData *sd) override;
    void reset(bool cold) override;

    unsigned get_value(unsigned address) override;
    unsigned get_direct(unsigned address) override;
    unsigned int get_value_word(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force = false) override;
    unsigned int route(unsigned int address, unsigned int mode) override;

    DeviceOptions get_device_options() override;
    void set_device_option(unsigned option_id, unsigned value_id) override;
    ConfigFields get_config_fields() override { return { mouse_switch_field() }; }

    void move(int dx, int dy, int buttons) override;
    bool mouse_plugged() const override { return m_on; }
    bool mouse_used() const override { return m_used; }

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
};

ComputerDevice * create_uknc_mouse(InterfaceManager *im, EmulatorConfigDevice *cd);
