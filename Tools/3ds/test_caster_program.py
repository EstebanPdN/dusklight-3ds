#!/usr/bin/env python3
"""The model-shadow caster program reads no scene state (I-PICA-9, protocol item P23).

Console run of Alpha 4: the first model-shadow pass drawn with the
multi-texture program stopped the PICA (it read normal, flag and texture rows
the pass never uploads). Since Alpha 5 casters run gx_caster.v.pica. This
runner (needs devkitPro's picasso, no devkitARM):
1. assembles gx_caster.v.pica as the build does and runs the build gate
   check_pica_shader.py on it (every output component written once);
2. decodes the code: no flow control but END, so one path, run below;
3. executes it (pica_vertex_interp.py) on random vertices (fixed seed): the
   outputs depend only on v0.xyz, v4.x, u[6..9] and the three rows
   u[v4.x .. v4.x+2] the pass uploads (runCasterPass in gx_pica.cpp): every
   other uniform row and input is filled twice, the second time with NaN,
   infinities and noise, and every output bit must stay; colour (1,1,1,1),
   texture coordinates zero; the position is P (M (v0, 1));
4. negative control: the same check on the general multi-texture program
   (gx_rigid_mt.v.pica) must find outputs that depend on other rows.
What the pass does with the texture units, the combiner and its command
lists is code in gx_pica.cpp (runCasterPass) a host cannot run; whether the
PICA stops is console only.

    python3 -I Tools/3ds/test_caster_program.py [--vertices N]
"""
import argparse
import json
import math
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / 'Source/platforms/3ds'
sys.path.insert(0, str(Path(__file__).resolve().parent))
import pica_vertex_interp as pica  # noqa: E402

FLOW = set(range(0x20, 0x2e)) - {0x21, 0x22}  # flow control opcodes other than NOP and END
NOISE = (math.nan, math.inf, -math.inf, 1e30, -1e30, 0.0, -0.0)


def assemble(work, sources, name):
    picasso = Path(os.environ.get('DEVKITPRO', str(Path.home() / 'devkitpro'))) / 'tools/bin/picasso'
    out = Path(work) / name
    subprocess.run([str(picasso), '-o', str(out), *map(str, sources)], check=True, timeout=60)
    gate = subprocess.run([sys.executable, '-I', str(ROOT / 'Tools/3ds/check_pica_shader.py'), str(out)],
                          capture_output=True, text=True)
    return out, gate


def scene(rng, allowed, noisy):
    rows = []
    for r in range(96):
        if r in allowed:
            rows.append(None)
        elif noisy:
            rows.append([rng.choice(NOISE) if rng.random() < 0.5 else rng.uniform(-1e4, 1e4) for _ in range(4)])
        else:
            rows.append([rng.uniform(-2, 2) for _ in range(4)])
    return rows


def depends(shbin, program, rng, vertices, lights=False):
    """Vertices whose outputs change when rows and inputs outside the caster's set change."""
    changed = checked = 0
    worst = 0.0
    for _ in range(vertices):
        m = rng.randrange(0, 91)
        allowed = {6, 7, 8, 9, m, m + 1, m + 2}
        base = {r: [rng.uniform(-1.5, 1.5) for _ in range(3)] + [rng.uniform(-500, 500)] for r in (m, m + 1, m + 2)}
        base[6] = [rng.uniform(0.5, 1.5), 0, rng.uniform(-0.1, 0.1), 0]
        base[7] = [0, rng.uniform(0.5, 1.5), rng.uniform(-0.1, 0.1), 0]
        base[8] = [0, 0, 0, -0.5]
        base[9] = [0, 0, 0, 1]
        position = [rng.uniform(-300, 300) for _ in range(3)] + [rng.choice((1.0, 0.0, 7.0))]
        matrix = [float(m), float(rng.randrange(0, 91)), rng.uniform(-9, 9), rng.uniform(-9, 9)]
        results = []
        for noisy in (False, True):
            rows = [base[r] if r in allowed else row for r, row in enumerate(scene(rng, allowed, noisy))]
            inputs = [[rng.choice(NOISE) if noisy else rng.uniform(-2, 2) for _ in range(4)] for _ in range(16)]
            inputs[0] = list(position[:3]) + [rng.choice(NOISE) if noisy else rng.uniform(-2, 2)]
            # v4.y: the multi-texture program's normal row (MOVA needs a finite
            # value there); the caster reads only v4.x.
            inputs[4] = list(matrix[:1]) + [float(rng.randrange(0, 91)) if lights else rng.choice(NOISE) if noisy else 3.0] + \
                [rng.choice(NOISE) if noisy else 3.0 for _ in range(2)]
            ints = ((rng.randrange(0, 8), 0, 4, 0),) + ((0, 0, 0, 0),) * 3
            results.append(pica.run(shbin, program, inputs, rows, ints=ints, bools=rng.randrange(0, 1 << 16) if noisy else 0).outputs)
        checked += 1
        a, b = results
        if set(a) != set(b) or any(pica.bits(x) != pica.bits(y) for r in a for x, y in zip(a[r], b[r])):
            changed += 1
            continue
        if not lights:
            # P (M (v0, 1)) in double, against the program's float32 result,
            # relative to the size of the terms summed (float32 rounding).
            view = [sum(base[m + r][c] * position[c] for c in range(3)) + base[m + r][3] for r in range(3)] + [1.0]
            size = max(sum(abs(base[m + r][c] * position[c]) for c in range(3)) + abs(base[m + r][3]) for r in range(3))
            clip = [sum(base[6 + r][c] * view[c] for c in range(4)) for r in range(4)]
            for c in range(4):
                scale = 1 + sum(abs(base[6 + c][k]) for k in range(4)) * size
                worst = max(worst, abs(a[0][c] - clip[c]) / scale)
    return changed, checked, worst


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--vertices', type=int, default=4000)
    parser.add_argument('--seed', type=int, default=1209)
    args = parser.parse_args()
    picasso = Path(os.environ.get('DEVKITPRO', str(Path.home() / 'devkitpro'))) / 'tools/bin/picasso'
    if not picasso.is_file():
        print(json.dumps({'status': 'fail', 'origin': 'not run', 'output': ['needs devkitPro picasso at %s' % picasso]}, indent=2))
        return 1
    output, failures = [], 0
    work = tempfile.mkdtemp(prefix='caster-program-')
    try:
        path, gate = assemble(work, [NATIVE / 'gx_caster.v.pica'], 'gx_caster.shbin')
        if gate.returncode:
            failures += 1
            output.append('COUNTEREXAMPLE output rule: ' + (gate.stdout + gate.stderr).strip())
        shbin = pica.Shbin(str(path))
        program = shbin.programs[0]
        flow = [i for i, w in enumerate(shbin.code[program.entry:program.end]) if (w >> 26) in FLOW]
        if flow:
            failures += 1
            output.append('COUNTEREXAMPLE flow control at words %s: more than one path' % flow)
        rng = random.Random(args.seed)
        changed, checked, worst = depends(shbin, program, rng, args.vertices)
        # Constant outputs: colour (1,1,1,1), coordinates zero.
        sample = pica.run(shbin, program, [[0.0] * 4 for _ in range(16)], [[0.0] * 4 for _ in range(96)]).outputs
        names = {name: register for name, register, _mask in program.outputs}
        constant = sample[names['color']] == [1.0] * 4 and sample[names['texcoord1']] == [0.0] * 4 and \
            sample[names['texcoord2']] == [0.0] * 4 and sample[names['texcoord0']][:2] == [0.0, 0.0]
        if changed or worst > 1e-5 or not constant:
            failures += 1
            output.append('COUNTEREXAMPLE seed=%d: %d of %d vertices depend on other state, position error %.2e, '
                          'constant outputs %s' % (args.seed, changed, checked, worst, 'ok' if constant else 'wrong'))
        # Negative control: the general multi-texture program.
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import test_vertex_variants as variants  # noqa: E402
        mt, _ = assemble(work, variants.program_files(), 'gx_rigid_mt.shbin')
        mt_bin = pica.Shbin(str(mt))
        control, control_checked, _ = depends(mt_bin, mt_bin.programs[0], random.Random(args.seed), 200, lights=True)
        if not control:
            failures += 1
            output.append('COUNTEREXAMPLE negative control: the multi-texture program showed no dependence on other rows')
        output.append('caster program: %d words, %d programs, output rule %s, flow control %d, %d vertices with every other '
                      'row and input changed (NaN, infinities, noise): %d outputs changed, position error %.2e, '
                      'control (multi-texture program) changed %d of %d, failures=%d' %
                      (program.end - program.entry, len(shbin.programs), 'ok' if not gate.returncode else 'FAILED',
                       len(flow), checked, changed, worst, control, control_checked, failures))
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print(json.dumps({'status': 'pass' if not failures else 'fail',
                      'origin': 'host execution of the assembled program (float32 interpreter)', 'output': output}, indent=2))
    return 1 if failures else 0


if __name__ == '__main__':
    raise SystemExit(main())
