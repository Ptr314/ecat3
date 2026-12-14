// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11/16 D25 sensor keyboard controller, startup and sensor RAM.

#pragma once

#include "emulator/core.h"

ComputerDevice *create_pk11_d25(InterfaceManager *im, EmulatorConfigDevice *cd);
