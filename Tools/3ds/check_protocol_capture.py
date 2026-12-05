#!/usr/bin/env python3
"""Build gate: a protocol build carries no per-draw GPU capture (docs/INVARIANTS.md I-TEST-3).

The per-draw capture of Build/forge-test/scripts/gpu-target.py turned on one draw per GPU
list (``platformSetGpuDiagnostics(false,true)``, about 7,000 lists a picture) around a
``requestGpuListCapture`` in the camera and target phases. On 2026-12-03 it hung the whole
New 3DS right after the capture in Palace of Twilight rooms (perf-changes.log, KEEP, DO NOT
REPEAT). This gate reads a source tree (the repository's, or a protocol workspace after its
patch scripts ran) and refuses any site of the GPU diagnostics and list-capture calls that is
not one of the judged sites below.

The judged sites are the tree's own:
- the measurement's gpu stage (measured_dump.hpp: one draw per list for its gpu pictures, left
  out where the PICA stopped, I-TEST-5) and the calls that restore the boot state;
- the boot switches (game_startup.cpp: gpu-phases.txt, gpu-draw-times.txt);
- the automatic test's ordinary list captures (dev_console.cpp: the camera and still phases'
  midpoints, ``requestDevRoomGpuLists`` behind its SD switch), which keep the lists as they are.

    python3 -I Tools/3ds/check_protocol_capture.py [SOURCE_DIR]      (default: the tree's Source/)

A protocol build.sh runs it on the workspace's Source/ after its patch scripts (before CMake).
"""
import re
import sys
from pathlib import Path

NAMES = ('platformSetGpuDiagnostics', 'requestGpuListCapture', 'requestDevRoomGpuLists')
# (file under Source/, line with spaces removed) -> sites allowed
JUDGED = {
    ('platforms/3ds/runtime/gpu_sync.hpp', 'voidplatformSetGpuDiagnostics(boolphases,booldrawTimes);'): 1,
    ('platforms/3ds/runtime/gpu_sync_ctru.cpp', 'voidplatformSetGpuDiagnostics(boolphases,booloneDrawPerList){gpuPhasesOn=phases||oneDrawPerList;drawTimes=oneDrawPerList;}'): 1,
    ('platforms/3ds/runtime/gpu_sync_ctru.cpp', '//GPUtimediagnostics(platformSetGpuDiagnostics):onedrawperlist,and'): 1,
    ('platforms/3ds/runtime/game_startup.cpp', 'platformSetGpuDiagnostics(phases,drawTimes);'): 1,
    ('platforms/3ds/runtime/game_startup.cpp', 'if(captureRoomOwners)captureRoomOwners=requestDevRoomGpuLists();'): 1,
    ('platforms/3ds/runtime/measured_dump.hpp', 'platformSetGpuDiagnostics(basePhases,true);'): 1,
    ('platforms/3ds/runtime/measured_dump.hpp', 'if(!state.forDump)platformSetGpuDiagnostics(basePhases,baseDrawTimes);'): 1,
    ('platforms/3ds/runtime/measured_dump.hpp', 'if(state.forDump&&state.plan.gpu)platformSetGpuDiagnostics(basePhases,baseDrawTimes);'): 1,
    # finish(), abandon() and leaveOutOneDraw() (P46: the walk-in restores the boot state)
    ('platforms/3ds/runtime/measured_dump.hpp', 'platformSetGpuDiagnostics(basePhases,baseDrawTimes);'): 3,
    ('platforms/3ds/runtime/gpu_list_capture.hpp', 'boolrequestGpuListCapture(constchar*directory,constchar*phase,constchar*stage,introom);'): 1,
    ('platforms/3ds/runtime/gpu_list_capture_ctru.cpp', 'boolrequestGpuListCapture(constchar*directory,constchar*phase,constchar*stage,introom){'): 1,
    ('platforms/3ds/runtime/dev_console.cpp', 'requestGpuListCapture(tour.zoneDir,phases[tour.phase].name,z.stage,r.room);'): 1,
    ('platforms/3ds/runtime/dev_console.cpp', 'boolrequestDevRoomGpuLists(){'): 1,
    ('platforms/3ds/runtime/dev_console.cpp', 'returnrequestGpuListCapture(tour.zoneDir,label,zoneStages[entry.stage].stage,zoneRooms[entry.room].room);'): 1,
    ('platforms/3ds/runtime/dev_console.hpp', 'boolrequestDevRoomGpuLists();'): 1,
}
SUFFIXES = {'.c', '.cc', '.cpp', '.h', '.hpp', '.inc'}
ONE_DRAW_ON = re.compile(r'platformSetGpuDiagnostics\s*\([^,()]*,\s*true\s*\)')


def sites(source):
    found = {}
    for path in sorted(source.rglob('*')):
        if path.suffix not in SUFFIXES or not path.is_file() or path.name.startswith('.'):
            continue  # hidden files are editors' and tools' scratch copies, not sources
        relative = path.relative_to(source).as_posix()
        if relative.startswith('platforms/3ds/tests/'):
            continue  # host tests call stand-ins
        text = path.read_text(errors='replace')
        if not any(name in text for name in NAMES):
            continue
        for number, line in enumerate(text.splitlines(), 1):
            if any(name in line for name in NAMES):
                key = (relative, re.sub(r'\s+', '', line))
                found.setdefault(key, []).append(number)
    return found


def main(argv):
    source = Path(argv[1]) if len(argv) > 1 else Path(__file__).resolve().parents[2] / 'Source'
    if not (source / 'platforms/3ds/runtime').is_dir():
        print(f'check_protocol_capture: {source} is not a source tree (no platforms/3ds/runtime)')
        return 2
    found = sites(source)
    problems = []
    for key, lines in found.items():
        allowed = JUDGED.get(key, 0)
        if len(lines) > allowed:
            relative, text = key
            kind = ('per-draw capture (one draw per GPU list outside the measurement; gpu-target.py?)'
                    if ONE_DRAW_ON.search(text) and 'basePhases' not in text else 'unjudged GPU diagnostics or capture site')
            problems.append(f'{relative}:{",".join(map(str, lines))}: {kind}: {text[:140]}')
    missing = [key for key, count in JUDGED.items() if len(found.get(key, [])) < count]
    for line in problems:
        print('check_protocol_capture: REFUSED', line)
    for relative, text in missing:
        print(f'check_protocol_capture: judged site moved or removed (update the judged list): {relative}: {text[:100]}')
    total = sum(len(v) for v in found.values())
    print(f'protocol capture gate: {total} sites, {len(problems)} refused, {len(missing)} judged sites missing')
    return 1 if problems or missing else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
