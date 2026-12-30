# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Extract and replay VM1806 timing forms from instrumented Wishbone traces.

import argparse
import csv
import json
from pathlib import Path
from types import SimpleNamespace

# Previous opcode, opcode under test, EVNT at issue. HALT, P=0, SEL=0.
NOP, MOV, CMP, STORE, ADD, BR = 0o240, 0o10000, 0o20011, 0o10011, 0o60011, 0o401
CASES = {
    'nop': (NOP, NOP, False),
    'mov': (NOP, MOV, False),
    'read': (NOP, CMP, False),
    'write': (NOP, STORE, False),
    'datio': (NOP, ADD, False),
    'br': (NOP, BR, False),
    'flags': (MOV, BR, False),
    'direct': (0o400, BR, False),
    'evnt': (NOP, NOP, True),
    'irq': (NOP, ADD, True),
}
# Period, phase and minimum delay for the lookahead. Other addresses keep
# phase 0 and the default tbw minima (2 for reads, 0 for writes).
SETTINGS = [(8, p, 2) for p in range(8)] + [(8, 0, r) for r in (3, 4, 5)] + [(1, 0, 2)]

# Only these representatives have been probed. Do not fill neighbouring
# opcode classes or infer the rest of an addressing mode from a single row.
KEY = {NOP: 'F2_CC_CLEAR', MOV: 'F2_DOUBLE+0', CMP: 'F2_DOUBLE+258',
       STORE: 'F2_DOUBLE+2', ADD: 'F2_DOUBLE+1282', BR: 'F2_BR_TAKEN'}
BUS_FIELDS = ('role', 'source', 'address', 'x_dly', 'stb', 'reply', 'ack')


def predict(op, interrupt, entry, setting):
    """Predict offsets from rising irs. No observed events after issue are inputs."""
    period, phase, delay = setting
    ack = entry['opcode_ack']
    transfers = []

    def cycle(role, address, source, dly, write=False):
        nonlocal ack
        # Rows are sampled AFTER the edge. At the ACK row since is
        # already 1, but gap is still 9. DATIO reuses the read address.
        if source == 'held':
            stb = ack + 5
        else:
            stb = max(address + 1 + dly, ack + (9 if write else 3))
        minimum, slot = (delay, phase) if not transfers else (0 if write else 2, 0)
        earliest = stb + minimum
        reply = earliest + (slot - entry['n'] - earliest) % period
        ack = reply + 1
        transfers.append((role, source, address, dly, stb, reply, ack))
        return ack

    seq = cycle('discard' if interrupt or op == BR else 'opcode',
                entry['lookahead'], 'PC2', 1)
    go = [1]
    if op == BR:
        branch = 1 + (6 if entry['fl_last'] or entry['direct1'] else 8)
        go.extend([branch, max(branch + 2, seq)])
        target = cycle('target', branch + 1, 'X', 2)
        pf = max(branch + 3, seq + 2)
        issue = target + 1
    else:
        if op != MOV:
            go.append(5)
        if op == STORE:
            go.append(max(9, seq))
            cycle('write', 6, 'X', 7, True)
        if op in (CMP, ADD):
            read = cycle('read' if op == CMP else 'modify', 6, 'X', 2)
            go.append(max(9, read))
            if op == ADD:
                cycle('writeback', None, 'held', None, True)
        pf = go[-1] + 2
        issue = max(pf, seq) + 1

    if interrupt:
        # EVNT wins the poll. The sequential word has already been
        # requested. The next live opcode will be the handler's.
        start = max(go[-1] + 6, ack + 2)
        go.extend([go[-1] + 2, start, start + 4, start + 8, start + 12])
        saved = cycle('push_psw', start + 6, 'ALU', 8, True)
        cycle('push_pc', start + 14, 'ALU', 8, True)
        resume = max(start + 16, saved)
        pc = cycle('vector_pc', resume + 6, 'ALU', 3)
        psw = cycle('vector_psw', pc + 6, 'ALU', 3)
        go.extend([resume, resume + 4, pc, pc + 4, psw, psw + 8, psw + 12, psw + 14])
        handler = cycle('handler', psw + 13, 'X', 2)
        pf = psw + 15
        issue = handler + 1

    # Include the start of the following form to expose outstanding writes.
    cycle('next', pf, 'PC2', 1)
    return go, transfers, issue


def expect(label, actual, wanted):
    if actual != wanted:
        raise ValueError(f'{label}: got {actual}, expected {wanted}')


def check_words(op, interrupt, bus):
    # The two markers (INC R2, INC R3) distinguish a discarded word
    # from the branch target and the first instruction at the handler.
    words = [('H', 'R', 0o1016, 0o5202)]
    if op in (CMP, ADD):
        words.append(('H', 'R', 0o3000, 0o1234))
    if op in (STORE, ADD):
        words.append(('H', 'W', 0o3000, 1 if op == STORE else 0o1235))
    if interrupt:
        words.extend([('U', 'W', 0o7772, 0o400), ('U', 'W', 0o7770, 0o1016),
                      ('U', 'R', 0o100, 0o2000), ('U', 'R', 0o102, 0o340),
                      ('U', 'R', 0o2000, 0o5203), ('U', 'R', 0o2002, NOP)])
    else:
        words.append(('H', 'R', 0o1020, NOP))
        if op == BR:
            words.append(('H', 'R', 0o1022, NOP))
    expect('word transfers', [(b['map'], b['direction'], int(b['va'], 8), int(b['data'], 8))
                              for b in bus], words)


def extract(rows, case, setting):
    prev, op, interrupt = case
    edges = [r.n for r in rows if r.irs and not rows[r.n-1].irs]
    expect('issue count', len(edges), 10)
    i, j, k = edges[4:7]
    first = rows[i]
    expect('issue', (rows[edges[3]].breg, first.breg, first.pc, first.psw),
           (prev, op, 0o1016, 0o400))
    expect('entry flags', (first.fl_last, first.direct1), (prev == MOV, prev == 0o400))
    expect('EVNT', (rows[i].evnt, rows[i+1].evnt), (0, interrupt))
    expect('next opcode', (rows[j].breg, rows[j].pc),
           (0o5203, 0o2002) if interrupt else (NOP, 0o1022) if op == BR else (0o5202, 0o1020))
    entry = dict(n=i, opcode_ack=max(r.n for r in rows[:i] if r.ack) - i,
                 lookahead=max(r.n for r in rows[:i] if r.pf_go) - i,
                 fl_last=first.fl_last, direct1=first.direct1)
    go, prediction, issue = predict(op, interrupt, entry, setting)
    body = rows[i:j]
    actual_go = [r.n-i for r in body if r.go]
    expect('go', actual_go, go)
    expect('next irs', j-i, issue)
    expect('poll', [r.no_irq for r in body if r.pli_ack], [0, 1] if interrupt else [1])
    # A new address belongs to one transaction, including both halves
    # of DATIO. The last address is for the following instruction.
    addresses = iter([rows[i + entry['lookahead']]] + [r for r in body if r.adr_wr])
    strobes = [r for r in rows[i:k] if r.stb and not rows[r.n-1].stb]
    expect('strobe count', len(strobes), len(prediction))
    bus = []
    for r, expected in zip(strobes, prediction):
        s = r.n
        while rows[s].stb:
            expect(f'held bus at {s}', (rows[s].adr, rows[s].we, rows[s].sel), (r.adr, r.we, 3))
            s += 1
        expect('reply', [x.n for x in rows[r.n:s] if x.reply], [s-1])
        expect('ack', rows[s].ack, 1)
        va = r.adr & 0xffff
        if r.x_ahead:
            role = 'next' if va != 0o1016 else 'discard' if interrupt or op == BR else 'opcode'
        elif r.we:
            role = 'writeback' if r.x_rd else {0o7772: 'push_psw', 0o7770: 'push_pc'}.get(va, 'write')
        elif r.x_wr:
            role = 'modify'
        elif r.x_data:
            role = {0o100: 'vector_pc', 0o102: 'vector_psw'}.get(va, 'read')
        else:
            role = 'handler' if interrupt else 'target'
        if role == 'writeback':
            source, at, dly = 'held', None, None
        else:
            addr = next(addresses, None)
            if addr is None:
                raise ValueError(f'missing address before {r.n}')
            source = 'PC2' if addr.pf_go else 'X' if addr.adr_x else 'ALU' if addr.adr_alu else '?'
            at, dly = addr.n-i, addr.x_dly
        actual = (role, source, at, dly, r.n-i, s-1-i, s-i)
        expect(f'transfer at {r.n}', actual, expected)
        bus.append(dict(zip(BUS_FIELDS, actual),
                        map='H' if r.adr >> 16 else 'U', va=f'{va:06o}', data=f'{rows[s-1].data:06o}',
                        direction='W' if r.we else 'R'))
    expect('extra address', next(addresses, None), None)
    expect('response count', sum(r.ack for r in rows[i:k]), len(bus))
    check_words(op, interrupt, bus)
    return dict(entry=entry, go=actual_go, bus=bus, next_irs=j-i,
                mcs=[(r.n-i, f'{r.ia:02o}', r.ix, r.ri) for r in body if r.mcs],
                polls=[r.n-i for r in body if r.pli_ack])


def generate(directory):
    forms = {}
    for name, case in CASES.items():
        prev, op, irq = case
        variants = {}
        for setting in SETTINGS:
            key = '-'.join(map(str, setting))
            path = directory / f'{name}-{key}.csv'
            try:
                with path.open(encoding='ascii', newline='') as f:
                    rows = [SimpleNamespace(**{k: int(v) for k, v in row.items()})
                            for row in csv.DictReader(f)]
                for n, row in enumerate(rows):
                    expect('sequence', row.n, n)
                trace = extract(rows, case, setting)
                path_signature = [(a, x, r) for _, a, x, r in trace['mcs']]
                if not variants:
                    baseline = path_signature
                expect('path', path_signature, baseline)
                variants[key] = trace
            except (ValueError, IndexError, AttributeError, TypeError) as error:
                raise ValueError(f'{path}: {error}') from error
        forms[name] = dict(opcode=f'{op:06o}', previous=f'{prev:06o}', form=KEY[op],
                           interrupt='F2_INTERRUPT' if irq else None, variants=variants)
    return dict(unit='CLC', origin='rising irs', forms=forms)


def main():
    parser = argparse.ArgumentParser(description='Extract and verify VM1806 trace forms')
    parser.add_argument('traces', type=Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--output', type=Path)
    mode.add_argument('--check', type=Path)
    args = parser.parse_args()
    try:
        result = generate(args.traces)
        data = (json.dumps(result, indent=2) + '\n').encode('ascii')
        if args.check:
            if data != args.check.read_bytes():
                parser.error(f'{args.check} differs from generated forms')
        else:
            args.output.write_bytes(data)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print(f'{len(CASES)} paths x {len(SETTINGS)} memory settings OK')


if __name__ == '__main__':
    main()
