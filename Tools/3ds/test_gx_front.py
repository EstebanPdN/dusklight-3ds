#!/usr/bin/env python3
"""Check the second painter's portable parts (runtime/gx_front.hpp): the ring and the run protocol
(order, copied values, wrap-around, the game party moving only with the front thread idle, deferred
mode) and the hand-over of the register bank (the same command sequences made directly on one stream
and through the front thread on another give the same bank and the same log at every shape), the
threaded parts also under ThreadSanitizer, and the header compiled for the console."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess

ROOT=Path(__file__).resolve().parents[2]
OUT=ROOT/'Diagnostics/alpha25/gx-front'

def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--output',type=Path,default=OUT)
    out=parser.parse_args().output.resolve();out.mkdir(parents=True,exist_ok=True)
    native=ROOT/'Source/platforms/3ds';aurora=ROOT/'Source/extern/aurora'
    compiled=[native/'tests/gx_front_test.cpp',native/'runtime/gx_stream.cpp',native/'runtime/gx_commands.cpp',
              native/'runtime/gx_vertex_decode.cpp',native/'runtime/gd_native.cpp',
              aurora/'lib/dolphin/gd/GDGeometry.cpp',aurora/'lib/gx/dl.cpp',aurora/'lib/gx/attr_fmt.cpp']
    inputs=[*compiled,Path(__file__).resolve(),native/'runtime/gx_front.hpp',native/'runtime/gx_stream.hpp',
            native/'runtime/gx_commands.hpp',native/'runtime/gx_bank_delta.hpp']
    common=['-std=c++20','-DTARGET_PC=1','-DDUSK_TARGET_3DS=1','-I'+str(aurora/'include'),'-Wall','-Wextra','-Werror',
            '-Wno-switch','-fno-strict-aliasing']
    arm=[str(Path(os.environ.get('DEVKITARM',Path.home()/'devkitpro/devkitARM'))/'bin/arm-none-eabi-g++'),*common,'-O2','-march=armv6k',
         '-mtune=mpcore','-mfloat-abi=hard','-mfpu=vfp','-mtp=soft','-fno-short-enums','-D__3DS__']
    probe=out/'front-arm.cpp';probe.write_text('#include "%s"\nint frontProbe(){return int(dusk::native::front::front().started());}\n'%(native/'runtime/gx_front.hpp'))
    commands=[['clang++',*common,'-O1','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer',*map(str,compiled),'-o',str(out/'test')],
              ['clang++',*common,'-O1','-g','-fsanitize=thread',*map(str,compiled),'-o',str(out/'test-tsan')],
              [*arm,'-c',str(probe),'-o',str(out/'front-arm.o')]]
    runs=[[str(out/'test')],[str(out/'test-tsan'),'threads']]
    hashes={str(p.relative_to(ROOT)):hashlib.sha256(p.read_bytes()).hexdigest() for p in inputs}
    report={'status':'running','origin':'synthetic host execution (ASan/UBSan, ThreadSanitizer) and ARM compilation of the header',
            'input_sha256':hashes,'commands':commands,'runs':runs,
            'limits':['host threads and condition variables stand in for the core 3 thread and its kernel events',
                      'the J3D walk, the worker queue and the draw adapter are not part of this test',
                      'no GPU, no cache: cross-core visibility on the console is not shown here']}
    path=out/'results.json';path.write_text(json.dumps(report)+'\n')
    try:
        with (out/'build.log').open('w') as log:
            for command in commands:subprocess.run(command,stdout=log,stderr=subprocess.STDOUT,check=True,timeout=600)
        text=''
        for run in runs:
            done=subprocess.run(run,capture_output=True,text=True,timeout=900,
                                env={**os.environ,'ASAN_OPTIONS':'halt_on_error=1:abort_on_error=1',
                                     'UBSAN_OPTIONS':'halt_on_error=1:print_stacktrace=1','TSAN_OPTIONS':'halt_on_error=1'})
            text+=done.stdout+done.stderr;print(done.stdout+done.stderr,end='');done.check_returncode()
        (out/'test.log').write_text(text)
        assert hashes=={str(p.relative_to(ROOT)):hashlib.sha256(p.read_bytes()).hexdigest() for p in inputs}
        report.update(status='pass',inputs_unchanged=True)
    except (OSError,subprocess.SubprocessError,AssertionError) as error:
        report.update(status='fail',error=str(error));print((out/'build.log').read_text()[-6000:])
    finally:path.write_text(json.dumps(report,indent=2)+'\n')
    print('test_gx_front:',report['status'])
    return int(report['status']!='pass')

if __name__=='__main__':raise SystemExit(main())
