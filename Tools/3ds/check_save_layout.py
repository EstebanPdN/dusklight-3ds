#!/usr/bin/env python3
"""The save structure has the same layout with short and with int-sized enums.

I-LOAD-8 (docs/INVARIANTS.md, ADR 0002): the game is built with
-fno-short-enums since Alpha 2, the builds before it used devkitARM's default
-fshort-enums. A save is the bytes of `dSv_save_c` (d_save.cpp
card_to_memory: memcpy of sizeof(dSv_save_c)), so saves of earlier builds stay
valid only if every field of it has the same offset, size and type under both
settings, and the whole is 0x958 bytes as on the GameCube.

The check compiles one probe translation unit with the real cross compiler
(devkitARM's arm-none-eabi-g++, the game's flags) twice, once with each enum
setting, reads the DWARF of `dSv_save_c` (every nested member: its path, byte
offset, byte size and type), and compares the two flattened layouts field by
field. It also lists every enumeration-typed field (the only kind the setting
can move). Exhaustive over the structure: a pass is a proof for this compiler.

The build itself carries `static_assert(sizeof(dSv_save_c) == 0x958)` in
d_save.cpp (3DS only); this gate adds the field-by-field comparison the
assertion cannot make.

  python3 -I Tools/3ds/check_save_layout.py [--devkitpro ~/devkitpro]

Without devkitARM it prints "skipped" and exits 0 (CI has no ARM toolchain).
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'Source'
EXPECTED_SIZE = 0x958


def flags(devkitpro):
    s = SOURCE
    return ['-DAVOID_UB=1', '-DDUSK_BUILDING_GAME=1', '-DDUSK_SCENE_TEXTURES=1', '-DDUSK_TARGET_3DS=1', '-DMTX_USE_PS=1',
            '-DPARTIAL_DEBUG=1', '-DTARGET_PC=1', '-DVERSION=0',
            f'-I{s}/include', f'-I{s}/libs/JSystem/include', f'-I{s}/extern/aurora/include',
            f'-I{s}/extern/aurora/include/dolphin', f'-I{s}/sdk/include', f'-I{s}/src', f'-I{devkitpro}/libctru/include',
            f'-I{s}/assets/GZ2E01', '-march=armv6k', '-mtune=mpcore', '-mfloat-abi=hard', '-mfpu=vfp', '-mtp=soft',
            '-D__3DS__', '-std=gnu++20', '-include', f'{s}/extern/aurora/include/dolphin/types.h',
            '-include', f'{s}/include/global.h', '-w', '-g', '-gdwarf-4', '-O0', '-c']


DIE = re.compile(r'^\s*<(\d+)><([0-9a-f]+)>: Abbrev Number: (\d+)(?: \((\w+)\))?')
ATTR = re.compile(r'^\s*<[0-9a-f]+>\s+(DW_AT_\w+)\s*:\s*(.*)$')


def read_dies(readelf, obj):
    text = subprocess.run([readelf, '--debug-dump=info', '--wide', str(obj)], check=True, capture_output=True,
                          text=True).stdout
    dies, stack = {}, []
    current = None
    for line in text.splitlines():
        m = DIE.match(line)
        if m:
            depth, offset, tag = int(m.group(1)), int(m.group(2), 16), m.group(4)
            del stack[depth:]
            if not tag:  # end of children
                current = None
                continue
            current = {'tag': tag, 'attrs': {}, 'children': [], 'offset': offset}
            dies[offset] = current
            if stack:
                stack[-1]['children'].append(current)
            stack.append(current)
            continue
        a = ATTR.match(line)
        if a and current is not None:
            current['attrs'][a.group(1)] = a.group(2).strip()
    return dies


def name_of(die):
    value = die['attrs'].get('DW_AT_name', '')
    return re.sub(r'^(?:\([^)]*\)\s*)+:?\s*', '', value)


def ref(die, attr='DW_AT_type'):
    value = die['attrs'].get(attr)
    if not value:
        return None
    m = re.search(r'<0x([0-9a-f]+)>', value)
    return int(m.group(1), 16) if m else None


def number(value):
    value = re.sub(r'^\((?:data|sdata|udata)\w*\)\s*', '', value)
    m = re.match(r'(0x[0-9a-f]+|\d+)', value)
    return int(m.group(1), 0) if m else None


def flatten(dies, type_offset, base, path, out, enums):
    """Appends (path, offset, size, type) for every scalar leaf of the type."""
    die = dies[type_offset]
    tag = die['tag']
    if tag in ('DW_TAG_typedef', 'DW_TAG_const_type', 'DW_TAG_volatile_type'):
        return flatten(dies, ref(die), base, path, out, enums)
    if tag == 'DW_TAG_array_type':
        element = ref(die)
        bounds = [c for c in die['children'] if c['tag'] == 'DW_TAG_subrange_type']
        count = 1
        for b in bounds:
            count *= number(b['attrs'].get('DW_AT_upper_bound', '-1')) + 1
        size = element_size(dies, element)
        for i in range(count):
            flatten(dies, element, base + i * size, f'{path}[{i}]', out, enums)
        return
    if tag in ('DW_TAG_class_type', 'DW_TAG_structure_type', 'DW_TAG_union_type'):
        size = number(die['attrs'].get('DW_AT_byte_size', '0'))
        out.append((path or '.', base, size, tag[7:] + ' ' + name_of(die)))
        for child in die['children']:
            if child['tag'] == 'DW_TAG_inheritance':
                flatten(dies, ref(child), base + number(child['attrs']['DW_AT_data_member_location']),
                        f'{path}<base>', out, enums)
            if child['tag'] != 'DW_TAG_member' or 'DW_AT_data_member_location' not in child['attrs']:
                continue
            flatten(dies, ref(child), base + number(child['attrs']['DW_AT_data_member_location']),
                    f'{path}.{name_of(child)}', out, enums)
        return
    if tag == 'DW_TAG_enumeration_type':
        enums.append(path)
    out.append((path, base, element_size(dies, type_offset), tag[7:] + ' ' + name_of(die)))


def element_size(dies, offset):
    die = dies[offset]
    if 'DW_AT_byte_size' in die['attrs']:
        return number(die['attrs']['DW_AT_byte_size'])
    if die['tag'] in ('DW_TAG_typedef', 'DW_TAG_const_type', 'DW_TAG_volatile_type'):
        return element_size(dies, ref(die))
    if die['tag'] == 'DW_TAG_array_type':
        count = 1
        for b in die['children']:
            if b['tag'] == 'DW_TAG_subrange_type':
                count *= number(b['attrs'].get('DW_AT_upper_bound', '-1')) + 1
        return count * element_size(dies, ref(die))
    raise SystemExit(f'no size for DIE {offset:#x} {die["tag"]}')


SAVE_PROBE = '#include "d/d_save.h"\ndSv_save_c duskSaveLayoutProbe;\n'
# The self-test: a planted enum field must make the two layouts differ.
PLANTED_PROBE = ('enum Small { smallA, smallB };\n'
                 'class dSv_save_c { public: unsigned char a; Small b; unsigned char c; };\n'
                 'dSv_save_c duskSaveLayoutProbe;\n')


def layout(compiler, readelf, devkitpro, enum_flag, work, source=SAVE_PROBE):
    probe = work / 'save_probe.cpp'
    probe.write_text(source)
    obj = work / f'save_probe{enum_flag}.o'
    subprocess.run([compiler, *flags(devkitpro), enum_flag, '-o', str(obj), str(probe)], check=True)
    dies = read_dies(readelf, obj)
    classes = [d for d in dies.values() if d['tag'] == 'DW_TAG_class_type' and name_of(d) == 'dSv_save_c'
               and 'DW_AT_byte_size' in d['attrs']]
    if len(classes) != 1:
        raise SystemExit(f'{enum_flag}: expected one complete dSv_save_c in the DWARF, found {len(classes)}')
    out, enums = [], []
    flatten(dies, classes[0]['offset'], 0, '', out, enums)
    return out, enums


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--devkitpro', type=Path,
                        default=Path(os.environ.get('DEVKITPRO', Path.home() / 'devkitpro')))
    args = parser.parse_args()
    devkitpro = args.devkitpro.expanduser()
    if not (devkitpro / 'devkitARM/bin/arm-none-eabi-g++').exists():
        devkitpro = Path('/opt/devkitpro')
    compiler = devkitpro / 'devkitARM/bin/arm-none-eabi-g++'
    readelf = devkitpro / 'devkitARM/bin/arm-none-eabi-readelf'
    if not compiler.exists() or not readelf.exists():
        print('save layout: skipped (no devkitARM; the build keeps its static_assert)')
        return 0
    with tempfile.TemporaryDirectory(prefix='save-layout-') as work:
        work = Path(work)
        wide, wide_enums = layout(compiler, readelf, devkitpro, '-fno-short-enums', work)
        short, short_enums = layout(compiler, readelf, devkitpro, '-fshort-enums', work)
        planted_wide, planted_enums = layout(compiler, readelf, devkitpro, '-fno-short-enums', work, PLANTED_PROBE)
        planted_short, _ = layout(compiler, readelf, devkitpro, '-fshort-enums', work, PLANTED_PROBE)
    failures = []
    if planted_wide == planted_short or planted_enums != ['.b']:
        failures.append('SELF-TEST the comparison did not see a planted enum field change size')
    total = wide[0][2]
    if total != EXPECTED_SIZE:
        failures.append(f'COUNTEREXAMPLE sizeof(dSv_save_c)={total:#x} with -fno-short-enums, expected {EXPECTED_SIZE:#x}')
    if short[0][2] != EXPECTED_SIZE:
        failures.append(f'COUNTEREXAMPLE sizeof(dSv_save_c)={short[0][2]:#x} with -fshort-enums, expected {EXPECTED_SIZE:#x}')
    if len(wide) != len(short):
        failures.append(f'COUNTEREXAMPLE field count differs: {len(wide)} int enums, {len(short)} short enums')
    for a, b in zip(wide, short):
        if a != b:
            failures.append(f'COUNTEREXAMPLE field differs: int enums {a} short enums {b}')
            if len(failures) > 20:
                break
    # Every byte of the structure is covered by exactly one leaf or is padding.
    leaves = [f for f in wide if not f[3].startswith(('class_type', 'structure_type', 'union_type'))]
    covered = bytearray(total)
    for path, offset, size, kind in leaves:
        if offset + size > total:
            failures.append(f'COUNTEREXAMPLE {path} ends past the structure ({offset:#x}+{size})')
            continue
        for i in range(offset, offset + size):
            covered[i] += 1
    overlap = sum(1 for c in covered if c > 1)
    padding = sum(1 for c in covered if c == 0)
    if overlap and not any(f[3].startswith('union_type') for f in wide):
        failures.append(f'COUNTEREXAMPLE {overlap} bytes covered by two fields outside a union')
    for line in failures:
        print(line)
    enum_note = ', '.join(sorted(set(wide_enums))) if wide_enums else 'none'
    print(f'save layout: {"FAIL" if failures else "pass"}: dSv_save_c {total:#x} bytes, {len(leaves)} scalar fields '
          f'({len(wide)} entries with the structures) identical with -fshort-enums and -fno-short-enums, '
          f'{padding} padding bytes, enumeration-typed fields: {enum_note}')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
