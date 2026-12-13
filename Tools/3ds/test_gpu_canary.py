#!/usr/bin/env python3
"""Host test of the console GPU guard (Source/platforms/3ds/runtime/gpu_canary_ctru.cpp).

Builds Source/platforms/3ds/tests/gpu_canary_test.cpp, which includes the guard
whole, against stub <3ds.h>/<citro3d.h> and host stand-ins for GSP, the GX
queue and the SD (real files under <output>/<case>/sdmc:/). Each case runs in
its own process and directory:
  parse-equivalence   Alpha 6 parse (copied in the test) and the current one
                      leave identical shadow registers, uniforms, program hash
                      and signatures on Citro3D-like and random streams;
  signature-groups    partial signature mixes equal a full mix; the
                      fragment-only signature ignores TEV/blend, not textures;
  verified-store      gpu-verified.bin: most recent signatures kept, written
                      again only when needed and in one FS call, never cleared
                      in a session;
  canary-flow         waits per canary, journal before the run and "idle"
                      before any other list, a draw first in its list waits for
                      earlier lists, the 300-picture line;
  coarse              SD switch gpu-canary-coarse.txt;
  hang-attributed, hang-other-list, journal-learn   the hang protocol;
  hang-span-record    a silent list's record: the state its span began with
                      and its lists (PREG/PLST/PICT), the probe (PROB), RAM
                      after an invalidate against the CPU's view (MEMV/CMDR);
  previous-stop       the resume question asked before and after the guard starts;
  session-word        the word of a start (core2) found in every record format;
  font-oom-session    worker attribution with Alpha 17 OOM and GPU evidence;
  measurement-stop    I-PICA-37 (protocol P23): every stop class alone and 30
                      random histories, each stop and each next start in a
                      process of its own; a one-draw stop never moves the
                      transfer level;
  hang-evidence-order I-PICA-35: the evidence is on the card before the first
                      call of the hang path that can reach GSP;
  benchmark           host timing of both parses (information only).

Static checks (I-PICA-35), each with a planted negative control: the guard and
durable_file_ctru.cpp name no GSP call, and nothing gpuHang reaches in the guard
waits on the GPU queue; the L+R+A dump code names no GPU register read.
Planted mutants of the guard (built against a copy) must fail
measurement-stop and hang-evidence-order. KNOWN lines name what the property
leaves to the console (the silent-job probe of gpu_sync_ctru.cpp).

--hang-record PATH (repeatable) adds the CMDS command lists of console hang
records (gpu-hang-NN.bin) to parse-equivalence and benchmark.

Host only: console timing, GSP, the PICA and the SD card are not modelled.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / 'Source/platforms/3ds'
CASES = ('parse-equivalence', 'signature-groups', 'verified-store', 'canary-flow', 'coarse',
         'hang-attributed', 'hang-other-list', 'journal-learn', 'session-word', 'font-oom-session',
         'watchdog-only', 'hang-span-record', 'previous-stop', 'reused-list-tag', 'measurement-stop', 'hang-evidence-order',
         'benchmark')
# Calls that reach GSP (libctru services, GX command submission, frame buffers,
# Citro3D frame and queue calls) and the platform's own GPU queue waits.
GSP_CALL = re.compile(r'\b(?:GSPGPU_\w+|gsp[A-Z]\w*|gfx[A-Z]\w*|GX_[A-Z][A-Za-z]+\s*\(|C3D_(?:Frame\w*|Fini|Init)\b)')
GPU_WAIT = re.compile(r'\b(?:platform(?:Complete|Query|Prepare|Reserve|Submit|Begin|End)\w*Gpu\w*|flush\w*Geometry\w*)\s*\(')
# GPU register reads: the GSP service call, the PICA's mapped registers, the probe.
REGISTER_READ = re.compile(r'ReadHWRegs|\b0x1[eE][fF]0[01][0-9a-fA-F]{3}\b|\b0x1040[01][0-9a-fA-F]{3}\b|gpuCanaryListProbe')
DUMP_FILES = ('application_dump.cpp', 'application_dump.hpp', 'application_dump_ctru.cpp', 'application_dump_ctru.hpp',
              'dump_io.cpp', 'dump_io.hpp', 'packed_dump_index.hpp', 'measured_dump.hpp')
KEYWORDS = {'if', 'for', 'while', 'switch', 'return', 'catch', 'sizeof', 'alignof', 'decltype', 'static_assert', 'defined'}
# Planted mutants of the guard: (anchor, replacement, case that must fail).
MUTANTS = (('if(hangOneDraw){', 'if(false&&hangOneDraw){', 'measurement-stop'),
           ('    appendSkipLine(line);\n', '    restartAfterGpuHang("planted",true);\n    appendSkipLine(line);\n', 'hang-evidence-order'))


def code_only(text, keep_literals=False):
    """Comments removed and string/character literals emptied (kept with
    keep_literals); lines kept."""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith('//', i):
            while i < n and text[i] != '\n':
                i += 1
        elif text.startswith('/*', i):
            end = text.find('*/', i + 2)
            end = n if end < 0 else end + 2
            out.append('\n' * text.count('\n', i, end))
            i = end
        elif c in '"\'':
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == '\\' else 1
            out.append(text[i:j + 1] if keep_literals else c + c)
            i = j + 1
        else:
            out.append(c)
            i += 1
    return ''.join(out)


def matching(text, at, open_char, close_char):
    depth = 0
    for i in range(at, len(text)):
        if text[i] == open_char:
            depth += 1
        elif text[i] == close_char:
            depth -= 1
            if depth == 0:
                return i
    return -1


def function_bodies(code):
    """name -> joined bodies of the functions defined in `code` (overloads joined)."""
    bodies = {}
    for match in re.finditer(r'\b([A-Za-z_]\w*)\s*\(', code):
        name = match.group(1)
        if name in KEYWORDS:
            continue
        close = matching(code, match.end() - 1, '(', ')')
        if close < 0:
            continue
        rest = re.match(r'\s*(?:const\s*)?(?:noexcept\s*)?\{', code[close + 1:])
        if not rest:
            continue
        before = code[:match.start()].rstrip()
        if not before or before[-1] in '=,(!&|?+-]' or before.endswith('return') or (before[-1] == ':' and not before.endswith('::')):
            continue
        brace = close + 1 + rest.end() - 1
        end = matching(code, brace, '{', '}')
        if end > 0:
            bodies[name] = bodies.get(name, '') + code[brace:end + 1]
    return bodies


def reachable(bodies, start):
    seen, stack = set(), [start]
    while stack:
        name = stack.pop()
        if name in seen or name not in bodies:
            continue
        seen.add(name)
        stack += [m.group(1) for m in re.finditer(r'\b([A-Za-z_]\w*)\s*\(', bodies[name]) if m.group(1) in bodies]
    return seen


def guard_findings(guard_text, durable_text):
    """I-PICA-35, the hang path: no GSP call in the guard or the card writer,
    and nothing gpuHang reaches waits on the GPU queue."""
    findings = []
    for label, text in (('gpu_canary_ctru.cpp', guard_text), ('durable_file_ctru.cpp', durable_text)):
        code = code_only(text)
        findings += [f'{label}:{code.count(chr(10), 0, m.start()) + 1}: GSP call {m.group(0).strip()}' for m in GSP_CALL.finditer(code)]
    bodies = function_bodies(code_only(guard_text))
    if 'gpuHang' not in bodies:
        findings.append('gpu_canary_ctru.cpp: gpuHang not found')
    for name in sorted(reachable(bodies, 'gpuHang')):
        findings += [f'gpu_canary_ctru.cpp: {name} (reached from gpuHang) waits on the GPU: {m.group(0)}' for m in GPU_WAIT.finditer(bodies[name])]
    return findings


def dump_findings(texts):
    """I-PICA-35, the L+R+A dump: no GPU register read in its code."""
    findings = []
    for label, text in texts.items():
        code = code_only(text)
        findings += [f'{label}:{code.count(chr(10), 0, m.start()) + 1}: GPU register read {m.group(0)}' for m in REGISTER_READ.finditer(code)]
    return findings


def static_checks():
    """The checks on the real files, their planted negative controls and the KNOWN lines."""
    runtime = NATIVE / 'runtime'
    guard = (runtime / 'gpu_canary_ctru.cpp').read_text()
    durable = (runtime / 'durable_file_ctru.cpp').read_text()
    dumps = {name: (runtime / name).read_text() for name in DUMP_FILES}
    lines, failed = [], False
    found = guard_findings(guard, durable) + dump_findings(dumps)
    failed |= bool(found)
    lines += [f'COUNTEREXAMPLE static {f}' for f in found]
    # Negative controls: each planted text must be caught; the same text in a
    # comment must not be (the comment stripper is what makes that hold).
    body_at = guard.find('{', guard.find('[[noreturn]] void gpuHang(')) + 1
    skip_at = guard.find('{', guard.find('void appendSkipLine(')) + 1
    dump_at = dumps['application_dump_ctru.cpp'].find('x.line("gpu_hw_registers=not-read')
    controls = (
        ('GSP call planted in gpuHang', guard[:body_at] + 'GSPGPU_FlushDataCache(nullptr,0);' + guard[body_at:], durable, dumps, True),
        ('GPU wait planted in a helper gpuHang calls', guard[:skip_at] + 'platformCompleteGpu(1);' + guard[skip_at:], durable, dumps, True),
        ('GSP call planted in durable_file_ctru.cpp', guard, durable + '\nvoid planted(){gspWaitForVBlank();}\n', dumps, True),
        ('register read planted in the dump', guard, durable,
         {**dumps, 'application_dump_ctru.cpp': dumps['application_dump_ctru.cpp'][:dump_at] + 'GSPGPU_ReadHWRegs(0x401000,nullptr,4);' + dumps['application_dump_ctru.cpp'][dump_at:]}, True),
        ('the same texts in comments', guard[:body_at] + '/* GSPGPU_FlushDataCache(); platformCompleteGpu(1); */' + guard[body_at:],
         durable + '\n// gspWaitForVBlank();\n', {**dumps, 'dump_io.hpp': dumps['dump_io.hpp'] + '\n// GSPGPU_ReadHWRegs\n'}, False))
    for label, g, d, ds, must_find in controls:
        anchors = body_at > 0 and skip_at > 0 and dump_at >= 0
        caught = bool(guard_findings(g, d) + dump_findings(ds))
        ok = anchors and caught == must_find
        failed |= not ok
        lines.append(f'negative control {"pass" if ok else "FAIL"}: {label} {"caught" if caught else "not flagged"}')
    # What the static property leaves to the console (documented, not failed).
    sync = code_only((runtime / 'gpu_sync_ctru.cpp').read_text())
    sync_bodies = function_bodies(sync)
    if 'GSPGPU_ReadHWRegs' in sync_bodies.get('probeHelperMain', '') and 'probeSilentJob' in sync_bodies.get('idleAndLock', ''):
        lines.append('KNOWN I-PICA-35: before gpuHang, idleAndLock (gpu_sync_ctru.cpp) runs probeSilentJob, whose helper thread calls '
                     'GSPGPU_ReadHWRegs and gspSubmitGxCommand; the evidence thread waits at most 700 ms for it and never calls GSP itself '
                     '(console only: a GSP that blocks is not modelled on the host)')
    if re.search(r'\bplatformCompleteGpu\s*\(', code_only(dumps['application_dump_ctru.cpp'])):
        lines.append('KNOWN I-PICA-35: the dump waits through platformCompleteGpu; a job silent for 1 s (transfer) or 6 s reaches that probe, '
                     'which reads PICA registers (only once the GPU has already stopped)')
    return failed, lines


def mutant_controls(out, include):
    """Each planted mutant of the guard must fail its case (negative control)."""
    lines, failed = [], False
    guard = (NATIVE / 'runtime/gpu_canary_ctru.cpp').read_text()
    for number, (anchor, replacement, case) in enumerate(MUTANTS, 1):
        if guard.count(anchor) != 1:
            lines.append(f'mutant {number} FAIL: anchor {anchor.strip()!r} found {guard.count(anchor)} times')
            failed = True
            continue
        folder = out / f'mutant-{number}'
        (folder / 'runtime').mkdir(parents=True)
        source = folder / 'runtime/gpu_canary_ctru.cpp'
        source.write_text(guard.replace(anchor, replacement))
        binary = folder / 'probe'
        subprocess.run(['clang++', '-std=c++20', '-O1', '-Wall', '-Wextra', '-Werror', '-I' + str(include),
                        '-I' + str(NATIVE / 'runtime'), '-I' + str(NATIVE), f'-DDUSK_GUARD_SOURCE="{source}"',
                        str(NATIVE / 'tests/gpu_canary_test.cpp'), '-o', str(binary)], check=True, timeout=240,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        work = folder / 'work'
        (work / 'sdmc:' / '3ds' / 'DuskLight').mkdir(parents=True)
        result = subprocess.run([str(binary), case], cwd=work, capture_output=True, text=True, timeout=600)
        caught = result.returncode != 0 and 'COUNTEREXAMPLE' in result.stdout
        failed |= not caught
        summary = [line for line in result.stdout.splitlines() if line.startswith(case + ':')]
        lines.append(f'mutant {number} ({anchor.strip()!r} -> planted) {"caught" if caught else "NOT CAUGHT"} by {case}: '
                     f'{summary[-1] if summary else result.stdout[-200:]}')
    return failed, lines
STUBS = {
    '3ds.h': '''#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int32_t s32; typedef int64_t s64; typedef s32 Result; typedef u32 Handle;
#define R_FAILED(r) ((Result)(r)<0)
#define SYSCLOCK_ARM11 268111856ULL
#define OS_VRAM_PADDR 0x18000000u
#define OS_VRAM_VADDR 0x1F000000u
#define OS_VRAM_SIZE 0x600000u
#define OS_FCRAM_PADDR 0x20000000u
#define OS_OLD_FCRAM_VADDR 0x14000000u
#define OS_FCRAM_VADDR 0x30000000u
#define CUR_PROCESS_HANDLE 0xFFFF8001u
#define GPUREG_EARLYDEPTH_CLEAR 0x0063
#define GPUREG_FRAMEBUFFER_INVALIDATE 0x0110
#define GPUREG_FRAMEBUFFER_FLUSH 0x0111
typedef s32 LightLock;
static inline void LightLock_Lock(LightLock* l) { *l = 0; }
static inline int LightLock_TryLock(LightLock* l) { if (*l == 0) return 1; *l = 0; return 0; }
static inline void LightLock_Unlock(LightLock* l) { *l = 1; }
static inline void svcSleepThread(s64) {}
typedef struct { u32 base_addr, size, perm, state; } MemInfo;
typedef struct { u32 flags; } PageInfo;
enum { MEMSTATE_FREE = 0, MEMPERM_READ = 1 };
#ifdef __cplusplus
extern "C" {
#endif
u64 svcGetSystemTick(void);
Result svcQueryMemory(MemInfo*, PageInfo*, u32);
Result svcInvalidateProcessDataCache(Handle process, u32 addr, u32 size);
u32 osConvertVirtToPhys(const void*);
void GPUCMD_GetBuffer(u32** addr, u32* size, u32* offset);
void GPUCMD_SetBuffer(u32* addr, u32 size, u32 offset);
void GPUCMD_AddRawCommands(const u32* cmd, u32 size);
void GPUCMD_Add(u32 header, const u32* param, u32 paramlength);
#ifdef __cplusplus
}
#endif
static inline void GPUCMD_AddSingleParam(u32 header, u32 param) { GPUCMD_Add(header, &param, 1); }
#define GPUCMD_AddWrite(reg, val) GPUCMD_AddSingleParam((0xFu << 16) | (reg), (val))
''',
    'citro3d.h': '''#pragma once
#include <3ds.h>
typedef enum { GPU_TRIANGLES = 0 } GPU_Primitive_t;
enum { C3D_UNSIGNED_BYTE = 0, C3D_UNSIGNED_SHORT = 1 };
''',
}


def hang_record_lists(paths, out):
    """CMDS chunks of gpu-hang-NN.bin files, written as raw word files."""
    lists = []
    for index, path in enumerate(paths):
        data = Path(path).read_bytes()
        at = 0
        while at + 8 <= len(data):
            tag, size = data[at:at + 4], struct.unpack('<I', data[at + 4:at + 8])[0]
            if tag == b'CMDS':
                target = out / f'list-{index}.bin'
                target.write_bytes(data[at + 8:at + 8 + size])
                lists.append(target)
            at += 8 + size
    return lists


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--hang-record', action='append', default=[])
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    for name, content in STUBS.items():
        (out / 'include').mkdir(exist_ok=True)
        (out / 'include' / name).write_text(content)
    source = NATIVE / 'tests/gpu_canary_test.cpp'
    inputs = [source, NATIVE / 'runtime/gpu_canary_ctru.cpp', NATIVE / 'runtime/gpu_canary.hpp', Path(__file__).resolve()]
    hashes = {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest() for p in inputs}
    lists = [str(p) for p in hang_record_lists(args.hang_record, out)]
    command = ['clang++', '-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
               '-Wall', '-Wextra', '-Werror', '-I' + str(out / 'include'), '-I' + str(NATIVE),
               str(source), '-o', str(out / 'probe')]
    bench = ['clang++', '-std=c++20', '-O2', '-I' + str(out / 'include'), '-I' + str(NATIVE),
             str(source), '-o', str(out / 'probe-o2')]
    receipt = {'schema': 1, 'status': 'running', 'commands': [command, bench], 'input_sha256': hashes,
               'recorded_lists': len(lists),
               'limits': ['Host stand-ins for GSP, the GX queue, Citro3D splitting and the SD card',
                          'Equivalence is against the Alpha 6 parse copied into the test, not against a PICA',
                          'Benchmark is host time, not ARM11 time']}
    try:
        with (out / 'build.log').open('w') as log:
            for c in (command, bench):
                subprocess.run(c, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=240)
        receipt['cases'] = []
        for name in CASES:
            work = out / name
            (work / 'sdmc:' / '3ds' / 'DuskLight').mkdir(parents=True)
            binary = out / ('probe-o2' if name == 'benchmark' else 'probe')
            extra = lists if name in ('parse-equivalence', 'benchmark') else []
            result = subprocess.run([str(binary), name, *extra], cwd=work, capture_output=True, text=True, timeout=600,
                                    env={**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1'})
            receipt['cases'].append({'name': name, 'returncode': result.returncode, 'output': result.stdout + result.stderr})
            print(result.stdout + result.stderr, end='')
            result.check_returncode()
        static_failed, static_lines = static_checks()
        mutant_failed, mutant_lines = mutant_controls(out, out / 'include')
        receipt['static_checks'] = static_lines
        receipt['mutant_controls'] = mutant_lines
        print('\n'.join(static_lines + mutant_lines))
        assert not static_failed, 'static check or its negative control failed'
        assert not mutant_failed, 'a planted mutant of the guard was not caught'
        assert hashes == {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest() for p in inputs}
        receipt.update(status='pass', input_unchanged=True)
    except (OSError, subprocess.SubprocessError, AssertionError) as error:
        receipt.update(status='fail', error=str(error))
        print((out / 'build.log').read_text() if (out / 'build.log').exists() else '')
    (out / 'results.json').write_text(json.dumps(receipt, indent=2) + '\n')
    print('status:', receipt['status'])
    return int(receipt['status'] != 'pass')


if __name__ == '__main__':
    raise SystemExit(main())
