// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: 4 KiB memory segments of the BK expansion boards

#pragma once

namespace BKMemory {
    const unsigned int SEGMENT_BYTES = 4096;

    // Non-negative read sources are physical RAM segment numbers.
    const int NONE = -1;
    const int ROM = -2;

    // The board selects the segment, the low address lines pass through.
    inline unsigned int address(unsigned int segment, unsigned int offset)
    {
        return segment * SEGMENT_BYTES + offset % SEGMENT_BYTES;
    }
}
