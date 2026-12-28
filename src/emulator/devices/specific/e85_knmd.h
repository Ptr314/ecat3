// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Электроника МС 0585 hard disk controller (board 3.858.232, ТО5)

#pragma once

#include "emulator/devices/common/dw_controller.h"

// The Э-85 КМ1818ВМ01 firmware has no known dump. DWController
// models the ТО5 registers and operations shared with ДВК КЗД
// running the same firmware. Here CTI slot one spans 174000-174177.
// Address bits 1-3 select the register and bit 4 selects РСНУ,
// the sole responder during operations (§4.6.1). ЗОА drives
// slot line A (vector 300), ЗОБ line B (304). The am9519 masks
// interrupts externally. The controller has no enable bit.
//
// Xhomer-style flat sectors at ((cylinder * heads + head) *
// sectors + sector) * 512 with zero-based sectors. Omit physical
// interleave and service bytes. Known DEC Pro image sizes
// imply geometry. A short blank image grows to configured size.
class E85Knmd: public DWController
{
private:
    Interface i_irqa;
    Interface i_irqb;

protected:
    bool geometry_ok() const override;
    bool known_geometry(uint64_t size, unsigned int &heads, unsigned int &cylinders, unsigned int &sectors) const override;
    unsigned int reg_of(unsigned int address) const override;
    void request_changed(unsigned int request, bool up) override;
    void bus_init() override;

public:
    E85Knmd(InterfaceManager *im, EmulatorConfigDevice *cd);

    emulator::Result load_config(SystemData *sd) override;
};

ComputerDevice * create_e85_knmd(InterfaceManager *im, EmulatorConfigDevice *cd);
