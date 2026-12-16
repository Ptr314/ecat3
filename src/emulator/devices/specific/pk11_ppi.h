// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11 D26, D22 printer control and D27 data latch.

#pragma once

#include "emulator/core.h"

ComputerDevice *create_pk11_ppi(InterfaceManager *im, EmulatorConfigDevice *cd);
