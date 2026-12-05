#!/usr/bin/env python3
"""P13: the PICA output rule over the whole vertex-program variant space.

Property: for every vertex program the game can bind, and for every value of
the uniforms that steer its flow, every component of every output register
the program declares is written exactly once on every path to END (and the
flow rules of pica_shader_paths.py hold: stack depths, MOVA pairs, block
ends). A program that breaks it stops the console PICA; Azahar runs it.

What the build gate (check_pica_shader.py, run by CMakeLists.txt after every
picasso call) already proves: each .shbin, with every `ifu`/`callu`/`jmpu`
taken both ways and every loop run once or twice. That is a superset of the
real paths for the bools, but a loop runs `count + 1` times on the PICA, and
the count is the int uniform the renderer uploads (gx_pica.cpp
uploadRigidUniforms: IVec_Pack(lights - 1, 0, 4, 0), any value 0..255 as a
u8). This runner removes the approximation:

1. Gate coverage. Every picasso command of Source/platforms/3ds/CMakeLists.txt
   (foreach loops expanded) is followed by the gate on the same file, and only
   the checked file is copied to the output the embed step reads. Every
   .v.pica file under Source/platforms/3ds is assembled by one of them. Every
   DVLB_ParseFile in the platform sources parses an embedded symbol made from
   a gated .shbin, and no source writes shader code or operand descriptors
   itself (the shader-code registers): there are no programs generated at run
   time.
2. The variant space. Each binary is assembled exactly as the build does
   (picasso, same files, same order). For each program (DVLE) of each binary,
   the bool registers its reachable code tests and the int registers its
   loops read are collected; every combination of those bools (2^b) and every
   loop count 0..255 of each int register (256^i) is one variant. Each
   variant is explored exactly (pica_shader_paths.Explorer with the bools and
   counts fixed; `ifc`/`callc`/`jmpc`/`breakc` depend on vertex data and stay
   both ways). The loop's start and increment (y, z) only move aL, which
   only offsets source operands, never an output destination, so they do not
   change which outputs are written.
3. Selection. gx_rigid_mt.shbin must hold exactly gx::vertexVariantCount
   programs (runtime/gx_vertex_variant.hpp; otherwise the runtime falls back
   to the general program only), and the native renderer's six programs
   (variant = rigidFirst + (projected ? 4 : uv ? 2 : 0)) must be six gated
   binaries.
4. Negative controls: a bool arm that writes an output a second time is found
   for exactly the variants with that bool set; a loop body that writes an
   output is found for exactly the counts 1..255; a clean program has no
   finding; a picasso command without the gate is reported as ungated.

usage: test_pica_shader_variants.py      (exit 1 on a counterexample)
"""
import itertools
import os
import re
import struct
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
NATIVE = ROOT / 'Source/platforms/3ds'
sys.path.insert(0, str(HERE))
import check_pica_shader  # noqa: E402
import pica_shader_paths  # noqa: E402
import test_pica_shader_paths as handmade  # noqa: E402

DEVKITPRO = Path(os.environ.get('DEVKITPRO') or next(
    (p for p in (Path.home() / 'devkitpro', Path('/opt/devkitpro')) if p.is_dir()), '/opt/devkitpro'))
BOOL_FLOW = (0x26, 0x27, 0x2d)   # callu, ifu, jmpu: bool register in bits 22-25
LOOP = 0x29                      # loop: int register in bits 22-23
LOOP_COUNTS = range(256)
# The int uniform the renderer uploads for the light loop: (count, start 0, step 4, 0).
RUNTIME_INT = (0, 4, 0)
# The renderer refuses rigid plans with no light or more than eight (gx_pica.cpp: `!rigid.lights||rigid.lights>8`),
# so the counts it uploads are 0..7; the proof above covers 0..255 regardless.
RUNTIME_LOOP_MAX = 7


# --- 1. gate coverage --------------------------------------------------------------------------

def expanded_cmake(text):
    """CMakeLists.txt with each `foreach(var IN ITEMS a b ...)` ... `endforeach()` unrolled."""
    pattern = re.compile(r'foreach\((\w+) IN ITEMS ([^)]*)\)\n(.*?)\nendforeach\(\)', re.S)

    def unroll(match):
        name, items, body = match.group(1), match.group(2).split(), match.group(3)
        return '\n'.join(body.replace('${%s}' % name, item) for item in items)
    return pattern.sub(unroll, text)


def shader_commands(cmake):
    """(output, [sources], gated, copied) for every picasso command."""
    commands = []
    for block in re.findall(r'add_custom_command\((.*?)\n\s*DEPENDS', cmake, re.S):
        lines = [line.strip() for line in re.split(r'\n\s*(?=COMMAND )', block)]
        for n, line in enumerate(lines):
            m = re.match(r'COMMAND "\$\{PICASSO\}" -o "\$\{CMAKE_CURRENT_BINARY_DIR\}/([\w.]+)\.unchecked"(.*)', line, re.S)
            if not m:
                continue
            output = m.group(1)
            sources = re.findall(r'"\$\{CMAKE_CURRENT_SOURCE_DIR\}/([\w/.]+\.v\.pica)"', m.group(2))
            unchecked = '${CMAKE_CURRENT_BINARY_DIR}/%s.unchecked' % output
            rest = lines[n + 1:]
            gated = bool(rest) and rest[0] == 'COMMAND "${DUSK_SHADER_PYTHON}" -I "${DUSK_SHADER_CHECK}" "%s"' % unchecked
            copied = len(rest) > 1 and rest[1] == 'COMMAND "${CMAKE_COMMAND}" -E copy "%s" "${CMAKE_CURRENT_BINARY_DIR}/%s"' % (unchecked, output)
            commands.append((output, sources, gated, copied))
    return commands


def coverage(problems):
    cmake = expanded_cmake((NATIVE / 'CMakeLists.txt').read_text())
    commands = shader_commands(cmake)
    gate_path = re.search(r'DUSK_SHADER_CHECK "\$\{CMAKE_CURRENT_SOURCE_DIR\}/([^"]+)"', cmake)
    if not gate_path or (NATIVE / gate_path.group(1)).resolve() != (HERE / 'check_pica_shader.py'):
        problems.append('CMakeLists.txt: DUSK_SHADER_CHECK is not Tools/3ds/check_pica_shader.py')
    for output, sources, gated, copied in commands:
        if not sources:
            problems.append('%s: picasso command without sources' % output)
        if not gated:
            problems.append('%s: the gate does not run right after picasso on the same file' % output)
        if not copied:
            problems.append('%s: the output is not the copy of the checked file' % output)
    built = {s for _, sources, _, _ in commands for s in sources}
    for path in sorted(NATIVE.rglob('*.v.pica')):
        relative = path.relative_to(NATIVE).as_posix()
        if relative.startswith('tests/'):
            continue
        if relative not in built:
            problems.append('%s: shader source not assembled by any gated picasso command' % relative)
    # Embedded symbols: every embed step reads a gated output.
    gated_outputs = {output for output, _, gated, copied in commands if gated and copied}
    symbols = {}
    for shbin, symbol in re.findall(r'-DINPUT=\$\{CMAKE_CURRENT_BINARY_DIR\}/([\w.]+)"\s*"-DOUTPUT=[^"]*"\s*"?-DSYMBOL=(\w+)', cmake):
        symbols[symbol] = shbin
    for shbin in re.findall(r'-DINPUT=\$\{CMAKE_CURRENT_BINARY_DIR\}/(preview\.shbin)"', cmake):
        symbols['preview_shader'] = shbin            # embed_shader.cmake's default symbol
    for symbol, shbin in symbols.items():
        if shbin.endswith('.shbin') and shbin not in gated_outputs:
            problems.append('embedded %s comes from %s, which is not gated' % (symbol, shbin))
    sources = [p for p in NATIVE.rglob('*') if p.suffix in ('.cpp', '.hpp', '.c', '.h') and 'tests' not in p.relative_to(NATIVE).parts]
    parsed = 0
    for path in sources:
        text = path.read_text(errors='replace')
        for line in text.splitlines():
            code = line.split('//', 1)[0]
            if re.search(r'GPUREG_[VG]SH_(CODETRANSFER|OPDESCS)', code):
                problems.append('%s: writes shader code or operand descriptors itself (a generated program)' % path.relative_to(ROOT))
            if re.search(r'codeData\s*\[[^]]*\]\s*=[^=]|opcdescData\s*\[[^]]*\]\s*=[^=]', code):
                problems.append('%s: patches a parsed shader binary' % path.relative_to(ROOT))
        for call in re.findall(r'DVLB_ParseFile\(([^;]*);', text):
            parsed += 1
            named = set(re.findall(r'\b(\w+_shader)\b', call))
            if 'blobs[i]' in call:   # native/renderer.cpp: the table right above the call
                named = set(re.findall(r'\b(native_\w+_shader)\b', text.split('const unsigned char* blobs[]', 1)[1].split(';', 1)[0]))
            if not named:
                problems.append('%s: DVLB_ParseFile of an unknown buffer: %s' % (path.relative_to(ROOT), call.strip()))
            for symbol in named:
                if symbol not in symbols:
                    problems.append('%s: parses %s, which no gated embed step produces' % (path.relative_to(ROOT), symbol))
    return commands, symbols, parsed


# --- 2. the variant space ----------------------------------------------------------------------

class Recording:
    """The code words, recording which addresses an exploration reads."""

    def __init__(self, code):
        self.code, self.seen = code, set()

    def __len__(self):
        return len(self.code)

    def __getitem__(self, pc):
        self.seen.add(pc)
        return self.code[pc]


def steering(code, descs, program):
    """Bool registers and loop int registers the program's reachable code reads."""
    recording = Recording(code)
    pica_shader_paths.Explorer(recording, descs, program).run()   # every arm, loops once or twice
    bools, ints = set(), set()
    for pc in recording.seen:
        word = code[pc]
        op = word >> 26
        if op in BOOL_FLOW:
            bools.add(word >> 22 & 0xf)
        elif op == LOOP:
            ints.add(word >> 22 & 3)
    return sorted(bools), sorted(ints)


def variants(bools, ints):
    for values in itertools.product((0, 1), repeat=len(bools)):
        mask = sum(v << b for v, b in zip(values, bools))
        for counts in itertools.product(LOOP_COUNTS, repeat=len(ints)):
            uniforms = [(0, 0, 0, 0)] * 4
            for register, count in zip(ints, counts):
                uniforms[register] = (count,) + RUNTIME_INT
            yield mask, uniforms, dict(zip(ints, counts))


def explore_binary(path):
    """Per program: (bools, ints, variant count, [(bools mask, counts, finding)], longest path)."""
    code, descs, programs = pica_shader_paths.load(str(path))
    report = []
    for index, program in enumerate(programs):
        bools, ints = steering(code, descs, program)
        found, count, longest, lit = [], 0, 0, 0
        for mask, uniforms, counts in variants(bools, ints):
            explorer = pica_shader_paths.Explorer(code, descs, program, mask, uniforms)
            steps = explorer.run()
            longest = max(longest, steps)
            if all(c <= RUNTIME_LOOP_MAX for c in counts.values()):
                lit = max(lit, steps)
            count += 1
            for text in sorted(explorer.findings):
                found.append((mask, counts, text))
        report.append({'program': index, 'entry': program['entry'], 'bools': bools, 'ints': ints,
                       'variants': count, 'findings': found, 'longest': longest, 'runtime_longest': lit})
    return report


def assemble(work, output, sources):
    picasso = DEVKITPRO / 'tools/bin/picasso'
    out = work / output
    subprocess.run([str(picasso), '-o', str(out)] + [str(NATIVE / s) for s in sources],
                   check=True, timeout=120, capture_output=True)
    return out


def variant_count_of_runtime(work):
    """gx::vertexVariantCount, compiled from the header the runtime uses."""
    source = work / 'count.cpp'
    source.write_text('#include "runtime/gx_vertex_variant.hpp"\n#include <cstdio>\n'
                      'int main(){std::printf("%u\\n",dusk::native::gx::vertexVariantCount);}\n')
    exe = work / 'count'
    subprocess.run(['clang++', '-std=c++20', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-I' + str(NATIVE),
                    '-I' + str(ROOT / 'Source/extern/aurora/include'), str(source), '-o', str(exe)],
                   check=True, timeout=120, capture_output=True)
    return int(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout)


# --- 4. negative controls ----------------------------------------------------------------------

def control_findings(code):
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / 'control.shbin'
        path.write_bytes(handmade.dvlb(code))
        return explore_binary(path)[0]


def negative_controls(problems):
    flow, mov, END, NOP = handmade.flow, handmade.mov, handmade.END, handmade.NOP
    passed = 0
    # 0 ifu b3: then 1..1 / 1 mov o0 / 2 mov o0 / 3 end: o0 twice exactly when b3 is set.
    report = control_findings([flow(0x27, 2, 0, 3), mov(0), mov(0), END])
    masks = {mask for mask, _, text in report['findings'] if 'more than once' in text}
    if report['bools'] == [3] and report['variants'] == 2 and masks == {1 << 3}:
        passed += 1
    else:
        problems.append('negative control bool-arm: %r' % report)
    # 0 loop i2 over 1..1 / 1 mov o0 / 2 end: o0 twice for every count 1..255, once for count 0.
    report = control_findings([flow(0x29, 1, 0, 2), mov(0), END])
    counts = {counts[2] for _, counts, text in report['findings'] if 'more than once' in text}
    if report['ints'] == [2] and report['variants'] == 256 and counts == set(range(1, 256)):
        passed += 1
    else:
        problems.append('negative control loop-count: ints %r, %d variants, counts %s' % (
            report['ints'], report['variants'], sorted(counts)[:4]))
    # A clean program: no finding in any variant.
    report = control_findings([flow(0x27, 2, 0, 0), NOP, mov(0), END])
    if report['bools'] == [0] and not report['findings']:
        passed += 1
    else:
        problems.append('negative control clean: %r' % report)
    # The coverage parser: a picasso command whose output is embedded without the gate is seen.
    ungated = ('add_custom_command(OUTPUT "x.shbin"\n'
               '    COMMAND "${PICASSO}" -o "${CMAKE_CURRENT_BINARY_DIR}/x.shbin.unchecked" "${CMAKE_CURRENT_SOURCE_DIR}/x.v.pica"\n'
               '    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_BINARY_DIR}/x.shbin.unchecked" "${CMAKE_CURRENT_BINARY_DIR}/x.shbin"\n'
               '    DEPENDS x.v.pica VERBATIM)\n')
    if shader_commands(ungated) == [('x.shbin', ['x.v.pica'], False, False)]:
        passed += 1
    else:
        problems.append('negative control ungated: %r' % shader_commands(ungated))
    return passed


def main():
    problems = []
    commands, symbols, parsed = coverage(problems)
    controls = negative_controls(problems)
    total_variants = total_programs = 0
    counterexamples = []
    with tempfile.TemporaryDirectory(prefix='pica-variants-') as folder:
        work = Path(folder)
        binaries = {}
        for output, sources, _, _ in commands:
            path = assemble(work, output, sources)
            binaries[output] = path
            gate = check_pica_shader.check(str(path))
            for finding in gate:
                counterexamples.append('%s: build gate: %s' % (output, finding))
            for program in explore_binary(path):
                total_programs += 1
                total_variants += program['variants']
                print('%-36s program %d (entry %3d): bools %-3s loops %-3s %4d variants, at most %d instructions per vertex '
                      '(%d with the counts the renderer uploads, 0-7), %d findings' % (
                          output, program['program'], program['entry'], ','.join('b%d' % b for b in program['bools']) or '-',
                          ','.join('i%d' % i for i in program['ints']) or '-', program['variants'], program['longest'],
                          program['runtime_longest'], len(program['findings'])))
                for mask, counts, text in program['findings']:
                    counterexamples.append('%s program %d bools=%#06x counts=%s: %s' % (
                        output, program['program'], mask, counts, text))
        # 3. selection
        expected = variant_count_of_runtime(work)
        _, _, mt_programs = pica_shader_paths.load(str(binaries['gx_rigid_mt.shbin']))
        if len(mt_programs) != expected:
            problems.append('gx_rigid_mt.shbin holds %d programs, gx::vertexVariantCount is %d' % (len(mt_programs), expected))
        native = [o for o in binaries if o.startswith('native_scene')]
        renderer = (NATIVE / 'native/renderer.cpp').read_text()
        blobs = re.findall(r'\b(native_\w+)_shader\b', renderer.split('const unsigned char* blobs[]', 1)[1].split(';', 1)[0])
        if sorted(b + '.shbin' for b in blobs) != sorted(native) or len(blobs) != 6:
            problems.append('native renderer programs %s, gated native binaries %s' % (blobs, sorted(native)))
        if 'const unsigned variant=(info.rigidFirst?1:0)+(projected?4:uvNeeded?2:0)' not in renderer:
            problems.append('native/renderer.cpp: the program selection changed; check its range against the six binaries')
    for text in counterexamples:
        print('COUNTEREXAMPLE', text)
    for text in problems:
        print('FAILED', text)
    gated = sum(1 for _, _, g, c in commands if g and c)
    print('pica shader variants: %d binaries (%d/%d picasso commands gated), %d programs, %d variants explored exactly '
          '(bools x loop counts 0-255), %d counterexamples, %d problems, negative controls %d/4, %d DVLB_ParseFile calls on gated symbols'
          % (len(commands), gated, len(commands), total_programs, total_variants, len(counterexamples), len(problems), controls, parsed))
    return 1 if counterexamples or problems else 0


if __name__ == '__main__':
    # Exact exploration of a 256-iteration loop recurses once per branch on the path.
    sys.setrecursionlimit(1_000_000)
    threading.stack_size(512 * 1024 * 1024)
    result = []
    worker = threading.Thread(target=lambda: result.append(main()))
    worker.start()
    worker.join()
    sys.exit(result[0] if result else 1)
