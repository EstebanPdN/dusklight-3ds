#!/usr/bin/env python3
"""Host test of the shader build gate (Tools/3ds/check_pica_shader.py with
Tools/3ds/pica_shader_paths.py).

Each case assembles a small DVLB by hand (no picasso) whose flow carries one
console hazard the structural walk of Alpha 21 could not see, and checks that
the gate names it; a clean program next to it must pass. Then every .shbin of
a build folder (default: the workspace's obj/, if built) must pass, so a gate
that fires on the shipped shaders is caught here and not by the build.

Cases: clean; output written twice; output never written; MOVA pair across a
return (no two MOVA words adjacent in the code); MOVA pair over a loop's way
back; two blocks ending on one instruction; call stack five deep; a path that
runs past the code; a loop body run twice writes its output twice; a bool
fixed by --bools takes one arm only.

usage: test_pica_shader_paths.py [--shbin-dir DIR]
"""
import argparse
import os
import struct
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import check_pica_shader  # noqa: E402
import pica_shader_paths  # noqa: E402

DESC_XYZW = 0xf | (0x1b << 5) | (0x1b << 14)  # mask xyzw, identity swizzles


def op(code, dest=0, src1=0x10, desc=0):
    return code << 26 | dest << 21 | src1 << 12 | desc


def mov(dest, src1=0x10):
    return op(0x13, dest, src1)


def mova():
    return op(0x12, 0, 0x10)


def flow(code, dst, num, cond_or_id=0):
    return code << 26 | cond_or_id << 22 | dst << 10 | num


END, NOP = 0x22 << 26, 0x21 << 26


def dvlb(code, entry=0, outputs=(0,)):
    """One program at `entry`; output registers `outputs`, all four components."""
    descs = [DESC_XYZW]
    dvlp_size = 0x28
    code_offset = dvlp_size
    desc_offset = code_offset + 4 * len(code)
    dvlp = bytearray(b'DVLP' + bytes(4))
    dvlp += struct.pack('<IIII', code_offset, len(code), desc_offset, len(descs))
    dvlp += bytes(dvlp_size - len(dvlp))
    dvlp += struct.pack('<%dI' % len(code), *code)
    for d in descs:
        dvlp += struct.pack('<II', d, 0)
    dvle_size = 0x40
    out_offset = dvle_size
    dvle = bytearray(b'DVLE' + bytes(4))
    dvle += struct.pack('<II', entry, len(code))
    dvle += bytes(0x18 - len(dvle)) + struct.pack('<II', out_offset, 0)        # no constants
    dvle += bytes(0x28 - len(dvle)) + struct.pack('<II', out_offset, len(outputs))
    dvle += struct.pack('<II', out_offset, 0) + struct.pack('<II', out_offset, 0)
    dvle += bytes(dvle_size - len(dvle))
    for register in outputs:
        dvle += struct.pack('<HHHH', 0, register, 0xf, 0)
    header = 8 + 4
    dvle_at = header + len(dvlp)
    return b'DVLB' + struct.pack('<I', 1) + struct.pack('<I', dvle_at) + bytes(dvlp) + bytes(dvle)


def findings_of(code, **options):
    with tempfile.TemporaryDirectory() as folder:
        path = os.path.join(folder, 'case.shbin')
        Path(path).write_bytes(dvlb(code))
        try:
            gate = check_pica_shader.check(path)
        except ValueError as error:  # what check_pica_shader.main reports as "cannot analyse"
            gate = ['cannot analyse: %s' % error]
        paths, _ = pica_shader_paths.check(path, **options)
        return gate, paths


CASES = {
    # name: (code, expected words in some finding, or None for no finding)
    'clean': ([mov(0), END], None),
    'written-twice': ([mov(0), mov(0), END], 'more than once'),
    'never-written': ([NOP, END], 'not written'),
    # 0 call 4 (routine 4..4) / 1 mova / 2 mov o0 / 3 end / 4 mova
    'mova-across-return': ([flow(0x24, 4, 1), mova(), mov(0), END, mova()], 'MOVA'),
    # 0 loop body 1..1 (the body is one MOVA) / 2 mov o0 / 3 end
    'mova-loop-back': ([flow(0x29, 1, 0), mova(), mov(0), END], 'MOVA'),
    # 0 ifu b0 then 1..3 / 1 ifc then 2..3 (both end at 4) / 2 nop / 3 nop / 4 mov o0 / 5 end
    'same-end': ([flow(0x27, 4, 0), flow(0x28, 4, 0), NOP, NOP, mov(0), END], 'same instruction'),
    # 0 call 3 / 1 mov o0 / 2 end / 3 call 5 / 4 nop / 5 call 7 / 6 nop / 7 call 9 / 8 nop / 9 call 11 / 10 nop / 11 nop
    'call-depth-5': ([flow(0x24, 3, 2), mov(0), END, flow(0x24, 5, 2), NOP, flow(0x24, 7, 2), NOP,
                      flow(0x24, 9, 2), NOP, flow(0x24, 11, 1), NOP, NOP], 'call stack 5 deep'),
    'runs-past-code': ([mov(0), NOP], 'runs past the code'),
    # 0 loop body 1..1 writes o0 / 2 end: twice when the loop repeats
    'loop-writes-twice': ([flow(0x29, 1, 0), mov(0), END], 'more than once'),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--shbin-dir', type=Path, default=HERE.parents[1] / 'obj')
    args = parser.parse_args()
    failed = 0
    for name, (code, expected) in CASES.items():
        gate, paths = findings_of(code)
        text = ' | '.join(gate + paths)
        ok = (not gate and not paths) if expected is None else expected in text
        print('%-20s %s  %s' % (name, 'ok' if ok else 'FAILED', text or '(no finding)'))
        failed += not ok
    # The gate fires through check_pica_shader.check (what the build runs), not only through the new module.
    gate, _ = findings_of(CASES['mova-across-return'][0])
    if not any('MOVA' in g for g in gate):
        print('check_pica_shader.check does not report the path findings: FAILED'); failed += 1
    # A loop with a known count of one writes once; a bool fixed true or false takes one arm.
    _, once = findings_of(CASES['loop-writes-twice'][0], int_uniforms=[(0, 0, 0, 0)] * 4)
    print('%-20s %s' % ('loop-count-one', 'ok' if not once else 'FAILED %s' % once)); failed += bool(once)
    # 0 ifu b0 then 1..1 else 2..2 / 1 mov o0 / 2 nop / 3 end: o0 unwritten only when b0 is false
    arm = [flow(0x27, 2, 1), mov(0), NOP, END]
    _, either = findings_of(arm)
    _, true_arm = findings_of(arm, bools=1)
    _, false_arm = findings_of(arm, bools=0)
    ok = any('not written' in f for f in either) and not true_arm and any('not written' in f for f in false_arm)
    print('%-20s %s' % ('bool-fixed', 'ok' if ok else 'FAILED %s / %s / %s' % (either, true_arm, false_arm))); failed += not ok
    shipped = sorted(args.shbin_dir.glob('*.shbin')) if args.shbin_dir.is_dir() else []
    for path in shipped:
        gate = check_pica_shader.check(str(path))
        print('%-20s %s  %s' % (path.name, 'ok' if not gate else 'FAILED', ' | '.join(gate)))
        failed += bool(gate)
    print('shipped shaders checked: %d (%s)' % (len(shipped), args.shbin_dir))
    print('status:', 'pass' if not failed else 'fail (%d)' % failed)
    return 1 if failed else 0


if __name__ == '__main__':
    raise SystemExit(main())
