// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Deliver elapsed CPU clocks to observers before synchronous line changes.

#pragma once

#include "emulator/core.h"

// Consumers opt out of DeviceManager's regular clock list in load_config.
// A sink observes constant levels throughout each interval, including the
// tail after the last edge. The source runs even without any sinks.
class ClockFeed : public ComputerDevice
{
    std::vector<ComputerDevice*> observers;
protected:
    ClockFeed(InterfaceManager *im, EmulatorConfigDevice *cd) : ComputerDevice(im, cd) {
        m_clocked = true;
    }
    void elapsed(unsigned clocks) {
        for (auto observer : observers) observer->clock(clocks);
    }
public:
    bool subscribe(ComputerDevice *observer) {
        if (!cpu || cpu != observer->get_clock_source() || !observer->clock_ratio_one()) return false;
        observers.push_back(observer);
        return true;
    }
};
