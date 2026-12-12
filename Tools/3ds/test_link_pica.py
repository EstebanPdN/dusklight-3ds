#!/usr/bin/env python3
"""Native Link PICA (Source/platforms/3ds/runtime/link_pica.hpp) on the host.

Builds Source/platforms/3ds/tests/link_pica_test.cpp with the real planners
(ASan/UBSan) and runs it. Today's lean replay of a multi-texture record
(planVertexTransform's clip projection, replayTexgenMask, planRasterColor,
planVertexFog, prepareRigidMultiReuse and buildRigidMultiVertex, the
primary-red fog row, the palette and finishCompactRigidUniforms) is emitted as
Citro3D 1.7.1 / libctru 2.7 emit it under a block capture (state prefix with
the combiner stages and buffer colour, float24 constants, float32 rows in
runs, int and bool uniforms, the indexed draw). Checked:
- the capture self-check: the palette, model and fog rows made the native way
  are the rows today's planner sent, bit for bit;
- skinned shapes (merged skin lists, three cases in ten): the skin palette
  placed the native way (placeSkinPalette: 1-17 entries, from row 35 or 51,
  with or without a merged header, the origin folded) is today's, every
  matrix-only replay is a hit word for word today's words, changed skin
  palette words (header, list, entries, matrix words) hit only word for word
  today's, every check of the skin branch gives its miss, and a wrong skin row
  (today's words for a bank whose palette differs in one word) is caught by
  the verify compare;
- a prepared draw replayed on another bank (rows made again, TEV colours
  patched, indexed draw appended) is word for word today's words whenever the
  real checks (linkpica::check) pass: matrix-only changes (always a hit), new TEV colours
  (always a hit) and single-word changes anywhere today's rows read outside
  the record key; a hit where today's planner refuses fails the test;
- equal colour inputs (the model-row cache key) give equal model rows;
- every check of linkpica::check on its own gives its miss, and every input
  of the model and fog row cache keys is part of the key;
- the store, the rest rule (three misses in a row, structural refusals),
  the report line lengths (widest counts), the switch file, the indexed draw
  words, the TEV colour places and the texgen inputs.

Mutation controls: copies of link_pica.cpp with one rule broken must make the
test fail (an assertion, not a sanitizer report). link_pica.cpp is also
compiled for the ARM11 (-fstack-usage). A host benchmark (-O2) times today's
lean plan with the emission model against a native draw [host].

Host floats and a model of Citro3D's emission: the console compares its own
words with link-pica.txt set to v (verify). The checks run here are the real
ones; the live facts they ask for (gx_command_draw.cpp DrawLive: the record
lookup, the material epoch, the images by token, the target, the switches)
and the capture plumbing are answered by the test (see
Build/pica/NATIVE-LINK-M1.md section 9).
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT/'Source/platforms/3ds'
OUT = ROOT/'Diagnostics/alpha27/link-pica'
MUTATIONS = {
    # Today's planner clears the ambient row's w (the depth clamp switch).
    'ambient-w': ('    u[10][3]=0;\n    out.ambient=u[10];', '    out.ambient=u[10];'),
    # nativeReplay's fog factor in the primary red (u[12].z = 2).
    'primary-red': ('    if(fog.enabled&&primaryRed)o[1][2]=2;', '    (void)primaryRed;'),
    # Row 13 keeps the unit roles of units 0 and 1 in z and w.
    'row-13': ('const unsigned components=k==2?2:3;', 'const unsigned components=3;'),
    # A regular texgen reads two rows of its texture matrix.
    'texgen-rows': ('if(m!=60&&!add(4*m,8))return false;', 'if(m!=60&&!add(4*m,4))return false;'),
    # The light words are part of the model-row cache key.
    'light-inputs': ('if(std::memcmp(r.xf.data()+at,kept.lights[i].data(),sizeof(kept.lights[i])))return false;', '(void)kept.lights[i];'),
    # The material row 93 is written into every copy.
    'material-row': ('return {std::min<unsigned>(plan.uniformCount(),94),93u,94u};', 'return {std::min<unsigned>(plan.uniformCount(),94),94u,94u};'),
    # A colour register written through a byte mask cannot be patched.
    'konst-mask': ('if(mask!=0xf||out.at[n]>=0||at>0x7fff)return false;', 'if(mask==0x10||out.at[n]>=0||at>0x7fff)return false;'),
    # Every planned stage's colour is patched, not only the first.
    'konst-stages': ('for(unsigned i=0;i<stageCount;++i)words[places.at[i]]=values[i];',
                     'for(unsigned i=0;i<stageCount&&i<1;++i)words[places.at[i]]=values[i];'),
    # The third miss in a row rests the shape.
    'rest-count': ('if(p&&++p->missStreak>=restMisses)', 'if(p&&++p->missStreak>restMisses)'),
    # Every word of a sampled map's texture registers is compared (the 32-bit key collides).
    'texture-words': ('            if(r.bp[textureRegisters[k]+offset]!=kept.words[unit][k])return false;',
                      '            if(k!=0&&k!=5&&r.bp[textureRegisters[k]+offset]!=kept.words[unit][k])return false;'),
    # No TLUT is taken while the loads overflowed.
    'tlut-overflow': ('    if(r.tlutOverflow||!r.bpValid', '    if(!r.bpValid'),
    # The first matching load decides, not the last.
    'tlut-first': ('&&load.entries>=colors){taken=load.token;break;}', '&&load.entries>=colors)taken=load.token;'),
    # Each run's indexed draw starts two bytes an index further.
    'run-address': ('writeKick(out+n*pica_indexed::count,runAddress(address,runs->ranges[n].first),runs->ranges[n].count);',
                    'writeKick(out+n*pica_indexed::count,address,runs->ranges[n].count);'),
    # Nothing but indexed draws after the first one.
    'split-tail': ('        if(words.size()-at<pica_indexed::count||!pica_indexed::matches(words.data()+at))return -1;',
                   '        if(words.size()-at<pica_indexed::count)break;'),
    # A cull on one side only is a difference.
    'verify-cull': ('    if(nativeCulled||todayCulled)return nativeCulled&&todayCulled?Verdict::equal:Verdict::different;',
                    '    if(nativeCulled||todayCulled)return Verdict::equal;'),
    # The sampling decision follows the draw's registers (indirect stages).
    'mip-draw': ('    const bool worldDraw=gx::worldMipDraw(r,true);\n    for(unsigned unit=0;unit<originalTextures',
                 '    const bool worldDraw=true;(void)r.xf;\n    for(unsigned unit=0;unit<originalTextures'),
    # Verify passes only with a nonempty equal compare.
    'verify-coverage': ('    if(!s.equalDrawn)return "NO COVERAGE";', '    if(!s.equal)return "NO COVERAGE";'),
    # Compares that could not be made lower the verdict.
    'verify-partial': ('return verifyCoverage(s)<0.9?"PARTIAL":"PASS";', 'return "PASS";'),
    # A slot of the same list is taken back only after two pictures unused.
    'orphan-age': ('picture-p.lastPicture>=2&&', 'picture-p.lastPicture>=1&&'),
    # A refusal never evicts another shape's prepared draw.
    'refusal-evict': ('        if(!evict)return nullptr;\n', '        (void)evict;\n'),
    # The checks of a native draw (linkpica::check) and the row cache keys.
    'check-mip-bias': ('    if(live.mipBias()!=p.mipBias)return Miss::switches;\n', ''),
    'check-mip-uses': ('    if(mipUses(r,p.material,p.originalTextures)!=p.mipUses)return Miss::textures;\n', ''),
    'check-target': ('    if(std::memcmp(&p.extent,&live.extent(),sizeof(p.extent)))return Miss::target;\n', ''),
    'check-matrix-valid': ('    if((std::uint32_t(r.matrixIndexValid[0])|(std::uint32_t(r.matrixIndexValid[1])<<1))!=p.matrixIndexValid)return Miss::selectors;\n', ''),
    'check-registration': ('    if(live.registrationSerial()!=p.registration&&!live.texturesHold(p))return Miss::textures;\n', ''),
    'check-palette-load': ('        if(p.paletteTokens[unit]&&selectedTlut(r,p.textureWords.map[unit],p.paletteColors[unit])!=p.paletteTokens[unit])return Miss::textures;\n',
                           '        (void)unit;\n'),
    'check-batches': ('        if(rec.batchCount!=1)return Miss::record;\n', ''),
    'check-partial': ('        if(rec.partial&&!live.recordStore())return Miss::record;\n', ''),
    'check-record-inputs': ('        if(!rec.sameInputs)return Miss::record;\n', ''),
    'check-fog-ramp': ('    if(p.textureUnits>p.originalTextures&&(!fog->enabled||fog->function!=p.fogRampFunction))return Miss::textures;\n', ''),
    'check-konst': ('    if(!(liveColors(r)==p.colors)&&!live.planKonst(p,*fog))return Miss::konst;\n', ''),
    'check-variant': ('    if(live.variant(plan,p.programLights)!=p.programVariant)return Miss::program;\n', ''),
    'fog-key-width': ('    return (std::uint32_t(logicalWidth)<<5)|', '    return (std::uint32_t(logicalWidth&0)<<5)|'),
    'model-key-lit-alpha': ('    if(kept.litAlpha!=litAlpha)return false;\n', '    (void)litAlpha;\n'),
    'model-key-projection': ('    if(std::memcmp(kept.projection.data(),projection.data(),sizeof(projection)))return false;\n', '    (void)projection;\n'),
    # Skinned shapes (placeSkinPalette): the origin folded into every skin entry.
    'skin-origin': ('            for(unsigned k=0;k<p.skinEntries;++k)for(unsigned row=0;row<3;++row)fold(skin::row(k,p.skinPaletteBase)+row);\n', ''),
    # The list's merged header decides the palette row (35 or 51).
    'skin-header': ('    if(!gx::placeReusedSkinPalette(r,generation,p,header))return refuse(1);',
                    '    (void)header;if(!gx::placeReusedSkinPalette(r,generation,p,nullptr))return refuse(1);'),
    # The bank's entry count must be the captured one.
    'skin-entries': ('    if(p.skinEntries!=entries)return refuse(2);\n', '    (void)entries;\n'),
    # The first matrix is placed (and proven valid) before the skin palette.
    'skin-first-matrix': ('if(position>27||position%3||!gx::addRigidMatrix(r,position,p))return refuse(0);',
                          'if(position>27||position%3)return refuse(0);'),
    # A skinned shape takes the skin palette, not a slot palette.
    'check-skin-branch': ('    if(p.skinEntries){\n', '    if(false&&p.skinEntries){\n'),
    # A refused skin palette is named as such.
    'skin-miss-kind': ('            return why==1||why==2?Miss::skin:Miss::palette;', '            return Miss::palette;'),
    # A texgen miss names the input that moved (texture matrix, post matrix, texgen words).
    'texgen-change-kind': ('            if(r.xf[first+k]!=kept[at+k])return first<0x500?changedMatrix:first<0x1000?changedPost:changedWords;',
                           '            if(r.xf[first+k]!=kept[at+k])return changedWords;'),
    # A word left over after the last command is refused.
    'konst-orphan': ('        if(words.size()-i<2)return false; // a word left over after the last command',
                     '        if(words.size()-i<2)break;'),
}


def main():
    global OUT
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, default=OUT)
    OUT = parser.parse_args().output.resolve()
    OUT.mkdir(parents=True, exist_ok=True)
    link = NATIVE/'runtime/link_pica.cpp'
    others = [NATIVE/'runtime'/name for name in ('pica_blocks.cpp', 'gx_vertex_decode.cpp', 'gx_rigid_decode.cpp', 'gx_vertex_transform.cpp',
                                                  'gx_pica_math.cpp', 'gx_raster_color.cpp', 'gx_pica_material.cpp')]
    test = NATIVE/'tests/link_pica_test.cpp'
    inputs = [test, link, *others, NATIVE/'runtime/link_pica.hpp', NATIVE/'runtime/pica_blocks.hpp', NATIVE/'runtime/gx_rigid_vertex.hpp',
              NATIVE/'runtime/pica_indexed_packet.hpp', NATIVE/'runtime/gx_skin_palette.hpp', NATIVE/'runtime/skin_palette.hpp',
              NATIVE/'runtime/gx_bank_delta.hpp',
              Path(__file__).resolve()]
    common = ['-std=c++20', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-I'+str(ROOT/'Source/extern/aurora/include'),
              '-I'+str(NATIVE/'runtime'), '-Wall', '-Wextra', '-Werror', '-Wno-switch']
    host = ['clang++', *common, '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    arm = [str(Path(os.environ.get('DEVKITARM', Path.home()/'devkitpro/devkitARM'))/'bin/arm-none-eabi-g++'), *common, '-O2',
           '-march=armv6k', '-mtune=mpcore', '-mfloat-abi=hard', '-mfpu=vfp', '-mtp=soft', '-fno-short-enums', '-D__3DS__',
           '-fstack-usage', '-c', str(link), '-o', str(OUT/'link-pica-arm.o')]
    env = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
    hashes = {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest() for p in inputs}
    report = {'status': 'running', 'input_sha256': hashes,
              'origin': 'host Clang ASan/UBSan with the real planners and a model of Citro3D 1.7.1 / libctru 2.7 emission; ARM compile only',
              'limits': ['no PICA, no Citro3D, no console: the emission is a model of C3D_UpdateUniforms, GPUCMD_Add and the TEV stage writes',
                         'host floats; the console compares its own words in verify mode (link-pica.txt v)',
                         'the checks are the real linkpica::check; the live facts it asks for (DrawLive in gx_command_draw.cpp) and the capture plumbing are answered by the test',
                         'cache maintenance, the GPU guard and command buffer room are console facts this test cannot see']}
    path = OUT/'results.json'
    log = OUT/'build.log'
    try:
        with log.open('w') as out:
            subprocess.run([*host, str(test), str(link), *map(str, others), '-o', str(OUT/'test')], stdout=out,
                           stderr=subprocess.STDOUT, check=True, timeout=600)
            subprocess.run(arm, stdout=out, stderr=subprocess.STDOUT, check=True, timeout=600)
        with log.open('a') as out:
            subprocess.run(['clang++', *common, '-O2', str(test), str(link), *map(str, others), '-o', str(OUT/'bench')],
                           stdout=out, stderr=subprocess.STDOUT, check=True, timeout=600)
        bench = subprocess.run([str(OUT/'bench'), 'bench'], capture_output=True, text=True, timeout=900)
        bench.check_returncode()
        report['benchmark'] = [line for line in (bench.stdout+bench.stderr).splitlines() if line.startswith('BENCH')]
        print('\n'.join(report['benchmark']))
        done = subprocess.run([str(OUT/'test')], capture_output=True, text=True, timeout=900, env=env)
        print(done.stdout+done.stderr, end='')
        done.check_returncode()
        report['test'] = (done.stdout+done.stderr).strip()
        mutants = {}
        source = link.read_text()
        for name, (old, new) in MUTATIONS.items():
            assert source.count(old) == 1, f'mutation {name}: the rule is not in link_pica.cpp any more'
            mutant = OUT/f'mutant-{name}.cpp'
            mutant.write_text(source.replace(old, new))
            binary = OUT/f'mutant-{name}'
            with log.open('a') as out:
                subprocess.run([*host, '-I'+str(NATIVE/'runtime'), str(test), str(mutant), *map(str, others), '-o', str(binary)],
                               stdout=out, stderr=subprocess.STDOUT, check=True, timeout=600)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=900, env=env)
            text = result.stdout+result.stderr
            caught = result.returncode != 0 and 'Assertion failed' in text and 'AddressSanitizer' not in text and 'runtime error:' not in text
            mutants[name] = 'caught' if caught else 'NOT CAUGHT'
            print(f'mutation {name}: {mutants[name]}')
            assert caught, text[-3000:]
        report['mutations'] = mutants
        report['arm_stack_usage'] = (OUT/'link-pica-arm.su').read_text() if (OUT/'link-pica-arm.su').exists() else ''
        assert hashes == {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest() for p in inputs}, 'inputs changed during the run'
        report.update(status='pass', inputs_unchanged=True)
    except (OSError, subprocess.SubprocessError, AssertionError) as error:
        report.update(status='fail', error=str(error)[-4000:])
        if log.exists():
            print(log.read_text()[-6000:])
    finally:
        path.write_text(json.dumps(report, indent=2)+'\n')
    print('test_link_pica:', report['status'])
    return int(report['status'] != 'pass')


if __name__ == '__main__':
    raise SystemExit(main())
