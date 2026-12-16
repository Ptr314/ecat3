// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Intel 8279 keyboard/display controller, sensor RAM subset.

#pragma once

#include "emulator/core.h"

ComputerDevice *create_i8279(InterfaceManager *im, EmulatorConfigDevice *cd);
