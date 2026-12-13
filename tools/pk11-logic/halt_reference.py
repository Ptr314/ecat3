#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 OpenAI <support@openai.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Independent P2 feedback/strobe vectors for S05, without JED or emulator code.

from pathlib import Path
from logic import Network, parse_document

ROOT = Path(__file__).resolve().parents[2]
CHIP = parse_document((ROOT/'docs/dev/souz-neon-logic.md').read_text(encoding='utf-8'))['P2']


def pins(address=0, sync=False, write=False, ram=False, user=True, ioint=False, pc2=True):
    # MMRA2/MMRA4 are forced low by P2 in a virtual access. At HR0/HR1
    # the address bits select those same zeros, including either A1 value.
    return {'IOINT': int(ioint), '~RAM_SEL': int(not ram), '~SYNC': int(not sync),
            '~DOUT': int(not write), '~PG7': int(not sync or address < 0o160000),
            'IHLT': int(pc2), 'MMBANK': int(user), 'A11': (address>>11)&1,
            'A12': (address>>12)&1, 'PHA14/&O1612XX': int(not 0o161200 <= address <= 0o161277),
            'MMRA4': 0, 'MMRA2': 0}


def ef(n): return n.levels['EF0'] | (n.levels['EF1'] << 1)


def check():
    cases = 0
    # All EF/INT/PC2/raw combinations are evaluated from the actual term
    # matrix. Pins 13/14 are feedback inputs for output 19 in this static test.
    for flags in range(4):
        for irq in range(2):
            for pc2 in range(2):
                for raw in range(2):
                    p = {i: 0 for i in CHIP.pins}
                    p.update({1:irq,5:1-raw,6:pc2,8:raw,9:raw,13:flags>>1,14:flags&1})
                    o=CHIP.outputs[19]
                    actual=o.expression.value(p,'P2') ^ o.inverted
                    assert actual == int(not (flags!=3 or irq or not pc2 or raw)), (flags,irq,pc2,raw)
                    cases += 1
    n = Network([CHIP],pins())
    assert ef(n)==3
    time=0

    def drive(p, expected):
        nonlocal time
        time+=1; n.drive(time,p)
        assert ef(n)==expected,(time,expected,ef(n))

    for write in (False,True):
        # Full word or odd-byte SYNC: A0 is a latch input outside P2;
        # the same terms apply to both. DOUT alone adds EF1 to EF0.
        for address in (0o177560,0o177567):
            drive(pins(address,True,False,True),2)
            if write: drive(pins(address,True,True,True),0)
            drive(pins(),0 if write else 2)
            # Reading either HR cannot clear a latch; writing only one can.
            for hr in (0o161200,0o161202):
                drive(pins(hr,True,False,False,False),0 if write else 2)
                drive(pins(),0 if write else 2)
            drive(pins(0o161200,True,True,False,False),3)
            drive(pins(),3)
            cases += 1
    # Upper 64 bytes request raw HALT but have no RAM reply and never acquire EF.
    drive(pins(0o177700,True,False,False),3)
    assert n.levels['~HALT']==0
    drive(pins(),3); assert n.levels['~HALT']==1
    # A HALT read has no MMBANK term. Neither EF pin changes.
    drive(pins(0o177560,True,False,True,False),3); drive(pins(),3)
    print(f'P2: {cases} independent truth/feedback vectors; HR reads/one-HR clear, odd byte, DIN/DOUT, no-reply raw pulse, HALT map: passed')


if __name__ == '__main__': check()
