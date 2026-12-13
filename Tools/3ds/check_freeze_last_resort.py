#!/usr/bin/env python3
"""Source gate of the freeze guard's last resort (protocol item P65, invariant I-TEST-18).

A stalled forge.test run must always return to the receiver. The guard's report
can wait forever on a lock a stuck thread holds; the last resort
(Source/platforms/3ds/runtime/freeze_guard_ctru.cpp, runtime/last_resort.hpp)
must not. Rules:

  1. Every call on the last-resort path (lastResortNowMs, armLastResort,
     lastResortJump, lastResortLeave, lastResortMain, lastResortWriterMain,
     freezeGuardLeaveNow, and all of last_resort.hpp) is a kernel call, a
     service IPC call that takes no process-local lock, or one of the path's
     own functions (ALLOWED below). A printf, logText, malloc, fopen,
     LightLock_Lock, aptExit or APT_* call there fails.
  2. report() and freezeGuardExitBegin() arm the last resort before any call
     that can wait: only pure functions (PURE) precede armLastResort.
  3. game_startup.cpp calls freezeGuardExitBegin() as the first statement
     after the frame loop's try/catch; main.cpp's containShutdownFailure calls
     freezeGuardLeaveNow before svcExitProcess.
  4. The two threads are made at guard start, detached, at 0x18 (the jump)
     and 0x19 (the result writer) on the guard's core choice (3, 2, else the
     default); the last resort is made in forge.test runs only.
  5. lastResortJump sends libctru aptExit's command words (0x00050040,
     0x00090040, 0x00310100, 0x00320084) on APT:S/APT:A/APT:U, and its thread
     sets the non-blocking srv policy.
  6. Where devkitARM and Build/game/compile_commands.json exist: the compiled
     object's call graph from the last-resort entry points reaches only the
     allowed symbols (plus libgcc's division helpers). Skipped elsewhere (CI).

  python3 -I Tools/3ds/check_freeze_last_resort.py [--self-test]

--self-test plants each forbidden call into the path (and moves the arming
after a blocking call, and drops the exit call) in memory and requires the
gate to fail every time (the negative control). Prints JSON; exits 1 on failure.
"""
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RUNTIME = ROOT / 'Source/platforms/3ds/runtime'
GUARD = RUNTIME / 'freeze_guard_ctru.cpp'
HEADER = RUNTIME / 'last_resort.hpp'
STARTUP = RUNTIME / 'game_startup.cpp'
MAIN = ROOT / 'Source/platforms/3ds/main.cpp'

PATH_FUNCTIONS = ['lastResortNowMs', 'armLastResort', 'lastResortJump', 'lastResortLeave', 'lastResortMain',
                  'lastResortWriterMain', 'freezeGuardLeaveNow', 'lastResortReboot', 'lastResortMcuReset', 'lastResortSentinelMain',
                  'lumaVaToPa', 'onFcramPage0']
# Verified lock-free (libctru 2.x, libctru.a disassembly; see the P65 report).
KERNEL = {'svcKernelSetState', 'svcWaitSynchronization', 'svcSignalEvent', 'svcGetSystemTick', 'svcSleepThread', 'svcSendSyncRequest',
          'svcCloseHandle', 'svcExitProcess'}
SERVICES = {'srvSetBlockingPolicy', 'srvGetServiceHandleDirect', 'FSUSER_OpenFile', 'FSUSER_CreateFile',
            'FSUSER_DeleteFile', 'FSUSER_RenameFile', 'FSFILE_Write', 'FSFILE_Close'}
INLINE = {'getThreadCommandBuffer', 'IPC_Desc_StaticBuffer', 'IPC_Desc_Buffer', 'R_SUCCEEDED', 'R_FAILED'}
HEADER_FUNCTIONS = {'put', 'putUnsigned', 'arm', 'earliest', 'expired', 'remaining', 'staleFor', 'heldAfter', 'resultLine'}
# 'asm volatile': lumaVaToPa's single svc 0x90 (Luma svcConvertVAToPA, lock-free like the KERNEL set).
BUILTINS = {'__atomic_compare_exchange_n', '__atomic_store_n', '__atomic_load_n', 'asm', 'volatile'}
TYPES = {'u32', 's64', 'u8', 'u64', 'unsigned', 'int', 'bool', 'char', 'uint32_t', 'size_t', 'reinterpret_cast',
         'static_cast'}
ALLOWED = KERNEL | SERVICES | INLINE | HEADER_FUNCTIONS | BUILTINS | TYPES | set(PATH_FUNCTIONS)
KEYWORDS = {'if', 'for', 'while', 'switch', 'return', 'sizeof', 'alignas', 'catch', 'defined'}
# Before armLastResort in report() and freezeGuardExitBegin(): computations only.
PURE = {'stageName', 'put', 'putUnsigned', 'size'} | TYPES
# Object level: what the compiled entry points may reach.
OBJECT_ALLOWED = KERNEL | SERVICES | {'__aeabi_uldivmod', '__aeabi_uidivmod', '__aeabi_uidiv', '__aeabi_ldivmod'}
OBJECT_ENTRIES = ['lastResortMain', 'lastResortWriterMain', 'armLastResort', 'freezeGuardLeaveNow', 'lastResortSentinelMain']


def strip(text):
    """Comments and string/char literals blanked (newlines kept)."""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith('//', i):
            j = text.find('\n', i)
            j = n if j < 0 else j
            out.append(' ' * (j - i)); i = j
        elif text.startswith('/*', i):
            j = text.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r'[^\n]', ' ', text[i:j])); i = j
        elif c in '"\'':
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == '\\' else 1
            out.append(c + ' ' * (j - i - 1) + c); i = j + 1
        else:
            out.append(c); i += 1
    return ''.join(out)


def body(text, name):
    """The body of the function `name` (first definition: name(...) ... {), braces matched on stripped text."""
    s = strip(text)
    for m in re.finditer(r'\b' + re.escape(name) + r'\s*\(', s):
        # A definition: the parameter list is followed by `{` (not `;`, not an operator).
        depth, j = 0, m.end() - 1
        while j < len(s):
            if s[j] == '(':
                depth += 1
            elif s[j] == ')':
                depth -= 1
                if not depth:
                    break
            j += 1
        k = j + 1
        while k < len(s) and s[k] in ' \t\n':
            k += 1
        if k < len(s) and s[k] == '{':
            start, depth = k, 0
            for e in range(k, len(s)):
                depth += s[e] == '{'
                depth -= s[e] == '}'
                if not depth:
                    return s[start:e + 1]
    return None


def calls(code):
    """Called names in order (qualifiers dropped), keywords left out."""
    out = []
    for m in re.finditer(r'([A-Za-z_][\w]*(?:::[A-Za-z_]\w*)*)\s*\(', code):
        name = m.group(1).split('::')[-1]
        if name not in KEYWORDS:
            out.append(name)
    return out


def check_sources(guard, header, startup, main_cpp):
    problems, checks = [], 0

    def need(ok, what):
        nonlocal checks
        checks += 1
        if not ok:
            problems.append(what)

    # 1. The path's calls.
    for name in PATH_FUNCTIONS:
        b = body(guard, name)
        need(b is not None, f'rule 1: {name} not found in freeze_guard_ctru.cpp')
        if b is None:
            continue
        bad = sorted({c for c in calls(b[1:]) if c not in ALLOWED})
        need(not bad, f'rule 1: {name} calls {bad}, not allowed on the last-resort path')
    hs = strip(header)
    bad = sorted({c for c in calls(hs) if c not in ALLOWED and c not in {'Plan'}})
    need(not bad, f'rule 1: last_resort.hpp calls {bad}')
    # 2. Arming first.
    for name, cause in (('report', 'causeReport'), ('freezeGuardExitBegin', 'causeExit')):
        b = body(guard, name)
        need(b is not None, f'rule 2: {name} not found')
        if b is None:
            continue
        seq = calls(b[1:])
        need('armLastResort' in seq, f'rule 2: {name} does not arm the last resort')
        if 'armLastResort' in seq:
            before = seq[:seq.index('armLastResort')]
            impure = [c for c in before if c not in PURE]
            need(not impure, f'rule 2: {name} calls {impure} before armLastResort')
        need(re.search(r'armLastResort\s*\(\s*last_resort::' + cause + r'\b', b) is not None,
             f'rule 2: {name} arms {cause}')
    # 3. The exit and the shutdown failure.
    s = strip(startup)
    m = re.search(r'\}\s*catch\s*\(\s*const\s+ResetSignal\s*&\s*signal\s*\)\s*\{[^{}]*\}\s*', s)
    need(m is not None and s[m.end():].startswith('freezeGuardExitBegin();'),
         'rule 3: freezeGuardExitBegin() is not the first statement after the frame loop')
    b = body(main_cpp, 'containShutdownFailure')
    need(b is not None and 'freezeGuardLeaveNow(' in b and 'svcExitProcess();' in b and
         b.index('freezeGuardLeaveNow(') < b.rindex('svcExitProcess();'),
         'rule 3: containShutdownFailure does not leave through the last resort before svcExitProcess')
    # 4. Threads and forge-only.
    g = strip(guard)
    need(re.search(r'lrThread=threadCreate\(lastResortMain,nullptr,\d+,0x18,core,true\);', g) is not None,
         'rule 4: the last-resort thread is not detached at 0x18 on the chosen core')
    need(re.search(r'lrWriter=threadCreate\(lastResortWriterMain,nullptr,\d+,0x19,lrCore,true\);', g) is not None,
         'rule 4: the result writer is not detached at 0x19 on the last resort\'s core')
    st = body(guard, 'startLastResort')
    need(st is not None and re.search(r'^\{\s*struct stat info\{\};\s*if\(!ft_abort\|\|stat\(\s*"[^"]*",&info\)!=0\)return;', st) is not None
         and '"sdmc:/3ds/forge.test/out"' in guard, 'rule 4: startLastResort does not return first outside forge.test runs')
    fs = body(guard, 'freezeGuardStart')
    need(fs is not None and 'startLastResort()' in fs and fs.index('startLastResort()') < fs.index('threadCreate(guardMain'),
         'rule 4: the last resort is not made before the guard thread')
    # 5. The jump.
    j = body(guard, 'lastResortJump') or ''
    raw = guard[guard.find('void lastResortJump()'):]
    raw = raw[:raw.find('\n}\n') + 3]
    for word in ('0x00050040', '0x00090040', '0x00310100', '0x00320084'):
        need(word in j, f'rule 5: lastResortJump lacks the command word {word}')
    for service in ('"APT:S"', '"APT:A"', '"APT:U"'):
        need(service in raw, f'rule 5: lastResortJump does not try {service}')
    lm = body(guard, 'lastResortMain') or ''
    need('srvSetBlockingPolicy(true)' in lm, 'rule 5: the last-resort thread does not set the non-blocking srv policy')
    need('receiverTitle=0x000400000F7E5100ULL' in g, 'rule 5: the receiver title id is not 0x000400000F7E5100')
    return problems, checks


def object_check(source=None):
    """Rule 6: compile freeze_guard_ctru.cpp as the game build does and walk the call graph."""
    db = ROOT / 'Build/game/compile_commands.json'
    if not db.exists():
        return {'skipped': 'no Build/game/compile_commands.json'}
    entry = next((e for e in json.loads(db.read_text()) if e['file'].endswith('runtime/freeze_guard_ctru.cpp')), None)
    if not entry:
        return {'skipped': 'freeze_guard_ctru.cpp not in the compile database'}
    args = entry.get('arguments') or shlex.split(entry['command'])
    compiler = Path(args[0])
    objdump = compiler.with_name(compiler.name.replace('g++', 'objdump'))
    if not compiler.exists() or not objdump.exists():
        return {'skipped': 'devkitARM not found'}
    out_args, skip = [], False
    for a in args:
        if skip:
            skip = False
            continue
        if a == '-o':
            skip = True
            continue
        out_args.append(a)
    with tempfile.TemporaryDirectory() as tmp:
        obj = Path(tmp) / 'guard.o'
        src = GUARD
        if source is not None:
            # The planted copy sits beside the real file so its includes resolve.
            src = GUARD.with_name('.freeze_guard_planted_check.cpp')
            src.write_text(source)
        cmd = [a for a in out_args if a != entry['file'] and a != '-c'] + ['-c', '-ffunction-sections', str(src), '-o', str(obj)]
        try:
            r = subprocess.run(cmd, cwd=entry['directory'], capture_output=True, text=True)
        finally:
            if source is not None:
                src.unlink(missing_ok=True)
        if r.returncode:
            return {'error': r.stderr[-1500:]}
        dis = subprocess.run([str(objdump), '-d', '-r', '--no-show-raw-insn', str(obj)], capture_output=True, text=True).stdout
    graph, current = {}, None
    for line in dis.splitlines():
        m = re.match(r'^[0-9a-f]+ <(.+)>:$', line)
        if m:
            current = m.group(1)
            graph.setdefault(current, set())
            continue
        m = re.search(r'R_ARM_(?:CALL|JUMP24|THM_CALL)\s+(\S+)', line)
        if m and current:
            graph[current].add(m.group(1).split('+')[0])
    demangle = shutil.which('c++filt') or str(compiler.with_name(compiler.name.replace('g++', 'c++filt')))
    names = {}
    try:
        listed = sorted(graph)
        plain = subprocess.run([demangle], input='\n'.join(listed), capture_output=True, text=True).stdout.splitlines()
        names = dict(zip(listed, plain))
    except OSError:
        pass
    def short(sym):
        plain = names.get(sym, sym).replace('(anonymous namespace)', 'anonymous')
        return re.sub(r'\(.*$', '', plain).split('::')[-1]
    starts = [s for s in graph if short(s) in OBJECT_ENTRIES]
    seen, stack, leaves = set(), list(starts), set()
    while stack:
        s = stack.pop()
        if s in seen:
            continue
        seen.add(s)
        for t in graph.get(s, ()):
            if t in graph:
                stack.append(t)
            else:
                leaves.add(t)
    bad = sorted(l for l in leaves if l not in OBJECT_ALLOWED)
    return {'entries': sorted(short(s) for s in starts), 'reached': sorted(leaves), 'refused': bad,
            'ok': not bad and len(starts) == len(OBJECT_ENTRIES)}


PLANTS = ['logText("x");', 'std::printf("x");', 'std::malloc(4);', 'LightLock_Lock(&lock);', 'aptExit();',
          'APT_DoApplicationJump(nullptr,0,nullptr);', 'std::fopen("x","r");', 'threadJoin(t,1);', 'OSReport("x");',
          'RecursiveLock_Lock(&lock);', 'LightEvent_Wait(&event);']


def self_test(guard, header, startup, main_cpp):
    results = []
    anchor = '[[noreturn]] void lastResortLeave(unsigned cause){'
    assert anchor in guard
    for plant in PLANTS:
        planted = guard.replace(anchor, anchor + '\n    ' + plant, 1)
        p, _ = check_sources(planted, header, startup, main_cpp)
        results.append({'planted': plant, 'where': 'lastResortLeave', 'refused': bool(p)})
    for plant in ('std::printf("x");', 'logText("x");'):
        a = 'inline bool expired(std::uint32_t due, std::uint32_t nowMs) {'
        planted = header.replace(a, a + ' ' + plant, 1)
        p, _ = check_sources(guard, planted, startup, main_cpp)
        results.append({'planted': plant, 'where': 'last_resort.hpp expired()', 'refused': bool(p)})
    # Arming after the first bottom-screen line.
    arm = 'armLastResort(last_resort::causeReport,reportSeconds,text);'
    first = 'std::snprintf(line,sizeof(line),"FREEZE: no picture for %u s",stoppedSeconds);screenLine(1,"\\x1b[41;37m",line);'
    if arm in guard and first in guard:
        moved = guard.replace(arm, '', 1).replace(first, first + arm, 1)
        p, _ = check_sources(moved, header, startup, main_cpp)
        results.append({'planted': 'armLastResort after screenLine', 'where': 'report', 'refused': bool(p)})
    dropped = startup.replace('freezeGuardExitBegin();', '', 1)
    p, _ = check_sources(guard, header, dropped, main_cpp)
    results.append({'planted': 'no freezeGuardExitBegin()', 'where': 'game_startup.cpp', 'refused': bool(p)})
    attached = guard.replace('lrThread=threadCreate(lastResortMain,nullptr,4096,0x18,core,true);',
                             'lrThread=threadCreate(lastResortMain,nullptr,4096,0x18,core,false);', 1)
    p, _ = check_sources(attached, header, startup, main_cpp)
    results.append({'planted': 'joinable last-resort thread', 'where': 'startLastResort', 'refused': bool(p)})
    return results


def main():
    texts = [p.read_text() for p in (GUARD, HEADER, STARTUP, MAIN)]
    problems, checks = check_sources(*texts)
    result = {'gate': 'freeze_last_resort', 'invariant': 'I-TEST-18', 'checks': checks, 'broken': problems,
              'allowed_calls': sorted(KERNEL | SERVICES | INLINE)}
    ok = not problems
    obj = object_check()
    result['object'] = obj
    if 'ok' in obj:
        ok &= obj['ok']
    elif 'error' in obj:
        ok = False
    if '--self-test' in sys.argv:
        st = self_test(*texts)
        result['self_test'] = {'plants': len(st), 'refused': sum(r['refused'] for r in st),
                               'missed': [r for r in st if not r['refused']]}
        ok &= all(r['refused'] for r in st)
        if 'ok' in obj:
            # The object level must refuse a planted call too (the compiler keeps it: logText is external).
            anchor = '[[noreturn]] void lastResortLeave(unsigned cause){'
            planted = object_check(texts[0].replace(anchor, anchor + '\n    logText("planted\\n");', 1))
            result['self_test']['object_planted_logText'] = {'refused': planted.get('refused'), 'caught': planted.get('ok') is False}
            ok &= planted.get('ok') is False and 'logText' in ' '.join(planted.get('refused') or [])
    result['passed'] = bool(ok)
    print(json.dumps(result, indent=2))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
