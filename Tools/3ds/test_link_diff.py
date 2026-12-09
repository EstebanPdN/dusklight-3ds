#!/usr/bin/env python3
"""Verify the native Link's kept diff (J3DNativeLinkDiff.h) against the original lists, with planted faults and a shape packet several materials share."""
import argparse, hashlib, json, os, subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    out = parser.parse_args().output
    out.mkdir(parents=True, exist_ok=False)
    test = ROOT/'Source/platforms/3ds/tests/link_diff_test.cpp'
    header = ROOT/'Source/libs/JSystem/src/J3DGraphBase/J3DNativeLinkDiff.h'
    inputs = [Path(__file__).resolve(), test, header]
    hashes = {str(x.relative_to(ROOT)): hashlib.sha256(x.read_bytes()).hexdigest() for x in inputs}
    common = ['-std=c++20', '-Wall', '-Wextra', '-Werror']
    # devkitARM: $DEVKITARM, /opt/devkitpro or ~/devkitpro.
    candidates = [Path(os.environ['DEVKITARM'])/'bin/arm-none-eabi-g++'] if os.environ.get('DEVKITARM') else []
    candidates += [Path('/opt/devkitpro/devkitARM/bin/arm-none-eabi-g++'),
                   Path.home()/'devkitpro/devkitARM/bin/arm-none-eabi-g++']
    arm = str(next((c for c in candidates if c.exists()), candidates[0]))
    commands = [['clang++', *common, '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                 str(test), '-o', str(out/'test')],
                [arm, *common, '-O2', '-g', '-march=armv6k', '-mtune=mpcore', '-mfloat-abi=hard', '-mfpu=vfp',
                 '-mtp=soft', '-D__3DS__', '-fstack-usage', '-c', str(test), '-o', str(out/'link-diff-arm.o')]]
    receipt = {'status': 'running', 'commands': commands, 'input_sha256': hashes,
               'origin': 'host ASan/UBSan execution of the kept-diff logic against a model of J3D\'s double buffer, '
                         'and ARM compilation; no GPU, emulator or console execution',
               'limits': ['the parts\' bytes are a model of J3D\'s block writers, not J3DMatBlock.cpp; the members '
                          'each real block reads are checked by the game\'s verify mode (link-native.txt diffv)',
                          'speed is not measured here']}
    report = out/'results.json'
    report.write_text(json.dumps(receipt)+'\n')
    try:
        with (out/'build.log').open('w') as log:
            for command in commands:
                subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=180)
        result = subprocess.run([str(out/'test')], capture_output=True, text=True, timeout=120,
                                env={**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1',
                                     'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'})
        (out/'test.log').write_text(result.stdout+result.stderr)
        print(result.stdout+result.stderr, end='')
        result.check_returncode()
        assert 'link diff test: pass' in result.stdout
        assert hashes == {str(x.relative_to(ROOT)): hashlib.sha256(x.read_bytes()).hexdigest() for x in inputs}
        receipt.update(status='pass', input_unchanged=True)
    except (OSError, subprocess.SubprocessError, AssertionError) as error:
        receipt.update(status='fail', error=str(error))
        print((out/'build.log').read_text())
    finally:
        report.write_text(json.dumps(receipt, indent=2)+'\n')
    return int(receipt['status'] != 'pass')


if __name__ == '__main__':
    raise SystemExit(main())
