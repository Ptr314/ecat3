// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Арго ФВ-6511 keyboard column selection via address lines

#pragma once

#include "emulator/core.h"

// Арго polls with IN A,(C) and C = $A1. The upper port
// address bits select a column and the lower bits decode
// the port. A standard scan-keyboard handles the 11-column
// by 8-row active-low matrix. This device extracts the
// column from the address and returns the rows to the CPU.
//
// The mapper decodes byte port addresses as on the board.
// The CPU supplies high bits directly from ~io_address to ~port.
// Reading drives ~scan and returns ~rows within the same
// access because interface propagation is synchronous.
class ArgoKeyboard: public AddressableDevice
{
private:
    Interface i_port;               // Full port address
    Interface i_scan;               // Column number to keyboard ~scan
    Interface i_rows;               // Active-low matrix response

public:
    ArgoKeyboard(InterfaceManager *im, EmulatorConfigDevice *cd);

    unsigned int get_value(unsigned int address) override;
    // Dump and LOG reads must leave column selection unchanged
    // so inspecting the port cannot alter machine state.
    unsigned int get_direct(unsigned int address) override;
    void set_value(unsigned int address, unsigned int value, bool force=false) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
};

ComputerDevice * create_argo_keyboard(InterfaceManager *im, EmulatorConfigDevice *cd);
