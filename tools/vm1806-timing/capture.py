# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
# Part of the eCat3 project: https://github.com/Ptr314/ecat3
# Description: Record VM1806 microsteps and Wishbone transfers with the external tbw bench.

import argparse
import struct
import subprocess
from pathlib import Path

from forms import CASES, SETTINGS

EXTRA = {
    16: 'breg pc2',
    4: 'pace x_dly gap since',
    1: ('fl_last direct1 br_slow go wr1 wr2 pf_go pf_end adr_wr adr_x adr_alu '
        'x_start x_rd x_wr x_ahead x_data q_wa buf_ok bir_stb end_now pli_ack no_irq evnt_rq'),
}
PORTS = 'pc ir psw cpc ia ix ri mcs irs stb we sel adr dato dati ack istb iack evnt'


def build(cpu, out):
    sim = cpu / 'sim/cpu11'
    core = sim / 'core_vm1806.v'
    src = (cpu / 'src1806/vm1806.v').read_text(encoding='utf8')
    plm = (cpu / 'out/vm1806_plm.v').read_text(encoding='utf8')
    if core.read_text(encoding='utf8') != src + plm:
        raise ValueError('core_vm1806.v does not match the source and PLM')
    top = (sim / 'top.v').read_text(encoding='utf8')
    fields = PORTS.split()
    for width, names in EXTRA.items():
        top = top.replace('module top(', f'module top(output [{width-1}:0] {names.replace(" ", ", ")}, ')
        for name in names.split():
            fields.append(name)
            top = top.replace('endmodule', f'assign {name} = u.{name};\nendmodule')
    (out / 'top.v').write_text(top, encoding='utf8')

    # Sample the outputs after eval at n, along with the reply for edge n+1.
    tb = (sim / 'tbw.cpp').read_text(encoding='utf8')
    start = tb.index('    if (show && t.stb')
    end = tb.index('    bool ia =', start)
    args = ', '.join('t.' + name for name in fields)
    tb = tb[:start] + (
        '    if (n == 0) puts("n,' + ','.join(fields) + ',reply,data");\n'
        '    printf("%ld' + ',%u' * len(fields) + ',%u,%u\\n", n, ' + args + ', ack, t.we ? t.dato : d);\n'
        '    if (t.irs && !pi && ++k == 10) return 0;\n'
        '    if (k == 5 && getenv("IRQ")) t.evnt = 1;\n'
        '    pi = t.irs;\n'
    ) + tb[end:tb.index('static void rng')]
    # Only the response to the sequential lookahead is perturbed.
    condition = 'dly++ >= (t.we ? mw : mn) && n % per == ph'
    if tb.count(condition) != 1:
        raise ValueError('Unsupported tbw response logic')
    tb = tb.replace(condition, 'dly++ >= (w == 01016 ? mn : t.we ? 0 : 2) && n % per == (w == 01016 ? ph : 0)')
    tb += """
int main(int argc, char **argv) {
    Prog p;
    FILE *f = fopen(argv[1], "rb");
    if (!f || fread(p.m, sizeof p.m, 1, f) != 1) return 2;
    fclose(f);
    return run(p, atoi(argv[3]), atoi(argv[2]), atoi(argv[4]), 0, 1, false) != 0;
}
"""
    (out / 'bench.cpp').write_text(tb, encoding='utf8')
    subprocess.run(['verilator', '--cc', '--exe', '--build', '-j', '6', '-Wno-fatal',
                    '-Wno-lint', '--top-module', 'top', 'top.v', str(core),
                    'bench.cpp'], cwd=out, check=True, timeout=120)


def program(prev, op):
    mem = bytearray(16384)

    def put(address, *words):
        struct.pack_into(f'<{len(words)}H', mem, address, *words)

    put(0, 0o1000, 0o400)
    put(0o100, 0o2000, 0o340)
    put(0o1000, 0o12706, 0o7774, 0o12701, 0o3000, 0o5200, prev, op, 0o5202, *[0o240]*8)
    put(0o2000, 0o5203, *[0o240]*8)
    put(0o3000, 0o1234)
    return mem


def main():
    parser = argparse.ArgumentParser(description='Capture short VM1806 traces with Verilator')
    parser.add_argument('cpu', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir()
    build(args.cpu.resolve(), out)
    for name, (prev, op, irq) in CASES.items():
        batch = out / (name + '.bin')
        batch.write_bytes(program(prev, op))
        for period, phase, r in SETTINGS:
            cmd = [str(out / 'obj_dir/Vtop'), str(batch), str(period), str(phase), str(r)]
            env = {'IRQ': '1'} if irq else {}
            data = subprocess.check_output(cmd, env=env, timeout=5)
            (out / f'{name}-{period}-{phase}-{r}.csv').write_bytes(data)


if __name__ == '__main__':
    main()
