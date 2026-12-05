#!/usr/bin/env python3
"""P14: vertex layouts. Stride = sum of attribute sizes for every layout the renderer can build.

1. The layout space is closed: the only production sources that build
   attribute layouts or vertex buffers (AttrInfo_*, BufInfo_*, the getters,
   the attribute-buffer registers) are gx_geometry_pica.cpp (the GX adapter),
   native/renderer.cpp (from native/contracts.hpp vertexLoaders only) and
   preview.cpp (immediate mode: no buffer, no stride; its loaders must match
   the attributes it sends per vertex). The adapter selects layout kinds 0,
   1 and `wide?2:1` only. A new site fails here until the property covers it.
2. Builds and runs Source/platforms/3ds/tests/gx_vertex_layout_property_test.cpp
   (clang++, ASan/UBSan, -Wall -Werror): every draw path of the adapter and
   every combination of its layout flags, decoded from the PICA registers it
   sent, plus the native renderer's table: stride equals the sum of the
   attribute sizes and the packed size, every loader is in the buffer once,
   no two loaders feed one input, every loader sits on its record field.

usage: test_vertex_layouts.py   (exit 1 on a counterexample)
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / 'Source/platforms/3ds'
DEVKITPRO = Path(os.environ.get('DEVKITPRO') or next(
    (p for p in (Path.home() / 'devkitpro', Path('/opt/devkitpro')) if p.is_dir()), '/opt/devkitpro'))
SITE = re.compile(r'\b(AttrInfo_AddLoader|AttrInfo_Init|BufInfo_Add|BufInfo_Init|C3D_GetAttrInfo|C3D_GetBufInfo|C3D_SetAttrInfo|'
                  r'C3D_SetBufInfo|GPUREG_ATTRIBBUFFER\w*|GPUREG_VSH_NUM_ATTR|GPUREG_VSH_ATTRIBUTES_PERMUTATION\w*)\b')
KNOWN = {'gx_geometry_pica.cpp', 'native/renderer.cpp', 'preview.cpp'}


def closed_space(problems):
    sites = {}
    for path in sorted((ROOT / 'Source').rglob('*')):
        if path.suffix not in ('.cpp', '.hpp', '.c', '.h') or 'tests' in path.parts or not path.is_file():
            continue
        text = path.read_text(errors='replace')
        lines = [n for n, line in enumerate(text.splitlines(), 1) if SITE.search(line.split('//', 1)[0])]
        if lines:
            try:
                sites[path.relative_to(NATIVE).as_posix()] = (text, lines)
            except ValueError:
                sites[path.relative_to(ROOT).as_posix()] = (text, lines)
    for name in sorted(set(sites) - KNOWN):
        problems.append('%s:%d: builds a vertex layout the property does not cover' % (name, sites[name][1][0]))
    adapter = sites.get('gx_geometry_pica.cpp', ('', []))[0]
    kinds = re.findall(r'setVertexLayout\(([^)]*)\)', adapter)
    if sorted(set(k for k in kinds if k != 'unsigned kind')) != ['0', '1', 'wide?2:1']:
        problems.append('gx_geometry_pica.cpp: layout kinds %s (the test drives 0, 1 and wide?2:1)' % kinds)
    loaders = adapter.count('AttrInfo_AddLoader(')
    body = adapter.split('void buildLayouts(){', 1)[-1].split('layoutsBuilt=true;', 1)[0]
    if loaders != body.count('AttrInfo_AddLoader('):
        problems.append('gx_geometry_pica.cpp: an attribute loader outside buildLayouts')
    renderer = sites.get('native/renderer.cpp', ('', []))[0]
    if re.findall(r'AttrInfo_AddLoader\(attr,\s*\d', renderer) or 'for(const auto& l:vertexLoaders)AttrInfo_AddLoader' not in renderer:
        problems.append('native/renderer.cpp: loaders not built from contracts.hpp vertexLoaders')
    if 'BufInfo_Add(buffers,v,sizeof(Vertex),int(vertexLoaders.size()),0x76543210)' not in renderer:
        problems.append('native/renderer.cpp: the buffer is not sizeof(Vertex) over vertexLoaders.size() loaders')
    preview = sites.get('preview.cpp', ('', []))[0]
    if 'BufInfo_' in preview or 'C3D_GetBufInfo' in preview:
        problems.append('preview.cpp: a vertex buffer (the property expects immediate mode)')
    sent = re.search(r'auto vertex = \[\]\([^)]*\) \{(.*?)\};', preview, re.S)
    if not sent or sent.group(1).count('C3D_ImmSendAttrib') != preview.count('AttrInfo_AddLoader('):
        problems.append('preview.cpp: immediate attributes per vertex differ from its loaders')
    return len(sites)


def main():
    problems = []
    files = closed_space(problems)
    with tempfile.TemporaryDirectory(prefix='vertex-layouts-') as folder:
        exe = Path(folder) / 'gx-vertex-layout-property-test'
        subprocess.run(['clang++', '-std=c++20', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1',
                        '-I' + str(ROOT / 'Source/extern/aurora/include'), '-I' + str(DEVKITPRO / 'libctru/include'),
                        '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                        str(NATIVE / 'gx_geometry_pica.cpp'), str(NATIVE / 'runtime/gx_gpu_geometry.cpp'),
                        str(NATIVE / 'tests/gx_vertex_layout_property_test.cpp'), '-o', str(exe)],
                       check=True, timeout=600)
        result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300,
                                env={**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1',
                                     'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'})
    print(result.stdout + result.stderr, end='')
    for problem in problems:
        print('COUNTEREXAMPLE', problem)
    summary = re.search(r'vertex layouts: .*', result.stdout)
    print('%s; layout sites %d (all covered: %s)' % (summary.group(0) if summary else 'vertex layouts: no summary', files,
                                                    'yes' if not problems else 'no'))
    return 1 if result.returncode or problems or not summary else 0


if __name__ == '__main__':
    sys.exit(main())
