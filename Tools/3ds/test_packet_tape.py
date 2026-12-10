#!/usr/bin/env python3
"""Check packet tapes (Source/platforms/3ds/runtime/packet_tape.hpp) against
the original path: synthetic J3D material packets run through a command
stream with the tapes on and the second-core queue's mirror processor, and
through a plain stream. Every shape must be drawn in order under the same
bank (EVERY word, epochs and state hashes included) and bindings, and the
game thread's own bank must equal the reference's after every packet.
Scenarios: tapes on, off, census, the tapes' verify mode (no mismatch
allowed), the queue's verify mode, a store too small for every tape (tapes
are evicted and made again), random register traffic, a consumer thread
(also under ThreadSanitizer), and the queue's record hashes with the tapes
on and off (each picture's must be the hash of the original path's shapes).
The native Link (runtime/link_native.hpp, scenarios link-*): the packets of
two models write their notes directly instead of having them captured, with
the switch on, off and in verify (skinned multi-matrix shapes, differential
lists that change every picture, hidden shapes, texture swaps, evicted
tapes); notes of another form must never ship, and verify must report one
planted wrong matrix word as its only difference. link-switch: the switch
`linknative` is off by default, chosen by its features.txt word, and held
off by an A/B mask and by a reference picture.
Resident room packets (packet_tape.hpp `bgresident`, scenarios resident-*):
half of the admitted packets keep their last record and ship it with each
picture's values written in, without the comparison; the same checks hold
them to the original path, verify mode must find every kept record equal to
the comparison's, and one planted wrong word must be its only difference.
Material epochs (tape::materialEpoch, native Link PICA's proof), in every
scenario: each tape shape is drawn with one, nothing else has one, and one
epoch never covers two different material lists or texture calls of its
packet. link-epoch: TEV and fog colour calls that change every picture leave
the epochs where they are; link-epoch-control: a constant alpha call that
changes every picture moves them.
The runtime sources are also compiled for the ARM11."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess

ROOT=Path(__file__).resolve().parents[2]
OUT=ROOT/'Diagnostics/alpha27/packet-tape'
SCENARIOS=['ordon-colors','on','off','census','verify','queue-verify','small-store','hash-on','hash-off','fuzz','fuzz-verify','threads','threads-verify',
           'threads-fuzz','threads-small','handoff','threads-handoff',
           'link-switch','link-off','link-on','link-on-tapes','link-runs','link-nohandoff','link-verify','link-verify-tapes','link-verify-plant','link-queue-closed','link-tapes-off',
           'link-tape-verify','link-queue-verify','link-small-store','link-hash-on','link-hash-off',
           'link-epoch','link-epoch-control',
           'link-inline-form','link-inline-form-verify',
           'threads-link','threads-link-runs','threads-link-verify',
           'resident-on','resident-runs','resident-nohandoff','resident-verify','resident-verify-plant','resident-tape-verify',
           'resident-small-store','resident-hash-on','resident-epoch','threads-resident','threads-resident-runs','threads-resident-verify']

def main():
    global OUT
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--output',type=Path,default=OUT)
    OUT=parser.parse_args().output.resolve()
    OUT.mkdir(parents=True,exist_ok=True)
    native=ROOT/'Source/platforms/3ds';aurora=ROOT/'Source/extern/aurora'
    compiled=[native/'tests/packet_tape_test.cpp',native/'runtime/packet_tape.cpp',native/'runtime/native_packets.cpp',
              native/'runtime/gx_stream.cpp',native/'runtime/gx_worker.cpp',native/'runtime/gx_commands.cpp',
              native/'runtime/gx_vertex_decode.cpp',native/'runtime/gd_native.cpp',aurora/'lib/dolphin/gd/GDGeometry.cpp',
              aurora/'lib/gx/dl.cpp',aurora/'lib/gx/attr_fmt.cpp']
    inputs=[*compiled,Path(__file__).resolve(),native/'runtime/packet_tape.hpp',native/'runtime/native_packets.hpp',
            native/'runtime/gx_stream.hpp',native/'runtime/gx_worker.hpp',native/'runtime/gx_bank_delta.hpp',
            native/'runtime/gx_commands.hpp',native/'runtime/gx_target_extent.hpp',native/'runtime/perf_features.hpp',
            native/'runtime/link_native.hpp']
    common=['-std=c++20','-DTARGET_PC=1','-DDUSK_TARGET_3DS=1','-I'+str(aurora/'include'),'-Wall','-Wextra','-Werror',
            '-fno-strict-aliasing']
    devkit=Path(os.environ.get('DEVKITARM',Path.home()/'devkitpro/devkitARM'))
    arm=[str(devkit/'bin/arm-none-eabi-g++'),*common,'-O3','-march=armv6k','-mtune=mpcore','-mfloat-abi=hard','-mfpu=vfp',
         '-mtp=soft','-fno-short-enums','-D__3DS__','-fstack-usage']
    commands=[['clang++',*common,'-Wno-switch','-O1','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer',
               *map(str,compiled),'-o',str(OUT/'test')],
              ['clang++',*common,'-Wno-switch','-O1','-g','-fsanitize=thread',*map(str,compiled),'-o',str(OUT/'test-tsan')],
              [*arm,'-c',str(native/'runtime/packet_tape.cpp'),'-o',str(OUT/'packet-tape-arm.o')],
              [*arm,'-c',str(native/'runtime/gx_stream.cpp'),'-o',str(OUT/'gx-stream-arm.o')],
              [*arm,'-c',str(native/'runtime/gx_worker.cpp'),'-o',str(OUT/'gx-worker-arm.o')]]
    runs=[[str(OUT/'test'),name] for name in SCENARIOS]+[[str(OUT/'test-tsan'),name] for name in ('threads','threads-fuzz','threads-small','threads-handoff','threads-link','threads-link-runs','threads-link-verify',
                                                                                       'threads-resident','threads-resident-runs','threads-resident-verify')]
    hashes={str(p.relative_to(ROOT)):hashlib.sha256(p.read_bytes()).hexdigest() for p in inputs}
    report={'status':'running','origin':'synthetic host execution (ASan/UBSan, ThreadSanitizer) and ARM compilation only',
            'input_sha256':hashes,'commands':commands,'runs':runs,
            'limits':['synthetic packets shaped like J3D material packets; the J3D code itself is not compiled here '
                      '(its calls into the stream are proven at run time by packet-tape.txt v)',
                      'host threads stand in for core 2; no GPU, no cache: cross-core visibility on the console is not shown here',
                      'the draw adapter is the test\'s: it notes banks and bindings, it does not plan PICA draws']}
    path=OUT/'results.json';path.write_text(json.dumps(report)+'\n')
    try:
        with (OUT/'build.log').open('w') as log:
            for command in commands:subprocess.run(command,stdout=log,stderr=subprocess.STDOUT,check=True,timeout=900)
        text=''
        for run in runs:
            done=subprocess.run(run,capture_output=True,text=True,timeout=900,
                                env={**os.environ,'ASAN_OPTIONS':'halt_on_error=1:abort_on_error=1',
                                     'UBSAN_OPTIONS':'halt_on_error=1:print_stacktrace=1','TSAN_OPTIONS':'halt_on_error=1'})
            line=done.stdout+done.stderr;text+=line;print(line,end='');done.check_returncode()
        (OUT/'test.log').write_text(text)
        assert hashes=={str(p.relative_to(ROOT)):hashlib.sha256(p.read_bytes()).hexdigest() for p in inputs}
        report.update(status='pass',inputs_unchanged=True,arm_stack_usage={p.name:p.read_text() for p in OUT.glob('*.su')})
    except (OSError,subprocess.SubprocessError,AssertionError) as error:
        report.update(status='fail',error=str(error));print((OUT/'build.log').read_text()[-6000:]);print(error)
    finally:path.write_text(json.dumps(report,indent=2)+'\n')
    print('test_packet_tape:',report['status'])
    return int(report['status']!='pass')

if __name__=='__main__':raise SystemExit(main())
