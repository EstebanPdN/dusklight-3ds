#!/usr/bin/env python3
"""Host test of the LOD bias of generated texture levels (I-PICA-19, protocol item P23).

world_mip_bias_test.cpp runs runtime/gx_world_mip_bias.hpp, which
bindGxTexture (gx_texture_pica.cpp) and the texture-levels-bias.txt reader
(game_startup.cpp) call: exhaustive over the GX sampler biases and the bind's
switches, for world biases over the file's whole range; the Alpha 25 mipsharp
and a mipsharp that ignores the file must fail (negative control).
What a bias costs or shows on the PICA only a console says.

    python3 -I Tools/3ds/test_world_mip_bias.py
"""
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
# -O2 with UBSan: about 90 million binds; -ffp-contract=off as on the ARM11.
FLAGS = ['-std=c++20', '-O2', '-g', '-ffp-contract=off', '-fsanitize=undefined', '-fno-omit-frame-pointer',
         '-Wall', '-Wextra', '-Werror']
SUMMARY = re.compile(r'^world mip bias: .*failures=0$', re.M)


def main():
    env = {**os.environ, 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
    with tempfile.TemporaryDirectory(prefix='world-mip-bias-') as work:
        binary = Path(work) / 'world-mip-bias-test'
        subprocess.run(['clang++', *FLAGS, str(ROOT / 'Source/platforms/3ds/tests/world_mip_bias_test.cpp'),
                        '-o', str(binary)], cwd=ROOT, check=True)
        result = subprocess.run([str(binary)], cwd=ROOT, capture_output=True, text=True, env=env, timeout=600)
    output = (result.stdout + result.stderr).strip().splitlines()
    status = 'pass' if result.returncode == 0 and SUMMARY.search(result.stdout) else 'fail'
    print(json.dumps({'status': status, 'origin': 'host synthetic (exhaustive)', 'output': output}, indent=2))
    return 0 if status == 'pass' else 1


if __name__ == '__main__':
    raise SystemExit(main())
