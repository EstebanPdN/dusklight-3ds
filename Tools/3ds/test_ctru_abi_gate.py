#!/usr/bin/env python3
"""P15: SDK structs whose layout depends on the enum size are read only
through runtime/ctru_abi.hpp (and ctru_shader_abi.hpp).

The tree is built with -fno-short-enums; libctru and Citro3D are prebuilt
with devkitARM's default short enums. This test derives the affected structs
and members from the compiler instead of trusting a list.

1. Layout oracle. clang (armv6k-none-eabi, devkitARM newlib, libctru headers)
   dumps every record of <3ds.h>, <citro3d.h>, <citro2d.h> and <tex3ds.h>
   with -fshort-enums and with -fno-short-enums. A record differs when a
   direct member's offset or its size differs. Its "moved" members are those
   at another offset or of an enum type (read with the wrong width). Its
   "kept" members are differing structs at the same offset, checked inside.
2. Mirrors. abi::layout::FrameBuf, RenderTarget, ExceptionInfo and Dvle, as
   the console build compiles them (C++, -fno-short-enums, __3DS__), must
   equal the short-enum SDK records member for member. DuskC3DContextHead,
   the program read at sizeof(head) and every raw offset into __C3D_Context
   must match Citro3D's internal C3D_Context with short enums, when an
   extracted Citro3D 1.7.1 source is found above the tree.
3. Exact check: the compiler, not names.
   a. A shadow copy of the SDK headers is made. In it every moved member is
      renamed, in its struct and in the inline bodies that read it.
   b. The compiler itself undoes renames that hit another struct with a
      member of the same name.
   c. Every differing struct gets a deleted copy, so a by-value copy fails.
   d. Every inline that still reads a moved member, or calls such an inline,
      is marked unavailable.
   e. Every platform source is compiled against the shadow with clang
      -fsyntax-only, using its flags from a console build's
      compile_commands.json (paths moved to this tree). A source newer than
      the database tries its folder's flag sets.
   f. Each "no member named M in <differing struct>", "unavailable" or
      deleted-copy error outside the two abi headers is a counterexample.
   g. Controls: a synthetic file with 9 known violations and 3 clean
      look-alikes, and a real source with one injected read of
      C3D_RenderTarget::used.
4. The name gate (Tools/3ds/check_ctru_abi.py, run by CMakeLists.txt before
   dusklight-native) is held against the exact sets:
   - its gaps are listed;
   - its negative controls must pass;
   - it must find nothing on the tree.
   No source outside Source/platforms/3ds may include an SDK header.

What neither check sees (stated, not tested):
- an SDK struct reached through a cast to another type, or through raw
  pointer arithmetic other than into __C3D_Context;
- memcpy of a whole struct, or pointer arithmetic over an array of a
  differing struct (DVLE[n] stays with the name gate);
- members of anonymous records nested inside a differing struct.
Enum arguments and results passed by value are ABI-identical (registers).

usage: test_ctru_abi_gate.py [--compile-commands build/compile_commands.json]   (exit 1 on a counterexample)
"""
import argparse
import collections
import concurrent.futures
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
NATIVE = ROOT / 'Source/platforms/3ds'
sys.path.insert(0, str(HERE))
import check_ctru_abi  # noqa: E402

DEVKITPRO = Path(os.environ.get('DEVKITPRO') or next(
    (p for p in (Path.home() / 'devkitpro', Path('/opt/devkitpro')) if p.is_dir()), '/opt/devkitpro'))
SDK_INCLUDE = DEVKITPRO / 'libctru/include'


def gcc_include():
    base = DEVKITPRO / 'devkitARM/lib/gcc/arm-none-eabi'
    versions = sorted(p for p in base.iterdir() if p.is_dir())
    return versions[-1] / 'include', versions[-1].name


def system_flags(cxx=False):
    gcc, version = gcc_include()
    flags = ['-target', 'armv6k-none-eabi', '-mfloat-abi=hard', '-fsyntax-only', '-nostdinc', '-D__3DS__']
    if cxx:
        cxx_include = DEVKITPRO / 'devkitARM/arm-none-eabi/include/c++' / version
        flags += ['-nostdinc++', '-isystem', str(cxx_include), '-isystem', str(cxx_include / 'arm-none-eabi')]
    return flags + ['-isystem', str(DEVKITPRO / 'devkitARM/arm-none-eabi/include'), '-isystem', str(gcc),
                    '-isystem', str(SDK_INCLUDE)]


def citro3d_source():
    if os.environ.get('CITRO3D_SOURCE'):
        return Path(os.environ['CITRO3D_SOURCE'])
    for parent in [ROOT, *ROOT.parents][:6]:
        candidate = parent / 'Upstream/extracted/citro3d-1.7.1/source'
        if (candidate / 'internal.h').is_file():
            return candidate
    return None


# --- record layout dumps -----------------------------------------------------------------------

def dump(work, source, flags):
    path = work / source[0]
    path.write_text(source[1])
    result = subprocess.run(['clang', *flags, '-Xclang', '-fdump-record-layouts-complete', str(path)],
                            capture_output=True, text=True, timeout=300)
    if result.returncode:
        raise SystemExit('clang failed: ' + result.stderr[-2000:])
    return parse(result.stdout)


LINE = re.compile(r'\s*(\d+)?(?::(\d+)-(\d+))? \|( *)(.*)$')


def parse(text):
    """{record header: {'fields': [(offset, bits, type, name)], 'size': n}} with direct members only."""
    records, current = {}, None
    for line in text.splitlines():
        if line.startswith('*** Dumping'):
            current = None
            continue
        m = LINE.match(line)
        if not m:
            continue
        offset, bit0, bit1, indent, body = m.groups()
        if current is None:
            current = body.strip()
            records[current] = {'fields': [], 'size': None}
            continue
        size = re.match(r'\[sizeof=(\d+),', body.strip())
        if size:
            records[current]['size'] = int(size.group(1))
            continue
        if len(indent) == 3:              # direct member (nested members are indented further)
            words = body.strip().rsplit(' ', 1)
            if len(words) == 2:
                records[current]['fields'].append((int(offset), (bit0, bit1) if bit0 else None, words[0], words[1]))
    return records


def typedef_names(headers):
    """Record header in the dump -> the names code uses for it."""
    tags = {}
    for header in headers:
        text = header.read_text(errors='replace')
        for kind, tag, name in re.findall(r'typedef\s+(struct|union)\s+(\w+)\s+(\w+)\s*;', text):
            tags.setdefault('%s %s' % (kind, tag), set()).add(name)
    return tags


def unnamed_name(header):
    """'struct (unnamed at PATH:LINE:COL)' -> the typedef name after the closing brace."""
    m = re.search(r'\(unnamed at (.*):(\d+):(\d+)\)', header)
    if not m:
        return None
    text = Path(m.group(1)).read_text(errors='replace').splitlines()
    rest = '\n'.join(text[int(m.group(2)) - 1:])[int(m.group(3)) - 1:]
    start = rest.find('{')
    depth = 0
    for i in range(start, len(rest)):
        depth += {'{': 1, '}': -1}.get(rest[i], 0)
        if depth == 0:
            name = re.match(r'\s*(\w+)\s*;', rest[i + 1:])
            return name.group(1) if name else None
    return None


def record_names(header, tags):
    names = set()
    tag = re.match(r'(struct|union) (\w+)$', header)
    if tag:
        names.add(tag.group(2))
        names |= tags.get(header, set())
    unnamed = unnamed_name(header)
    if unnamed:
        names.add(unnamed)
    return names


def enum_names(headers):
    names = set()
    for header in headers:
        text = header.read_text(errors='replace')
        names |= set(re.findall(r'typedef\s+enum\s*\w*\s*\{[^}]*\}\s*(\w+)\s*;', text, re.S))
        names |= set(re.findall(r'\benum\s+(\w+)\s*\{', text))
    return names


def base_type(spelled):
    return re.sub(r'\[\d+\]$', '', spelled).replace('enum ', '').replace('struct ', '').replace('union ', '').replace('const ', '').strip()


def differing(short, wide, tags, enums):
    """{record header: {'names', 'moved', 'kept'}} for the records whose layout depends on the enum size.
    moved: members at another offset with int enums, or of an enum type (read with the wrong width);
    kept: members of a differing struct type at the same offset (their own members are checked inside)."""
    out = {}
    for header, a in short.items():
        b = wide.get(header)
        if not b:
            continue
        if [(f[0], f[1], f[3]) for f in a['fields']] == [(f[0], f[1], f[3]) for f in b['fields']] and a['size'] == b['size']:
            continue
        names = record_names(header, tags)
        if not names:
            continue
        moved = {fa[3] for fa, fb in zip(a['fields'], b['fields']) if fa[:2] != fb[:2] or base_type(fa[2]) in enums}
        out[header] = {'names': names, 'moved': moved, 'kept': set(), 'fields': a['fields']}
    differing_names = {n for record in out.values() for n in record['names']}
    for record in out.values():
        for field in record['fields']:
            if field[3] not in record['moved'] and base_type(field[2]) in differing_names:
                record['kept'].add(field[3])
    return out


# --- 2. mirrors --------------------------------------------------------------------------------

MIRRORS = {  # tree mirror -> SDK typedef
    'struct dusk::native::abi::layout::FrameBuf': 'C3D_FrameBuf',
    'struct dusk::native::abi::layout::RenderTarget': 'C3D_RenderTarget',
    'struct dusk::native::abi::layout::ExceptionInfo': 'ERRF_ExceptionInfo',
    'struct dusk::native::abi::layout::Dvle': 'DVLE_s',
}


def sdk_record(short, tags, name):
    for header, record in short.items():
        if name in record_names(header, tags):
            return record
    return None


def mirrors(work, short, tags, problems):
    source = ('mirror.cpp', '#include "runtime/ctru_abi.hpp"\n#include "runtime/ctru_shader_abi.hpp"\n'
              '#include "runtime/tape_context.hpp"\n'
              'dusk::native::abi::layout::FrameBuf a;dusk::native::abi::layout::RenderTarget b;\n'
              'dusk::native::abi::layout::ExceptionInfo c;dusk::native::abi::layout::Dvle d;DuskC3DContextHead e;\n')
    tree = dump(work, source, ['-std=c++20', *system_flags(cxx=True), '-fno-short-enums', '-I' + str(NATIVE)])
    checked = 0
    for mirror, name in MIRRORS.items():
        ours, sdk = tree.get(mirror), sdk_record(short, tags, name)
        if not ours or not sdk:
            problems.append('mirror %s or SDK %s not found in the layout dumps' % (mirror, name))
            continue
        checked += 1
        if ours['size'] != sdk['size']:
            problems.append('%s is %d bytes, the SDK (short enums) %s is %d' % (mirror, ours['size'], name, sdk['size']))
        for mine, theirs in zip(ours['fields'], sdk['fields']):
            if mine[:2] != theirs[:2]:
                problems.append('%s::%s at %s%s, SDK %s::%s at %s%s' % (mirror, mine[3], mine[0], mine[1] or '', name, theirs[3],
                                                                    theirs[0], theirs[1] or ''))
        if len(ours['fields']) != len(sdk['fields']):
            problems.append('%s has %d members, the SDK %s %d' % (mirror, len(ours['fields']), name, len(sdk['fields'])))
    return tree, checked


def context_checks(work, tree, problems):
    """DuskC3DContextHead and raw offsets into __C3D_Context against Citro3D's internal C3D_Context."""
    source = citro3d_source()
    if not source:
        return 'C3D_Context: Citro3D source not found (set CITRO3D_SOURCE), not checked'
    short = dump(work, ('context.c', '#include <citro3d.h>\n#include "internal.h"\nC3D_Context* x;\n'),
                 [*system_flags(), '-fshort-enums', '-I' + str(source)])
    context = next((r for h, r in short.items() if 'internal.h' in h and any(f[3] == 'gxQueue' for f in r['fields'])), None)
    head = tree.get('struct DuskC3DContextHead')
    if not context or not head:
        problems.append('C3D_Context or DuskC3DContextHead not found in the dumps')
        return 'C3D_Context: not found'
    for mine, theirs in zip(head['fields'], context['fields']):
        if (mine[0], mine[3]) != (theirs[0], theirs[3]):
            problems.append('DuskC3DContextHead::%s at %d, C3D_Context::%s at %d' % (mine[3], mine[0], theirs[3], theirs[0]))
    after = context['fields'][len(head['fields'])]
    if after[0] != head['size'] or after[3] != 'program':
        problems.append('C3D_Context member after the head is %s at %d; gx_pica.cpp reads the program at sizeof(head) = %d'
                        % (after[3], after[0], head['size']))
    members = {f[0]: f[3] for f in context['fields']}
    raw = 0
    for path in sorted(NATIVE.rglob('*.cpp')):
        if 'tests' in path.relative_to(NATIVE).parts:
            continue
        for number, line in enumerate(path.read_text(errors='replace').splitlines(), 1):
            for value in re.findall(r'&__C3D_Context\)\s*\+\s*(0x[0-9a-fA-F]+|\d+)', line):
                raw += 1
                offset = int(value, 0)
                if offset not in members:
                    problems.append('%s:%d: raw offset %s into __C3D_Context is no member of the short-enum C3D_Context'
                                    % (path.relative_to(ROOT), number, value))
    wide = dump(work, ('context-wide.c', '#include <citro3d.h>\n#include "internal.h"\nC3D_Context* x;\n'),
                [*system_flags(), '-fno-short-enums', '-I' + str(source)])
    wide_context = next((r for h, r in wide.items() if 'internal.h' in h and any(f[3] == 'gxQueue' for f in r['fields'])), None)
    moved = [f[3] for f, g in zip(context['fields'], wide_context['fields']) if f[0] != g[0]] if wide_context else []
    return ('C3D_Context: head of %d members and program at %d match; %d raw offsets are members (tex at 0x%x); '
            '%d members move with int enums (first: %s)' % (len(head['fields']), head['size'], raw,
                                                            next((o for o, n in members.items() if n == 'tex'), 0),
                                                            len(moved), moved[0] if moved else '-'))


# --- 3. exact check: the compiler, with the enum-size-dependent members hidden -------------------

SUFFIX = '__enum_size_dependent'
UNAVAILABLE = 'enum-size dependent: read it through dusk::native::abi'
NO_COPY = ('\n#ifdef __cplusplus\n    struct EnumSizeNoCopy { EnumSizeNoCopy() = default; EnumSizeNoCopy(const EnumSizeNoCopy&) = delete; '
           'EnumSizeNoCopy& operator=(const EnumSizeNoCopy&) = delete; } enumSizeNoCopy' + SUFFIX + ';\n#endif\n')
PROBE = '#include <3ds.h>\n#include <citro3d.h>\n#include <citro2d.h>\n#include <tex3ds.h>\n'


def closing_brace(text, start):
    depth = 0
    for i in range(text.index('{', start), len(text)):
        depth += {'{': 1, '}': -1}.get(text[i], 0)
        if depth == 0:
            return i
    raise ValueError('unbalanced braces')


def definition(header, files):
    """(file, offset of the definition) of a dumped record in the original SDK headers."""
    m = re.search(r'\(unnamed at (.*):(\d+):(\d+)\)', header)
    if m:
        path = Path(m.group(1))
        lines = files[path].splitlines(keepends=True)
        return path, sum(len(line) for line in lines[:int(m.group(2)) - 1]) + int(m.group(3)) - 1
    kind, tag = header.split(' ', 1)
    for path, text in files.items():
        found = re.search(r'\b%s\s+%s\s*\{' % (kind, re.escape(tag)), text)
        if found:
            return path, found.start()
    raise SystemExit('definition of %s not found in the SDK headers' % header)


def compile_probe(work, shadow, cxx):
    path = work / ('probe.cpp' if cxx else 'probe.c')
    path.write_text(PROBE)
    flags = [*system_flags(cxx), '-fno-short-enums', '-ferror-limit=0', '-w']
    flags = [str(shadow) if f == str(SDK_INCLUDE) else f for f in flags]
    result = subprocess.run(['clang', *flags, *(['-std=gnu++20'] if cxx else []), str(path)], capture_output=True, text=True,
                            timeout=300)
    return result.stderr


ERROR = re.compile(r'^(.*?):(\d+):(\d+): error: (.*)$', re.M)


def shadow_sdk(work, types, headers):
    """A copy of the SDK headers in which every enum-size-dependent member is renamed (struct body and the
    inline functions that use it), every such struct cannot be copied, and every inline that touches one is
    unavailable. Tree code compiled against it fails exactly where it reads such a member itself."""
    files = {p: p.read_text(errors='replace') for p in headers}
    edits = {p: [] for p in headers}           # (offset, removed length, inserted text)
    for header, record in types.items():
        path, start = definition(header, files)
        end = closing_brace(files[path], start)
        body = files[path][start:end]
        for member in record['moved']:
            for m in re.finditer(r'\b%s\b(?=\s*(?:[;,\[:]|$))' % re.escape(member), body):
                edits[path].append((start + m.end(), 0, SUFFIX))
        edits[path].append((end, 0, NO_COPY))
    moved = {m for record in types.values() for m in record['moved']}
    access = re.compile(r'(?:\.|->)\s*(%s)\b' % '|'.join(sorted(moved, key=len, reverse=True)))
    inlines = {}
    for path, text in files.items():
        for m in re.finditer(r'static\s+inline\s+[\w\s\*]+?\b(\w+)\s*\([^)]*\)\s*\{', text):
            end = closing_brace(text, m.end() - 1)
            inlines[m.group(1)] = (path, m.start(), m.end(), end)
            for a in access.finditer(text, m.end(), end):
                edits[path].append((a.end(1), 0, SUFFIX))
    shadow = work / 'sdk'

    def write(marked):
        for original in headers:
            text, out, last = files[original], [], 0
            for offset, removed, inserted in sorted(edits[original] + marked.get(original, [])):
                out.append(text[last:offset] + inserted)
                last = offset + removed
            out.append(text[last:])
            target = shadow / original.relative_to(SDK_INCLUDE)
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(''.join(out))

    # Accesses renamed in inline bodies that belong to other structs with a member of the same name: the
    # compiler names them; drop those renames until the headers compile again.
    for _ in range(20):
        write({})
        written = {p: sorted(e) for p, e in edits.items()}
        wrong = []
        for cxx in (False, True):
            for m in ERROR.finditer(compile_probe(work, shadow, cxx)):
                found = re.match(r"(?:no member named|field designator) '(\w+)%s'" % SUFFIX, m.group(4))
                if not found:
                    raise SystemExit('the shadow SDK does not compile: ' + m.group(0))
                wrong.append((Path(m.group(1)).resolve(), int(m.group(2)), int(m.group(3)), found.group(1)))
        if not wrong:
            break
        for path, line, column, member in set(wrong):
            original = SDK_INCLUDE / path.relative_to(shadow.resolve())
            shadow_lines = path.read_text().splitlines(keepends=True)
            at = sum(len(x) for x in shadow_lines[:line - 1]) + column - 1
            delta = 0                          # shadow offset -> offset in the original header
            for offset, removed, inserted in written[original]:
                if at < offset + delta:
                    break
                if at < offset + delta + len(inserted):
                    at = offset + delta
                    break
                delta += len(inserted) - removed
            at -= delta
            candidates = sorted(e for e in edits[original] if e[2] == SUFFIX and e[0] - len(member) >= at - 1 and
                                files[original][e[0] - len(member):e[0]] == member)
            if not candidates:
                raise SystemExit('cannot place the compiler error %s:%d:%d' % (path, line, column))
            edits[original].remove(candidates[0])
    else:
        raise SystemExit('the shadow SDK does not converge')
    # Inline functions whose bodies still read a renamed member, and those that call them.
    risky = {name for name, (path, _, begin, end) in inlines.items()
             if any(begin <= e[0] <= end and e[2] == SUFFIX for e in edits[path])}
    while True:
        more = {name for name, (path, _, begin, end) in inlines.items() if name not in risky and
                any(re.search(r'\b%s\s*\(' % r, files[path][begin:end]) for r in risky)}
        if not more:
            break
        risky |= more
    marked = {}
    for name in risky:
        path, start, _, _ = inlines[name]
        marked.setdefault(path, []).append((start, 0, '__attribute__((unavailable("%s"))) ' % UNAVAILABLE))
    write(marked)
    for cxx in (False, True):
        left = ERROR.findall(compile_probe(work, shadow, cxx))
        if left:
            raise SystemExit('the shadow SDK does not compile: %s' % (left[0],))
    return shadow, sorted(risky)


def tree_commands(database, shadow):
    """clang -fsyntax-only commands for the platform sources of the tree, from a compile database of the
    console build (CMAKE_EXPORT_COMPILE_COMMANDS), its paths moved to this tree and the SDK to the shadow.
    A source newer than the database borrows the flags most sources of its folder use (listed).
    Profile flags of a profile-guided build (-fprofile-use ...) are GCC's and say nothing about the
    structs: clang stops on them before it reads the source, and the mutation below then finds nothing."""
    by_source = {}
    for entry in json.loads(Path(database).read_text()):
        file = entry['file']
        cut = file.find('/Source/platforms/3ds/')
        if cut < 0 or 'tests' in Path(file[cut + 1:]).parts:
            continue
        old = file[:cut]
        flags, skip = [], False
        for arg in (entry.get('arguments') or shlex.split(entry['command']))[1:]:
            if skip:
                skip = False
            elif arg in ('-o', '-MF', '-MT', '-MQ'):
                skip = True
            elif arg != '-c' and arg != file and not arg.startswith(('-O', '-g', '-m', '-W', '-fstack-usage', '-ffunction', '-fdata', '-fprofile')):
                arg = arg.replace(old + '/Source', str(ROOT / 'Source'))
                flags.append('-I' + str(shadow) if arg == '-I' + str(SDK_INCLUDE) else arg)
        by_source[Path(file[cut + 1:])] = tuple(flags)
    sources = [p.relative_to(ROOT) for p in sorted(NATIVE.rglob('*')) if p.suffix in ('.cpp', '.c') and p.is_file()
               and not {'tests', 'build', 'vendor'} & set(p.relative_to(NATIVE).parts)]
    commands, borrowed = [], []
    for relative in sources:
        if relative in by_source:
            choices = [by_source[relative]]
        else:                                  # every flag set of the folder, the most used first
            folder = [f for r, f in by_source.items() if r.parent == relative.parent] or list(by_source.values())
            choices = [f for f, _ in collections.Counter(folder).most_common()]
            borrowed.append(relative)
        base = [str(shadow) if f == str(SDK_INCLUDE) else f for f in system_flags(relative.suffix == '.cpp')]
        commands.append((ROOT / relative, [['clang', *base, *f, '-ferror-limit=0', '-w', str(ROOT / relative)] for f in choices]))
    return commands, borrowed


def classify(stderr, names, moved):
    """(findings, unrelated errors) from clang's diagnostics."""
    findings, unrelated = [], []
    for m in ERROR.finditer(stderr):
        where = '%s:%s' % (m.group(1), m.group(2))
        message = m.group(4)
        try:
            where = '%s:%s' % (Path(m.group(1)).resolve().relative_to(ROOT), m.group(2))
        except ValueError:
            pass
        member = re.match(r"no member named '(\w+)' in '(?:struct |union )?([^']+)'", message)
        if member and member.group(2) in names and member.group(1) in moved.get(member.group(2), ()):
            findings.append((where, 'reads %s::%s with this tree\'s offsets' % (member.group(2), member.group(1))))
        elif UNAVAILABLE in message:
            findings.append((where, 'calls SDK inline %s, compiled with this tree\'s offsets' % message.split("'")[1]))
        elif 'deleted' in message and any(re.search(r"'(?:struct )?%s'" % re.escape(n), message) for n in names):
            findings.append((where, 'copies an enum-size-dependent SDK struct by value: ' + message))
        else:
            unrelated.append(where + ': ' + message)
    return findings, unrelated


def run_commands(commands, names, moved):
    def one(item):
        source, choices = item
        for command in choices:               # a source newer than the database: the first flag set that parses
            result = subprocess.run(command, capture_output=True, text=True, timeout=600)
            if 'fatal error' not in result.stderr:
                break
        return source, result.returncode, result.stderr
    findings, unrelated, failed = {}, {}, []
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(2, (os.cpu_count() or 4) // 2)) as pool:
        for source, code, stderr in pool.map(one, commands):
            found, other = classify(stderr, names, moved)
            for where, what in found:
                findings.setdefault((where, what), source)
            for line in other:
                unrelated.setdefault(line, source)
            if 'fatal error' in stderr:
                failed.append((source, next(m.group(0) for m in re.finditer(r'.*fatal error.*', stderr))))
    return findings, unrelated, failed


NEGATIVE = '''#include <3ds.h>
#include <citro3d.h>
struct View { bool used; int type; };
int probe(C3D_RenderTarget* t, C3D_FrameBuf* fb, DVLE_s* d, ERRF_ExceptionInfo* e, View* v) {
    int n = 0;
    n += t->frameBuf.width + v->used + v->type;     // clean: same offset both ways, and a struct of the tree
    C3D_RenderTargetClear(t, C3D_CLEAR_ALL, 0, 0);  // clean: passes &frameBuf (same offset) to the library
    n += fb->colorFmt;                              // EXPECT
    n += t->used;                                   // EXPECT
    n += t->screen;                                 // EXPECT
    n += t->frameBuf.depthMask;                     // EXPECT
    n += d->outmapMask;                             // EXPECT
    n += e->fsr;                                    // EXPECT
    C3D_FrameBuf copy = t->frameBuf;                // EXPECT
    (void)copy;
    C3D_FrameBufAttrib(fb, 1, 1, false);            // EXPECT
    C3D_RenderTargetDetachOutput(t);                // EXPECT
    return n;
}
'''


def exact_controls(work, shadow, names, moved, problems):
    path = work / 'negative.cpp'
    path.write_text(NEGATIVE)
    flags = [str(shadow) if f == str(SDK_INCLUDE) else f for f in system_flags(cxx=True)]
    result = subprocess.run(['clang', *flags, '-std=gnu++20', '-fno-short-enums', '-ferror-limit=0', '-w', str(path)],
                            capture_output=True, text=True, timeout=300)
    findings, unrelated = classify(result.stderr, names, moved)
    expected = {n for n, line in enumerate(NEGATIVE.splitlines(), 1) if '// EXPECT' in line}
    got = {int(where.rsplit(':', 1)[1]) for where, _ in findings if where.split(':')[0].endswith('negative.cpp')}
    if got != expected or unrelated:
        problems.append('exact check negative control: expected findings on lines %s, got %s, other errors %s'
                        % (sorted(expected), sorted(got), unrelated[:3]))
    return len(got & expected), len(expected)


def tree_mutation(work, commands, names, moved, problems):
    """The same pipeline on a real platform source with one injected read of C3D_RenderTarget::used (a
    member the name gate does not list): exactly that line must be found."""
    source, command = next(((s, c[0]) for s, c in commands if s.name == 'gx_framebuffer_ctru.cpp'), (commands[0][0], commands[0][1][0]))
    mutation = work / 'mutation.hpp'
    mutation.write_text('#include <citro3d.h>\n'
                        'static inline int duskEnumSizeMutation(C3D_RenderTarget* t) { return t->used + t->frameBuf.width; }\n')
    result = subprocess.run([*command[:-1], '-include', str(mutation), command[-1]], capture_output=True, text=True, timeout=600)
    found, _ = classify(result.stderr, names, moved)
    hits = [w for w, _ in found if w.split(':')[0].endswith('mutation.hpp')]
    if hits != [str(mutation) + ':2'] and [h.rsplit(':', 1)[1] for h in hits] != ['2']:
        problems.append('exact check on %s with an injected C3D_RenderTarget::used read found %s' % (source.name, hits or 'nothing'))
        return 0
    return 1


def compile_database():
    if os.environ.get('DUSK_COMPILE_COMMANDS'):
        return Path(os.environ['DUSK_COMPILE_COMMANDS'])
    for parent in [ROOT, *ROOT.parents][:6]:
        candidates = sorted((parent / 'Build').glob('*/compile_commands.json'), key=lambda p: p.stat().st_mtime, reverse=True)
        for candidate in candidates:
            if '/Source/platforms/3ds/main.cpp' in candidate.read_text(errors='replace'):
                return candidate
    return None


# --- 4. the name-based gate against the exact sets -----------------------------------------------

def gate_catches(member, type_names):
    if member in check_ctru_abi.MEMBERS:
        return True
    return 'ERRF_ExceptionInfo' in type_names and bool(check_ctru_abi.EXCEPTION_FIELD.fullmatch('->' + member))


def gate_gaps(types, risky):
    """Members and inlines the name-based gate does not list, for the structs and inlines the platform
    sources name. The exact check covers them; the name gate cannot list a common name like 'used'
    without firing on every struct of the tree that has one."""
    sources = [(p, p.read_text(errors='replace')) for p in sorted(NATIVE.rglob('*'))
               if p.suffix in ('.cpp', '.hpp', '.c', '.h') and p.is_file() and not {'tests', 'build'} & set(p.relative_to(NATIVE).parts)
               and p.name not in ('ctru_abi.hpp', 'ctru_shader_abi.hpp')]
    gaps, named = [], 0
    for header, record in sorted(types.items(), key=lambda kv: sorted(kv[1]['names'])):
        if not any(re.search(r'\b%s\b' % re.escape(n), text) for n in record['names'] for _, text in sources):
            continue
        named += 1
        gaps += ['%s::%s' % (sorted(record['names'])[0], m) for m in sorted(record['moved']) if not gate_catches(m, record['names'])]
    listed = set(re.findall(r'\w+', check_ctru_abi.INLINES.pattern.split('(', 1)[1].split(')', 1)[0]))
    called = {name for name in risky for _, text in sources if re.search(r'\b%s\s*\(' % name, text)}
    gaps += ['inline %s()' % name for name in sorted(called - listed)]
    for name in sorted(listed - set(risky)):
        gaps.append('the gate lists inline %s(), which touches no enum-size-dependent member' % name)
    return named, gaps


SDK_HEADER = re.compile(r'#\s*include\s*[<"](3ds\.h|citro3d\.h|citro2d\.h|tex3ds\.h|3ds/|c3d/|c2d/)')


def outside_sources(problems):
    for path in sorted((ROOT / 'Source').rglob('*')):
        if path.suffix not in ('.cpp', '.hpp', '.c', '.h') or not path.is_file() or NATIVE in path.parents:
            continue
        if SDK_HEADER.search(path.read_text(errors='replace')):
            problems.append('%s includes an SDK header outside Source/platforms/3ds (the gate scans only that folder)'
                            % path.relative_to(ROOT))


# --- 5. negative controls of the name-based gate --------------------------------------------------

def negative_controls(problems):
    cases = {f'member_{m}.cpp': (f'void f(C3D_FrameBuf* fb){{ auto x = fb->{m}; }}\n', True) for m in check_ctru_abi.MEMBERS}
    cases.update({
        'dvle_index.cpp': ('void f(DVLB_s* b){ auto* p = &b->DVLE[1]; }\n', True),
        'dvle_zero.cpp': ('void f(DVLB_s* b){ auto* p = &b->DVLE[0]; }\n', False),
        'inline.cpp': ('void f(C3D_RenderTarget* t){ C3D_RenderTargetDetachOutput(t); }\n', True),
        'accessor.cpp': ('unsigned f(const C3D_FrameBuf* fb){ return abi::colorFormat(fb); }\n', False),
        'comment.cpp': ('// fb->colorFmt is read through abi::colorFormat\n', False),
        'exception.cpp': ('void f(ERRF_ExceptionInfo* sdkInfo){ auto x = sdkInfo->fsr; }\n', True),
    })
    passed = 0
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        for name, (text, fires) in cases.items():
            for old in root.glob('*.cpp'):
                old.unlink()
            (root / name).write_text(text)
            if bool(check_ctru_abi.scan(root)) == fires:
                passed += 1
            else:
                problems.append('name gate negative control %s: the gate %s' % (name, 'stayed quiet' if fires else 'fired'))
    return passed, len(cases)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--compile-commands', help='compile_commands.json of a console build (default: newest under Build/)')
    args = parser.parse_args()
    problems = []
    headers = sorted(SDK_INCLUDE.rglob('*.h'))
    tags = typedef_names(headers)
    enums = enum_names(headers)
    with tempfile.TemporaryDirectory(prefix='ctru-abi-') as folder:
        work = Path(folder)
        sdk = ('sdk.c', PROBE)
        short = dump(work, sdk, [*system_flags(), '-fshort-enums'])
        wide = dump(work, sdk, [*system_flags(), '-fno-short-enums'])
        types = differing(short, wide, tags, enums)
        tree, mirrored = mirrors(work, short, tags, problems)
        context = context_checks(work, tree, problems)
        shadow, risky = shadow_sdk(work, types, headers)
        names = {n for record in types.values() for n in record['names']}
        moved = {n: record['moved'] for record in types.values() for n in record['names']}
        controls_exact = exact_controls(work, shadow, names, moved, problems)
        database = Path(args.compile_commands) if args.compile_commands else compile_database()
        if not database:
            problems.append('no compile_commands.json of a console build found (pass --compile-commands)')
            commands, missing, findings, unrelated, failed, mutation = [], [], {}, {}, [], 0
        else:
            commands, missing = tree_commands(database, shadow)
            findings, unrelated, failed = run_commands(commands, names, moved)
            mutation = tree_mutation(work, commands, names, moved, problems)
    named, gaps = gate_gaps(types, risky)
    outside_sources(problems)
    controls_name = negative_controls(problems)
    tree_findings = check_ctru_abi.scan(NATIVE)
    problems += ['name gate on the tree: ' + f for f in tree_findings]
    cmake = (NATIVE / 'CMakeLists.txt').read_text()
    if not re.search(r'add_custom_target\(dusk_check_ctru_abi\b', cmake) or 'add_dependencies(dusklight-native dusk_check_ctru_abi)' not in cmake:
        problems.append('CMakeLists.txt does not run the name gate before dusklight-native')

    for header, record in sorted(types.items(), key=lambda kv: sorted(kv[1]['names'])):
        print('enum-size-dependent: %-36s moved: %s%s' % ('/'.join(sorted(record['names'])), ', '.join(sorted(record['moved'])),
                                                        ('; same offset, checked inside: ' + ', '.join(sorted(record['kept'])))
                                                        if record['kept'] else ''))
    print('SDK inlines that touch them (unavailable in the exact check): ' + ', '.join(risky))
    print(context)
    print('exact check: %s; %d platform sources compiled (%d newer than the database, with their folder\'s flags: %s), '
          '%d with a fatal error' % (database, len(commands), len(missing), ', '.join(str(m) for m in missing) or '-', len(failed)))
    for source, error in failed:
        print('not checked (fatal compiler error): %s: %s' % (source.relative_to(ROOT), error.split('fatal error: ', 1)[-1]))
        if SDK_HEADER.search(source.read_text(errors='replace')):
            problems.append('%s includes an SDK header and could not be compiled for the exact check' % source.relative_to(ROOT))
    allowed = [(w, s) for w, s in findings if Path(w.split(':')[0]).name in ('ctru_abi.hpp', 'ctru_shader_abi.hpp')]
    real = sorted(k for k in findings if k not in allowed)
    for line, source in sorted(unrelated.items())[:20]:
        print('other compiler error (not about the enum size; %s): %s' % (source.relative_to(ROOT), line))
    for gap in gaps:
        print('name gate gap (covered by the exact check):', gap)
    for where, what in real:
        problems.append('%s: %s' % (where, what))
    for problem in problems:
        print('COUNTEREXAMPLE', problem)
    print('ctru abi gate: %d SDK records compared both ways, %d depend on the enum size (%d named by the platform sources), '
          '%d mirrors equal to the short-enum SDK; exact check %d sources, %d reads outside the abi headers '
          '(%d inside them), negative controls %d/%d, real-source mutation %d/1; name gate %d gaps, negative controls %d/%d, %d findings on the tree; '
          '%d counterexamples'
          % (len(short), len(types), named, mirrored, len(commands), len(real), len(allowed), *controls_exact, mutation, len(gaps),
             *controls_name, len(tree_findings), len(problems)))
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
