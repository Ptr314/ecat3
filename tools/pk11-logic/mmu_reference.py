#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Independent P1/P3 and V4/VA/V5 pin oracle for the S04 C++ checks.

import argparse
from pathlib import Path
from check import CHIPS, address_network, address_block
from logic import Network

ROOT = Path(__file__).resolve().parents[2]
TARGET = ROOT / 'src/headless/pk11_mmu_vectors.h'


def write_enable(mode, data, byte, odd):
    # Actual stable DOUT phase: ~X2=0, ~X3=1. Not a bus timing model.
    inputs = {'~Y4': 0, 'V8-13': 0, 'PF_VN0': 0, 'PF_VN1': 0,
              '~X5-250KHZ': 0, '~X4-500KHZ': 0,
              'MMWM4B': (mode >> 1) & 1, 'MMWM2B': mode & 1,
              '~DOUT': 0, '~X1-4MHZ': 0, 'PF_VD0': 0, 'PF_VD1': 0,
              '~X3-1MHZ': 1, '~X2-2MHZ': 0, 'PF_PB': 0,
              'X0-8MHZ': 0, 'VSYNC': 0, '~WTBT': int(not byte), 'A00': odd}
    inputs.update({'AD%02d' % bit: (data >> bit) & 1 for bit in range(16)})
    net = Network([CHIPS['V4'], CHIPS['VA'], CHIPS['V5']], inputs,
                  {('V4', p): 0 for p, o in CHIPS['V4'].outputs.items() if o.registered})
    pins = (11, 10, 18, 12, 17, 13, 15, 16)
    levels = net.pins(CHIPS['V5'])
    return sum((3 << (2 * i)) for i, pin in enumerate(pins) if levels[pin] == 0)


def render():
    blocks = []
    for base in range(1024):
        for half in range(2):
            net = address_network(base, 0x8000 | (half << 12))
            blocks.append(address_block(net))
    assert blocks[-1] == 0x200
    enable = [[[write_enable(m, d << (lane * 8), True, lane)
                for d in range(256)] for lane in range(2)] for m in range(4)]
    # Manual vectors are independent of both the pins and the C++ tables.
    for m, expected in enumerate((0x04, 0xA7, 0xA4, 0xA4)):
        mask = enable[m][0][4]
        assert ((0xAB & ~mask) | (4 & mask)) == expected
    for m in range(4):
        for data in (0, 0xFFFF, 0x0400, 0x0004, 0xA504, 0x8001):
            assert write_enable(m, data, False, 0) == (enable[m][0][data & 255] | enable[m][1][data >> 8])
    lines = ['// SPDX-License-Identifier: GPL-3.0-or-later',
             '// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>',
             '// Part of the eCat3 project: https://github.com/Ptr314/ecat3',
             '// Description: Test-only pin vectors; reproduce with mmu_reference.py.',
             '// Generated from P1/P3 and V4/VA/V5, never included by the core.',
             '#pragma once', '#include <cstdint>', 'namespace pk11_mmu_vectors {',
             'static const uint16_t blocks[2048] = {']

    def rows(values):
        return ['    ' + ', '.join('0x%04X' % v for v in values[i:i+16]) + ','
                for i in range(0, len(values), 16)]

    lines += rows(blocks) + ['};', 'static const uint16_t enabled[4][2][256] = {']
    for mode in enable:
        lines += ['  {']
        for lane in mode:
            lines += ['   {'] + rows(lane) + ['   },']
        lines += ['  },']
    lines += ['};', '}', '']
    return '\n'.join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true', help='verify the checked-in vectors')
    args = parser.parse_args()
    result = render()
    if args.check:
        if TARGET.read_text(encoding='utf-8') != result:
            raise SystemExit('PK-11 MMU reference mismatch: ' + str(TARGET))
    else:
        TARGET.write_bytes(result.encode('utf-8'))
    print('P1/P3: 2048 blocks; V4/VA/V5: 2048 byte WE vectors and 24 word vectors; manual 4 modes: passed')


if __name__ == '__main__':
    main()
