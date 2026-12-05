#!/usr/bin/env python3
"""The game compiles with DUSK_GAME_DIAGNOSTICS OFF as well as ON (I-BUILD-11).

The owner's alphas are built with the test console (DUSK_GAME_DIAGNOSTICS=ON),
the public betas without it (the CMake default, OFF). A change tested only in
one configuration can break the other. CI builds no ARM target, and a full 3DS
build is not a host check, so this gate does the part that can be done per
translation unit:

1. Every source that names the macro, or includes a header that switches on
   it (runtime/release.hpp, runtime/beta_screen.hpp), is compiled with
   devkitARM's arm-none-eabi-g++ -fsyntax-only (the kernel target's flags)
   twice: with -DDUSK_GAME_DIAGNOSTICS=1 and without. beta_screen.cpp, which
   only the OFF build compiles, is compiled OFF only.
2. A game source (Source/src, Source/libs) that names the macro is compiled
   by dusk_original_gameplay or dusk_original_environment, which copy the
   kernel's definitions before DUSK_GAME_DIAGNOSTICS=1 is added to the kernel.
   Since P44 (2026-12-04) CMake adds the macro to both game targets too, after
   their copy; this gate checks that order in CMakeLists.txt and compiles each
   such game source ON and OFF like the kernel units. Without that CMake line
   the block is compiled in neither configuration (dead code): a counterexample
   (it was the known one before P44: the Zora water probe of d_a_bg_obj.cpp).

What remains for a full build: the link of each configuration (a symbol
defined under one value and used under the other unconditionally), the
packaging and the zstd/portlibs objects. Without devkitARM the compile part
is skipped (CI) and only the static part runs.

  python3 -I Tools/3ds/check_diagnostics_off.py [--devkitpro ~/devkitpro]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'Source'
MACRO = 'DUSK_GAME_DIAGNOSTICS'
SWITCHING_HEADERS = ('release.hpp', 'beta_screen.hpp')
OFF_ONLY = {'Source/platforms/3ds/runtime/beta_screen.cpp'}
KERNEL_DIRS = ('Source/platforms/3ds/',)


def kernel_flags(devkitpro):
    s = SOURCE
    return ['-DAVOID_UB=1', '-DDUSK_BUILDING_GAME=1', '-DDUSK_GAME_STARTUP=1', '-DDUSK_SCENE_ENVIRONMENT_STARTUP=1',
            '-DDUSK_SCENE_TEXTURES=1', '-DDUSK_TARGET_3DS=1', '-DMTX_USE_PS=1', '-DPARTIAL_DEBUG=1', '-DTARGET_PC=1',
            '-DVERSION=0', '-DDUSK_DUMP_BUILD_ID="diagnostics-off-gate"',
            f'-I{s}/assets/GZ2E01', f'-I{s}/include', f'-I{s}/libs/JSystem/include', f'-I{s}/extern/aurora/include',
            f'-I{s}/extern/aurora/include/dolphin', f'-I{s}/sdk/include', f'-I{s}/src', f'-I{devkitpro}/libctru/include',
            f'-I{s}/libs/freeverb/include', f'-I{s}/libs/freeverb/include/freeverb',
            f'-I{devkitpro}/portlibs/3ds/include',
            '-march=armv6k', '-mtune=mpcore', '-mfloat-abi=hard', '-mfpu=vfp', '-mtp=soft', '-D__3DS__',
            '-std=gnu++20', '-fno-short-enums', '-include', f'{s}/extern/aurora/include/dolphin/types.h',
            '-include', f'{s}/include/global.h', '-Wno-multichar', '-Wno-deprecated-declarations', '-fsyntax-only']


GAME_TARGETS = ('dusk_original_gameplay', 'dusk_original_environment')


GAME_BLOCK = re.compile(r'\n[ \t]*# The original game targets copied.*?\n[ \t]*endforeach\(\)\n', re.S)


def game_targets_get_macro(text):
    """True when CMakeLists.txt adds the macro to both game targets inside if(DUSK_GAME_DIAGNOSTICS),
    after each target copied the kernel's COMPILE_DEFINITIONS (a later copy would drop it)."""
    adds = re.search(r'if\(DUSK_GAME_DIAGNOSTICS\)\s*\n(?:[^\n]*\n){0,12}?\s*foreach\(game_target ' +
                     ' '.join(GAME_TARGETS) + r'\)\s*\n\s*if\(TARGET \$\{game_target\}\)\s*\n\s*'
                     r'target_compile_definitions\(\$\{game_target\} PRIVATE ' + MACRO + r'=1\)', text)
    if not adds:
        return False
    for target in GAME_TARGETS:
        copy = text.rfind(f'set_target_properties({target} PROPERTIES ${{property}} "${{value}}")')
        if copy < 0 or copy > adds.start():
            return False
    return True


def users():
    """Sources that name the macro or include a header switching on it."""
    found = []
    include = re.compile(r'#\s*include\s*[<"][^>"]*(' + '|'.join(map(re.escape, SWITCHING_HEADERS)) + r')[>"]')
    for path in sorted(SOURCE.rglob('*')):
        if path.suffix not in ('.cpp', '.c', '.hpp', '.h', '.inc') or not path.is_file():
            continue
        rel = path.relative_to(ROOT).as_posix()
        if '/tests/' in rel:
            continue
        text = path.read_text(errors='replace')
        names = MACRO in text
        includes = bool(include.search(text))
        if names or includes:
            found.append((rel, names, includes))
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--devkitpro', type=Path, default=Path(os.environ.get('DEVKITPRO', Path.home() / 'devkitpro')))
    args = parser.parse_args()
    devkitpro = args.devkitpro.expanduser()
    if not (devkitpro / 'devkitARM/bin/arm-none-eabi-g++').exists():
        devkitpro = Path('/opt/devkitpro')
    compiler = devkitpro / 'devkitARM/bin/arm-none-eabi-g++'
    failures, known = [], []
    sources = users()
    cmake = (SOURCE / 'platforms/3ds/CMakeLists.txt').read_text()
    game_ok = game_targets_get_macro(cmake)
    # Negative control: the CMakeLists.txt before P44 (the block removed) must be refused.
    old_cmake, removed = GAME_BLOCK.subn('\n', cmake)
    if removed != 1 or game_targets_get_macro(old_cmake):
        failures.append('COUNTEREXAMPLE negative control: the CMakeLists.txt without the P44 block is not refused')
    for rel, names, _ in sources:
        if names and not rel.startswith(KERNEL_DIRS) and not game_ok:
            failures.append(f'COUNTEREXAMPLE {rel}: names {MACRO}, but its CMake target (dusk_original_*) copies the '
                            'kernel definitions before the macro is added and CMakeLists.txt does not add it to the '
                            'game targets afterwards: the block is compiled in neither configuration')
    game_units = [rel for rel, names, _ in sources
                  if names and rel.endswith(('.cpp', '.c')) and not rel.startswith(KERNEL_DIRS)]
    units = [rel for rel, _, _ in sources if rel.endswith(('.cpp', '.c')) and rel.startswith(KERNEL_DIRS)]
    units += game_units
    for header_user in ('Source/platforms/3ds/runtime/beta_screen.cpp',):
        if header_user not in units and (ROOT / header_user).exists():
            units.append(header_user)
    compiled = 0
    if compiler.exists():
        jobs = []
        for rel in units:
            for on in ((False,) if rel in OFF_ONLY else (False, True)):
                jobs.append((rel, on))

        def run(job):
            rel, on = job
            command = [str(compiler), *kernel_flags(devkitpro), *([f'-D{MACRO}=1'] if on else []), str(ROOT / rel)]
            result = subprocess.run(command, capture_output=True, text=True)
            return rel, on, result

        with ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
            for rel, on, result in pool.map(run, jobs):
                compiled += 1
                if result.returncode:
                    failures.append(f'COUNTEREXAMPLE {rel} does not compile with {MACRO} {"ON" if on else "OFF"}:\n'
                                    + result.stderr[-3000:])
        mode = f'{compiled} compiles of {len(units)} units with devkitARM (-fsyntax-only, ON and OFF)'
    else:
        mode = 'compile part skipped (no devkitARM)'
    for line in failures + known:
        print(line)
    print(f'diagnostics on/off: {"FAIL" if failures else "pass"}: {len(sources)} sources switch on {MACRO}, {mode}, '
          f'{len(game_units)} game units among them (the game targets get the macro after their copy: '
          f'{"yes" if game_ok else "no"}), {len(known)} known counterexamples (game code that never sees the macro)')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
