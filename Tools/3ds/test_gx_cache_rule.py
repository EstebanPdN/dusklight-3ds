#!/usr/bin/env python3
"""P16: the cache rule (every buffer the GPU reads is flushed first).

1. Builds and runs Source/platforms/3ds/tests/gx_cache_rule_property_test.cpp
   (clang++, ASan/UBSan, -Wall -Werror): generated operation streams through
   the real list builder (gx_geometry_pica.cpp) under a write-back cache
   model; every byte every draw reads must be in RAM, unchanged, when the GPU
   runs its list. Known counterexample K-CACHE-1 is counted, not failed.
2. Checks recorded GSP job rings (gpu-jobs.bin of application dumps, 14
   words per job, runtime/ctru_gxqueue.c): every command-list job
   (ProcessCommandList, type 1) carries the flush flag (word 7, libctru
   GX_ProcessCommandList), which the wrap in runtime/gpu_sync_ctru.cpp adds
   to every list. A ring records which lists went out, not which CPU bytes
   were flushed, so the vertex/index half of the rule is checked on the
   generated streams only.

3. P33 (a): every path to GX_ProcessCommandList. The SDK closure is read
   from the archives the game links (objdump) and the SDK's inline
   functions; every call of it in Source/ must sit in a listed function that
   checks the render owner first (closed space, negative controls). The
   model's three threads (game, worker, front) lend the GPU mid-frame; a
   non-owner split (--foreign-splits) must fail. I-MEM-2 source checks: the
   wrap is linked and adds the flush flag, the frame end flushes the whole
   linear heap by default.
4. I-MEM-9: casters replayed after arena reclaims read the recorded bytes;
   --no-retain (transient pointers kept) must fail.
5. P33 (b), the invalidate half: a table of every invalidate and every use
   of GPU-written LCD memory in the tree (closed space), each site's steps
   found in order in its function, run through an adversarial write-back
   cache model (gx_readback_cache_property_test.cpp); protocols one step
   short must fail. K-CACHE-2 (dirty lines in a destination before the GPU
   writes it) is reported as known.
Needs devkitARM (libctru headers, objdump). Exit 1 on any counterexample.

usage: test_gx_cache_rule.py [--sequences N] [RING_OR_DIRECTORY ...]
"""
import argparse
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / 'Source/platforms/3ds'
DEVKITPRO = Path(os.environ.get('DEVKITPRO') or next(
    (p for p in (Path.home() / 'devkitpro', Path('/opt/devkitpro')) if p.is_dir()), '/opt/devkitpro'))
JOB = struct.Struct('<14I')


def build_and_run(work, sequences):
    exe = work / 'gx-cache-rule-property-test'
    subprocess.run(['clang++', '-std=c++20', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1',
                    '-I' + str(ROOT / 'Source/extern/aurora/include'), '-I' + str(DEVKITPRO / 'libctru/include'),
                    '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                    str(NATIVE / 'gx_geometry_pica.cpp'), str(NATIVE / 'runtime/gx_gpu_geometry.cpp'),
                    str(NATIVE / 'tests/gx_cache_rule_property_test.cpp'), '-o', str(exe)],
                   check=True, timeout=600)
    env = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
    result = subprocess.run([str(exe), str(sequences)], capture_output=True, text=True, timeout=900, env=env)
    print(result.stdout + result.stderr, end='')
    return result.returncode, result.stdout


def rings(paths):
    found = []
    for path in paths:
        path = Path(path)
        if path.is_dir():
            found.extend(sorted(path.rglob('gpu-jobs.bin')))
        elif path.is_file():
            found.append(path)
    return found


def check_ring(path):
    """(list jobs, list jobs without the flush flag, examples)."""
    data = path.read_bytes()
    lists = missing = 0
    examples = []
    for n in range(len(data) // JOB.size):
        words = JOB.unpack_from(data, n * JOB.size)
        if words[0] == 0:
            continue                       # an unused slot of the ring
        if words[0] & 0xff != 1:
            continue                       # fill, transfer, copy, DMA
        lists += 1
        if words[7] & 1 != 1:
            missing += 1
            if len(examples) < 3:
                examples.append('job %d: list %#010x, %d bytes, flush word %#x' % (n, words[1], words[2], words[7]))
    return lists, missing, examples


# ---------------------------------------------------------------- P33 (a), I-MEM-2
# Every path to GX_ProcessCommandList. The closure is read from the SDK
# archives the game links (objdump relocations), plus the SDK's inline
# functions; every tree call of a closure function must sit in a function
# whose body checks the render owner before the call (closed space: a new
# call site fails until it is listed here with its guard).
OWNER = r'platformGpuOwner\(\)!=OSGetCurrentThread\(\)'
RESERVE = r'platformReserveGpuEntries\([^;]*\)!=GpuCompletion::complete\)return'  # compared without whitespace
SPLIT_SITES = [
    # file, function, callee, guard (regex before the call in the same function)
    ('gx_pica.cpp', 'copyCaptureBack', 'C3D_SyncTextureCopy', RESERVE),
    ('gx_pica.cpp', 'gpuCaptureCopy', 'C3D_SyncTextureCopy', RESERVE),
    ('gx_pica.cpp', 'compositeSceneScale', 'C3D_SyncTextureCopy', RESERVE),
    ('gx_pica.cpp', 'runBloom', 'C3D_SyncTextureCopy', RESERVE),
    ('runtime/game_startup.cpp', 'runOriginalGame', 'C3D_SyncTextureCopy', RESERVE),
    ('runtime/gpu_sync_ctru.cpp', 'submitGpu', 'C3D_FrameSplit', OWNER),
    ('runtime/gpu_sync_ctru.cpp', 'endGpuFrame', 'C3D_FrameEnd', OWNER),
    ('runtime/gpu_sync_ctru.cpp', 'completeGpu', 'C3D_FrameSplit', OWNER),
    ('runtime/gx_framebuffer_ctru.cpp', 'platformClearFramebuffer', 'C3D_FrameSplit', RESERVE),
    ('runtime/gx_framebuffer_ctru.cpp', 'transferColor', 'C3D_SyncDisplayTransfer', RESERVE),
    ('runtime/gx_framebuffer_ctru.cpp', 'platformReadFramebufferDepthImage', 'C3D_SyncTextureCopy', RESERVE),
    ('runtime/gx_framebuffer_ctru.cpp', 'platformCaptureRetainedDepthB', 'C3D_SyncTextureCopy', OWNER),
    # The native renderer splits and ends only a frame it began itself
    # (C3D_FrameBegin fails while another frame is open), on its own thread.
    ('native/renderer.cpp', 'Renderer::begin', 'C3D_FrameEnd', r'if\(!owner\(\)\)returnfalse;'),
    ('native/renderer.cpp', 'Renderer::clear', 'C3D_FrameSplit', r'if\(!owner\(\)\)returnfalse;[^}]*if\(!open'),
    ('native/renderer.cpp', 'Renderer::end', 'C3D_FrameEnd', r'if\(!owner\(\)\)returnfalse;[^}]*if\(!open\)'),
]
# The owner checks the guards rely on, at the top of their functions.
GUARD_BODIES = [
    ('runtime/gpu_sync_ctru.cpp', 'platformReserveGpuEntries', OWNER + r'\)returnnoteFailure\(GpuCompletion::wrongThread\)'),
    ('runtime/gpu_sync_ctru.cpp', 'completeGpu', OWNER + r'\)returnnoteFailure\(GpuCompletion::wrongThread\)'),
    ('native/renderer.cpp', 'Renderer::begin', r'if\(!C3D_FrameBegin\(C3D_FRAME_NONBLOCK\)\)returnfail\(Error::busy\)'),
]
WRAP = (r'extern "C" Result __wrap_GX_ProcessCommandList\(u32\* list,u32 bytes,u8 flags\) \{\s*'
        r'if\(renderOwner\.load\(std::memory_order_acquire\)==OSGetCurrentThread\(\)&&!dusk::native::flushGxGeometryForList\(\)\)')
NOT_FUNCTIONS = ('namespace', 'struct', 'class', 'extern', 'enum', 'union', 'if', 'for', 'while', 'switch', 'template', 'return', 'else')


def strip_comments(text):
    """Comments blanked with spaces (offsets and lines kept)."""
    def blank(m):
        return re.sub(r'[^\n]', ' ', m.group(0))
    return re.sub(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"', lambda m: m.group(0) if m.group(0).startswith('"') else blank(m),
                  text, flags=re.S)


FUNCTION = re.compile(r'^(?:\[\[[^\]]*\]\]\s*)?(?!(?:%s)\b)[A-Za-z_][^;{}()=]*?\b([\w:~]+)\s*\([^;{}]*?\)\s*(?:const\s*)?(?:noexcept\s*)?\{'
                      % '|'.join(NOT_FUNCTIONS + ('using', 'typedef', 'static_assert')), re.M)


def functions(text):
    """(start offset, name) of every column-0 function definition (its signature may span lines)."""
    return [(m.start(), m.group(1)) for m in FUNCTION.finditer(text)]


def enclosing(text, at):
    best = (0, '<file scope>')
    for start, name in functions(text):
        if start <= at:
            best = (start, name)
    return best


def function_body(text, name):
    for start, found in functions(text):
        if found == name:
            following = [s for s, _ in functions(text) if s > start]
            return text[start:following[0] if following else len(text)]
    return None


def sdk_closure():
    """SDK functions that reach GX_ProcessCommandList (archives + header inlines)."""
    objdump = DEVKITPRO / 'devkitARM/bin/arm-none-eabi-objdump'
    callers = {}
    for archive in ('libctru/lib/libcitro3d.a', 'libctru/lib/libctru.a'):
        listing = subprocess.run([str(objdump), '-dr', str(DEVKITPRO / archive)], capture_output=True, text=True, check=True).stdout
        function = None
        for line in listing.splitlines():
            head = re.match(r'^[0-9a-f]+ <([^>]+)>:$', line)
            if head:
                function = head.group(1)
                continue
            call = re.search(r'R_ARM_(?:CALL|JUMP24|THM_CALL)\s+(\S+)', line)
            if call and function:
                callers.setdefault(call.group(1), set()).add(function)
    closure, frontier = set(), ['GX_ProcessCommandList']
    while frontier:
        target = frontier.pop()
        for caller in callers.get(target, ()):
            if caller not in closure and not caller.startswith('GX_ProcessCommandList'):
                closure.add(caller)
                frontier.append(caller)
    # Static inline SDK functions that call a closure member.
    changed = True
    headers = [p.read_text(errors='replace') for p in (DEVKITPRO / 'libctru/include/c3d').glob('*.h')]
    while changed:
        changed = False
        for header in headers:
            for m in re.finditer(r'static inline [^{;]*?\b(\w+)\s*\([^)]*\)\s*\{(.*?)\n\}', header, flags=re.S):
                if m.group(1) not in closure and any(re.search(r'\b%s\s*\(' % re.escape(c), m.group(2)) for c in closure):
                    closure.add(m.group(1))
                    changed = True
    # Internal helpers (C3Di_*) are not callable from the tree.
    return sorted(c for c in closure if not c.startswith('C3Di_')), sorted(callers.get('GX_ProcessCommandList', ()))


def tree_sources():
    for path in sorted((ROOT / 'Source').rglob('*')):
        if path.suffix in ('.c', '.cpp', '.h', '.hpp', '.inc') and '/tests/' not in str(path) and path.is_file():
            yield path


def check_split_sites(closure, texts):
    """Problems of the owner-guard check over {path: text}."""
    problems, matched = [], set()
    pattern = re.compile(r'\b(%s)\s*\(' % '|'.join(map(re.escape, closure)))
    for path, raw in texts.items():
        text = strip_comments(raw)
        relative = str(path.relative_to(NATIVE)) if path.is_relative_to(NATIVE) else str(path.relative_to(ROOT))
        for m in pattern.finditer(text):
            start, function = enclosing(text, m.start())
            rows = [row for row in SPLIT_SITES if row[0] == relative and row[1] == function and row[2] == m.group(1)]
            line = text.count('\n', 0, m.start()) + 1
            if not rows:
                problems.append('%s:%d: %s in %s reaches GX_ProcessCommandList and is not a listed owner-guarded site'
                                % (relative, line, m.group(1), function))
                continue
            matched.add(rows[0][:3])
            if not re.search(rows[0][3], re.sub(r'\s+', '', text[start:m.start()])):
                problems.append('%s:%d: %s in %s has no owner guard before it (%s)' % (relative, line, m.group(1), function, rows[0][3]))
    for row in SPLIT_SITES:
        if row[:3] not in matched:
            problems.append('listed site %s %s %s not found (update SPLIT_SITES)' % row[:3])
    return problems


def owner_paths():
    """(summary line, problems, negative controls caught, total)."""
    closure, direct = sdk_closure()
    problems = []
    expected_direct = {'C3D_FrameEnd', 'C3D_FrameSplit', 'C3D_SyncDisplayTransfer', 'C3D_SyncMemoryFill', 'C3D_SyncTextureCopy'}
    if set(direct) != expected_direct:
        problems.append('SDK callers of GX_ProcessCommandList changed: %s' % sorted(direct))
    texts = {path: path.read_text(errors='replace') for path in tree_sources()}
    problems += check_split_sites(closure, texts)
    for file, function, guard in GUARD_BODIES:
        body = function_body(strip_comments((NATIVE / file).read_text()), function)
        if body is None or not re.search(guard, re.sub(r'\s+', '', body)):
            problems.append('%s %s lost its owner check (%s)' % (file, function, guard))
    gpu_sync = (NATIVE / 'runtime/gpu_sync_ctru.cpp').read_text()
    if not re.search(WRAP, gpu_sync) or '__real_GX_ProcessCommandList(list,bytes,flags|GX_CMDLIST_FLUSH)' not in gpu_sync:
        problems.append('the GX_ProcessCommandList wrap changed (owner flush or flush flag)')
    # I-MEM-2: the wrap is linked, the frame end flushes the whole heap by default.
    cmake = (NATIVE / 'CMakeLists.txt').read_text()
    startup = (NATIVE / 'runtime/game_startup.cpp').read_text()
    main_text = (NATIVE / 'main.cpp').read_text()
    if '"-Wl,--wrap=GX_ProcessCommandList"' not in cmake:
        problems.append('I-MEM-2: CMakeLists.txt no longer wraps GX_ProcessCommandList')
    if not re.search(r'option\(DUSK_PICA_GAME_DRAW "[^"]*" OFF\)', cmake):
        problems.append('I-MEM-2: DUSK_PICA_GAME_DRAW (frame end without the whole-heap flush) is no longer off by default')
    if 'const bool flushAllLinear=!options.present("flush-ranges-only.txt");' not in startup or \
            'const u8 endFlags=(flushAllLinear&&!features::on(features::More::rangeFlush))?0:GX_CMDLIST_FLUSH;' not in startup:
        problems.append('I-MEM-2: the game frame end no longer flushes the whole linear heap by default')
    if len(re.findall(r'platformEndGpuFrame\(0\)', main_text)) != 3:
        problems.append('I-MEM-2: main.cpp frame ends changed (expected 3 whole-heap platformEndGpuFrame(0))')
    # Negative controls: the check must catch an unguarded or unlisted site.
    controls = []
    framebuffer = NATIVE / 'runtime/gx_framebuffer_ctru.cpp'
    original = texts[framebuffer]
    unguarded = original.replace('    if(platformReserveGpuEntries(2,500000000)!=GpuCompletion::complete)return false;\n'
                                 '    C3D_SyncDisplayTransfer(', '    C3D_SyncDisplayTransfer(', 1)
    controls.append(unguarded != original and any('no owner guard' in p for p in check_split_sites(closure, {framebuffer: unguarded})))
    planted = original + '\nvoid strayCopy(u32* a,u32* b){C3D_SyncTextureCopy(a,0,b,0,64,8);}\n'
    controls.append(any('not a listed' in p for p in check_split_sites(closure, {framebuffer: planted})))
    inline = original + '\nvoid strayUpload(C3D_Tex* t,const void* d){\n    C3D_TexUpload(t,d);\n}\n'
    controls.append(any('C3D_TexUpload' in p for p in check_split_sites(closure, {framebuffer: inline})))
    commented = original + '\n// C3D_FrameSplit(0) in a comment is not a call\n'
    controls.append(not [p for p in check_split_sites(closure, {framebuffer: commented}) if 'not found' not in p])
    summary = ('owner paths (P33 a): SDK closure %d functions (%s), %d tree call sites, all behind an owner check: %s; '
               'wrap flushes on the owner only; I-MEM-2 wrap linked, frame end whole-heap by default: %s; negative controls %d/%d'
               % (len(closure), ', '.join(closure), len(SPLIT_SITES), 'yes' if not problems else 'NO',
                  'yes' if not any(p.startswith('I-MEM-2') for p in problems) else 'NO', sum(controls), len(controls)))
    return summary, problems, controls


# ---------------------------------------------------------------- P33 (b)
# Every CPU read of memory the GPU wrote, and every invalidate, in order of
# its steps (see gx_readback_cache_property_test.cpp for the letters). Each
# step's text must be found in its function, in this order. `g` with no text
# is the GPU work before the function (the frame's draws, the display
# transfer of an earlier frame); `c` the CPU's own writes before it.
READ_SITES = [
    # name, file, function, [(step, text or None)]
    ('transfer read-back (helper)', 'runtime/gx_framebuffer_ctru.cpp', 'transferColor',
     [('g', 'C3D_SyncDisplayTransfer(static_cast<u32*>(fb.colorBuf),dim,static_cast<u32*>(destination),dim,flags);'),
      ('f', 'if(platformCompleteGpu(500000000)!=GpuCompletion::complete)return false;'),
      ('i', 'GSPGPU_InvalidateDataCache(destination,size)')]),
    ('colour read-back, transfer mode', 'runtime/gx_framebuffer_ctru.cpp', 'platformReadFramebufferColor',
     [('g', 'transferColor(fb,readback,size)'), ('f', None), ('i', None),
      ('r', 'out={static_cast<const std::byte*>(readback),size};')]),
    ('colour read-back, CPU mode', 'runtime/gx_framebuffer_ctru.cpp', 'platformReadFramebufferColor',
     [('g', None), ('f', 'platformCompleteGpu(500000000)!=GpuCompletion::complete'),
      ('i', 'invalidateVram(fb.colorBuf,size);'), ('r', 'detileColor(static_cast<const u32*>(fb.colorBuf),static_cast<u32*>(readback),fb.width,fb.height);')]),
    ('colour read-back, compare mode reference', 'runtime/gx_framebuffer_ctru.cpp', 'platformReadFramebufferColor',
     [('g', 'transferColor(fb,reference,size)'), ('f', None), ('i', None), ('r', 'std::memcmp(reference,readback,size)')]),
    ('colour view', 'runtime/gx_framebuffer_ctru.cpp', 'platformReadFramebufferColorView',
     [('g', None), ('f', 'platformCompleteGpu(500000000)!=GpuCompletion::complete'), ('i', 'invalidateVram(fb.colorBuf,size);'),
      ('r', 'out={static_cast<const std::byte*>(fb.colorBuf),size};')]),
    ('depth read-back, transfer mode', 'runtime/gx_framebuffer_ctru.cpp', 'platformReadFramebufferDepthImage',
     [('g', 'C3D_SyncTextureCopy(static_cast<u32*>(fb.depthBuf),0,static_cast<u32*>(depthReadback),0,size,8);'),
      ('f', 'if(platformCompleteGpu(500000000)!=GpuCompletion::complete||!alphaIntervalCopySafe()||!trackedTarget(handle))return false;'),
      ('i', 'GSPGPU_InvalidateDataCache(depthReadback,size)'), ('r', 'out={static_cast<const std::byte*>(depthReadback),size};')]),
    ('depth read-back, CPU mode', 'runtime/gx_framebuffer_ctru.cpp', 'platformReadFramebufferDepthImage',
     [('g', None), ('f', 'platformCompleteGpu(500000000)!=GpuCompletion::complete'), ('i', 'invalidateVram(fb.depthBuf,size);'),
      ('r', 'std::memcpy(depthReadback,fb.depthBuf,size);')]),
    ('depth view', 'runtime/gx_framebuffer_ctru.cpp', 'platformReadFramebufferDepthView',
     [('g', None), ('f', 'platformCompleteGpu(500000000)!=GpuCompletion::complete'), ('i', 'invalidateVram(fb.depthBuf,size);'),
      ('r', 'out={static_cast<const std::byte*>(fb.depthBuf),size};')]),
    ('retained depth B (developer probe)', 'runtime/gx_framebuffer_ctru.cpp', 'platformCaptureRetainedDepthB',
     [('g', 'C3D_SyncTextureCopy(reinterpret_cast<u32*>(probe.depth.address),0,static_cast<u32*>(retainedDepthB),0,retainedDepthProbeBytes,8);'),
      ('f', 'const auto complete=platformCompleteGpu(500000000);'), ('f', 'if(complete!=GpuCompletion::complete'),
      ('i', 'GSPGPU_InvalidateDataCache(retainedDepthB,retainedDepthProbeBytes);'),
      ('r', 'probe.imageB={static_cast<const std::byte*>(retainedDepthB),retainedDepthProbeBytes};')]),
    ('VRAM invalidate (helper)', 'runtime/gx_framebuffer_ctru.cpp', 'invalidateVram',
     [('i', 'GSPGPU_InvalidateDataCache(const_cast<void*>(pointer),bytes)')]),
    ('shadow atlas dump (SD switch)', 'gx_pica.cpp', 'runCasterPass',
     [('g', None), ('f', 'platformCompleteGpu(500000000)==GpuCompletion::complete'),
      ('i', 'GSPGPU_InvalidateDataCache(dst->data,bytes);'), ('r', 'std::fwrite(dst->data,1,bytes,f)')]),
    ('GPU capture check (diagnostic)', 'runtime/gx_copy_execution.cpp', 'checkGpuCapture',
     [('g', None), ('f', 'platformReadFramebufferColor(framebuffer,pixels)'), ('i', 'gpuCaptureRead(image.handle,result,np.paddedWidth,np.paddedHeight)'),
      ('r', None)]),
    ('GPU capture read (helper)', 'gx_texture_pica.cpp', 'gpuCaptureRead',
     [('i', 'GSPGPU_InvalidateDataCache(pixels,out.size());'), ('r', 'std::memcpy(out.data(),pixels,out.size());')]),
    ('dump screens, top LCD', 'diagnostics.cpp', 'requestDump',
     [('g', None), ('f', None), ('i', 'GSPGPU_InvalidateDataCache(top, topScreen.size());'), ('r', 'std::memcpy(topScreen.data(), top, topScreen.size());')]),
    ('dump screens, bottom LCD (CPU console)', 'diagnostics.cpp', 'requestDump',
     [('c', None), ('r', 'std::memcpy(bottomScreen.data(), gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, nullptr, nullptr), bottomScreen.size());')]),
    ('dump screens fence (caller)', 'main.cpp', 'main',
     [('f', 'if (!platformBeginGpuFrame(0)) fatal("Cannot drain GPU queue for capture");'), ('r', 'requestDump(request, snapshot)')]),
    ('tour BMP, top LCD', 'runtime/dev_console.cpp', 'writeBmp',
     [('g', None), ('f', 'if(platformCompleteGpu(500000000)!=GpuCompletion::complete)return false;'),
      ('i', 'if(screen==GFX_TOP)GSPGPU_InvalidateDataCache(pixels,240*width*bytes);'), ('r', 'std::fwrite(')]),
    ('tour BMP, bottom LCD (CPU console)', 'runtime/dev_console.cpp', 'writeBmp',
     [('c', None), ('k', 'else GSPGPU_FlushDataCache(pixels,240*width*bytes);'), ('r', 'std::fwrite(')]),
    ('application dump, legacy screens', 'runtime/application_dump_ctru.cpp', 'screens',
     [('g', None), ('f', 'if(!completeDumpGpu())return false;'), ('i', 'GSPGPU_InvalidateDataCache(t.framebuf0_vaddr,400*240*3)'),
      ('r', 'reinterpret_cast<const unsigned char*>(t.framebuf0_vaddr);')]),
    ('application dump, legacy supplement files', 'runtime/application_dump_ctru.cpp', 'supplement',
     [('g', None), ('f', None), ('i', None), ('r', '{"lcd-top-left.bin",t.framebuf0_vaddr,400*240*3,"GSP-BGR8-rotated"}')]),
    ('application dump, legacy order (screens before supplement)', 'runtime/application_dump.cpp', 'run',
     [('f', 's.screens(s.context,top,bottom)'), ('r', 's.supplement(s.context,dir,w,supplement)')]),
    ('application dump, legacy bottom (CPU console)', 'runtime/application_dump_ctru.cpp', 'screens',
     [('c', None), ('r', 'bottom={b.framebuf0_vaddr,320*240*2};')]),
    ('application dump, legacy VRAM', 'runtime/application_dump_ctru.cpp', 'writeVram',
     [('g', 'GX_TextureCopy(reinterpret_cast<u32*>(OS_VRAM_VADDR+offset),0,static_cast<u32*>(staging),0,chunkBytes,8)'),
      ('f', 'completed=completeDumpGpu();\n        okay=completed&&'), ('i', 'GSPGPU_InvalidateDataCache(staging,chunkBytes)'),
      ('r', 'std::fwrite(staging,1,chunkBytes,file)')]),
    ('application dump, packed LCD', 'runtime/application_dump_ctru.cpp', 'captureLcd',
     [('g', None), ('f', 'if(!completeDumpGpu())return false;'), ('i', 'GSPGPU_InvalidateDataCache(t.framebuf0_vaddr,400*240*3)')]),
    ('application dump, packed readers', 'runtime/application_dump_ctru.cpp', 'runPacked',
     [('g', None), ('f', 'if(!captureLcd())return finish(Result::screensError);'), ('i', None),
      ('r', 'writeScreenBmp(name,reinterpret_cast<const u8*>(lcd.screencapture[0].framebuf0_vaddr),400,3,scratch,capacity)'),
      ('r', 'p.blob("lcd-top-left",top.framebuf0_vaddr,400*240*3)')]),
    ('application dump, packed VRAM', 'runtime/application_dump_ctru.cpp', 'runPacked',
     [('g', 'GX_TextureCopy(reinterpret_cast<u32*>(OS_VRAM_VADDR+offset),0,static_cast<u32*>(vramStaging),0,chunkBytes,8)'),
      ('f', 'if(!completeDumpGpu()||R_FAILED(GSPGPU_InvalidateDataCache(vramStaging,chunkBytes)))'), ('i', None),
      ('r', 'std::memcpy(p.stage+filled,vramStaging,chunkBytes);')]),
    ('benchmark picture', 'runtime/application_dump_ctru.cpp', 'finishBenchmarkPicture',
     [('g', None), ('f', 'const bool gpuIdle=gpuAlreadyIdle||platformQueryGpu()==GpuCompletion::complete;'), ('f', 'if(gpuIdle){'),
      ('i', 'R_SUCCEEDED(GSPGPU_InvalidateDataCache(top.framebuf0_vaddr,picture->top.size()))'),
      ('r', 'std::memcpy(picture->top.data(),top.framebuf0_vaddr,picture->top.size());')]),
    ('benchmark picture, bottom (CPU console)', 'runtime/application_dump_ctru.cpp', 'finishBenchmarkPicture',
     [('c', None), ('r', 'std::memcpy(picture->bottom.data(),bottom.framebuf0_vaddr,picture->bottom.size());')]),
    ('tour picture', 'runtime/application_dump_ctru.cpp', 'finishTourVisualPicture',
     [('g', None), ('f', 'if(!gpuAlreadyIdle&&platformQueryGpu()!=GpuCompletion::complete)return;'),
      ('i', 'R_FAILED(GSPGPU_InvalidateDataCache(pendingTourVisualTarget,picture->top.size()))'),
      ('r', 'std::memcpy(picture->top.data(),pendingTourVisualTarget,picture->top.size());')]),
    # The game's DCInvalidateRange: the CPU filled the range (fread, Yaz0,
    # ARAM copies); clean and invalidate (CIA a discarded those writes).
    ('game DCInvalidateRange', 'main.cpp', 'invalidateCache',
     [('c', None), ('x', 'svcFlushProcessDataCache(CUR_PROCESS_HANDLE, reinterpret_cast<u32>(memory), size)'), ('r', None)]),
]
# Invalidates that are not reads of GPU results, by design (reported, not modelled).
EXEMPT = [
    ('runtime/gx_framebuffer_ctru.cpp', 'platformInvalidateRetainedDepthA', 'GSPGPU_InvalidateDataCache',
     'developer probe: the "final-A-explicit-invalidate" observation of retained depth A (KNOWN K-CACHE-3: in the default '
     'CPU read-back mode A was written by the CPU, so this invalidate can drop its own writes and report a change that is not the GPU)'),
    ('runtime/gpu_canary_ctru.cpp', 'gpuHang', 'svcInvalidateProcessDataCache',
     'GPU stop evidence: hashes each input range, invalidates it and hashes again to show CPU lines RAM never had; the program is ending'),
]
INVALIDATES = re.compile(r'\b(GSPGPU_InvalidateDataCache|svcInvalidateProcessDataCache|invalidateVram)\s*\(')
# Uses of the GPU-written LCD buffer (the top screen's left eye: the only
# render output, checked below) that must belong to a listed site. The bottom
# screen and the top's right eye are never GPU targets: CPU memory.
SCREEN_READS = re.compile(r'gfxGetFramebuffer\(\s*GFX_TOP|framebuf0_vaddr|framebuf1_vaddr')
NOT_READS = [
    ('runtime/application_dump_ctru.cpp', 'noteTourVisualTarget', 'takes the address of the top buffer; finishTourVisualPicture reads it'),
    ('runtime/gx_framebuffer_ctru.cpp', 'updateVideoPresentation', 'the CPU clears the detached top buffer and cleans it (a CPU write)'),
]
RENDER_OUTPUT = re.compile(r'C3D_RenderTargetSetOutput\(([^;]*)\);')


def protocol(steps):
    return ''.join(step for step, _ in steps)


def check_read_sites(texts):
    """(protocols {name: steps}, problems)."""
    problems, protocols, covered = [], {}, set()
    for name, file, function, steps in READ_SITES:
        raw = texts.get(NATIVE / file)
        body = function_body(strip_comments(raw), function) if raw is not None else None
        if body is None:
            problems.append('%s: function %s not found in %s' % (name, function, file))
            continue
        at = 0
        for step, text in steps:
            if text is None:
                continue
            found = body.find(text, at)
            if found < 0:
                problems.append('%s: step %s "%s" not found in order in %s %s' % (name, step, text, file, function))
                break
            at = found + len(text)
        covered.add((file, function))
        protocols[name] = protocol(steps)
    for file, function, _, _ in EXEMPT:
        covered.add((file, function))
    for file, function, _ in NOT_READS:
        covered.add((file, function))
    # The top screen's left eye is the only render output: the bottom screen
    # and the right eye are written by the CPU alone.
    for path, raw in texts.items():
        if path.is_relative_to(NATIVE) and '/tests/' not in str(path):
            for m in RENDER_OUTPUT.finditer(strip_comments(raw)):
                if not re.search(r',\s*GFX_TOP\s*,\s*GFX_LEFT\s*,', m.group(1)):
                    problems.append('%s: a render output other than the top left eye: %s' % (path.relative_to(NATIVE), m.group(0)))
    for path, raw in texts.items():
        if not path.is_relative_to(NATIVE):
            continue
        text = strip_comments(raw)
        relative = str(path.relative_to(NATIVE))
        for m in list(INVALIDATES.finditer(text)) + list(SCREEN_READS.finditer(text)):
            _, function = enclosing(text, m.start())
            if function in ('invalidateVram',) and m.group(0).startswith('invalidateVram'):
                continue  # its own definition line
            if (relative, function) not in covered:
                line = text.count('\n', 0, m.start()) + 1
                problems.append('%s:%d: %s in %s is an unlisted invalidate or screen read (add it to READ_SITES)'
                                % (relative, line, m.group(0).rstrip('('), function))
    return protocols, problems


def read_sites(work):
    texts = {path: path.read_text(errors='replace') for path in tree_sources()}
    protocols, problems = check_read_sites(texts)
    exe = work / 'gx-readback-cache-property-test'
    subprocess.run(['clang++', '-std=c++20', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    '-fno-omit-frame-pointer', str(NATIVE / 'tests/gx_readback_cache_property_test.cpp'), '-o', str(exe)],
                   check=True, timeout=600)
    env = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
    arguments = ['%s=%s' % (name.replace(' ', '_').replace('=', '_'), steps) for name, steps in protocols.items()
                 if 'r' in steps]
    result = subprocess.run([str(exe), *arguments], capture_output=True, text=True, timeout=900, env=env)
    print(result.stdout + result.stderr, end='')
    # Negative controls: protocols one step short of the rule must fail.
    wrong = {'no_fence': 'gir', 'no_invalidate': 'gfr', 'short_invalidate': 'gfsr', 'invalidate_before_fence': 'gifr',
             'CPU_writes_invalidated': 'cir', 'CPU_writes_invalidated_old_invalidateCache': 'cir'}
    caught = 0
    for name, steps in wrong.items():
        one = subprocess.run([str(exe), '--trials', '2000', '%s=%s' % (name, steps)], capture_output=True, text=True, timeout=600, env=env)
        caught += one.returncode == 1
    # The source table must catch a missing invalidate and an unlisted read.
    path = NATIVE / 'runtime/application_dump_ctru.cpp'
    mutated = dict(texts)
    mutated[path] = texts[path].replace('okay=completed&&R_SUCCEEDED(GSPGPU_InvalidateDataCache(staging,chunkBytes));', 'okay=completed;')
    source_controls = [bool(check_read_sites(mutated)[1])]
    mutated[path] = texts[path] + '\nvoid strayRead(void* to){std::memcpy(to,gfxGetFramebuffer(GFX_TOP,GFX_LEFT,nullptr,nullptr),64);}\n'
    source_controls.append(any('unlisted' in p for p in check_read_sites(mutated)[1]))
    # writeBmp as it was before P33: the CPU-drawn bottom screen invalidated too.
    console = NATIVE / 'runtime/dev_console.cpp'
    mutated = dict(texts)
    mutated[console] = re.sub(r'if\(screen==GFX_TOP\)GSPGPU_InvalidateDataCache\(pixels,240\*width\*bytes\);\s*'
                              r'else GSPGPU_FlushDataCache\(pixels,240\*width\*bytes\);',
                              'GSPGPU_InvalidateDataCache(pixels,240*width*bytes);', texts[console])
    source_controls.append(mutated[console] != texts[console] and
                           any('tour BMP, bottom' in p for p in check_read_sites(mutated)[1]))
    # Known K-CACHE-2: dirty lines in a destination before the GPU writes it.
    history = subprocess.run([str(exe), '--dirty-history', '--trials', '2000',
                              *[a for a in arguments if a.split('=', 1)[1].startswith('g')]],
                             capture_output=True, text=True, timeout=900, env=env)
    known = re.search(r'(\d+) known K-CACHE-2', history.stdout)
    summary = re.search(r'read-back cache rule: .*', result.stdout)
    line = ('%s; sites %d (%d exempt by design), %d source problems; negative controls %d/%d model, %d/%d source; '
            'known K-CACHE-2 %s trials with dirty lines before the GPU write'
            % (summary.group(0) if summary else 'read-back cache rule: no summary', len(READ_SITES), len(EXEMPT), len(problems),
               caught, len(wrong), sum(source_controls), len(source_controls), known.group(1) if known else '?'))
    ok = result.returncode == 0 and not problems and caught == len(wrong) and all(source_controls)
    return line, problems, ok


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sequences', type=int, default=60)
    parser.add_argument('recorded', nargs='*', help='gpu-jobs.bin files or directories searched for them')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='gx-cache-rule-') as folder:
        code, output = build_and_run(Path(folder), args.sequences)
        # Negative controls of the model (P33 a, I-MEM-9): both must fail.
        env = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
        exe = Path(folder) / 'gx-cache-rule-property-test'
        model_controls = []
        for flag, needle in (('--foreign-splits', 'lists by another thread'), ('--no-retain', 'COUNTEREXAMPLE I-MEM-9')):
            control = subprocess.run([str(exe), '20', flag], capture_output=True, text=True, timeout=900, env=env)
            model_controls.append(control.returncode == 1 and needle in control.stdout)
        readback_line, readback_problems, readback_ok = read_sites(Path(folder))
    owner_line, owner_problems, owner_controls = owner_paths()
    for problem in owner_problems + readback_problems:
        print('COUNTEREXAMPLE ' + problem)
    print(owner_line)
    print(readback_line)
    print('model negative controls (--foreign-splits, --no-retain): %d/%d fail as they must' % (sum(model_controls), len(model_controls)))
    summary = re.search(r'cache rule: .*', output)
    found = rings(args.recorded)
    total_lists = total_missing = 0
    for path in found:
        lists, missing, examples = check_ring(path)
        total_lists += lists
        total_missing += missing
        for example in examples:
            print('COUNTEREXAMPLE %s: %s (list sent without the flush flag)' % (path, example))
    print('recorded GSP rings: %d files, %d command-list jobs, %d without the flush flag' % (len(found), total_lists, total_missing))
    print('%s; recorded rings %d/%d lists flagged' % (summary.group(0) if summary else 'cache rule: no summary',
                                                     total_lists - total_missing, total_lists))
    failed = (code or total_missing or not summary or owner_problems or not all(owner_controls) or not readback_ok
              or not all(model_controls))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
