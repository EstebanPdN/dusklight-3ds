#!/usr/bin/env python3
"""Host checks of the harness and tools invariants (docs/INVARIANTS.md, protocol item P26).

Rows: I-TEST-3, 5, 6, 7, 8, 9, 10, 11, 12, 13 (with 13-START, P64), 17, 20 (L31b) (I-TEST-14 is Tools/3ds/test_forge_readers.py).

1. Production statements are copied verbatim out of the sources into generated
   include files (a missing or changed statement fails here), so the C++
   property test runs the shipped text and not a paraphrase:
     dev_console.cpp   the one-draw stop room and its per-picture rule, the warp
                       wait, the resume decision after a restart, the route
                       clock (phaseFrames, routePhase, the phase advance of
                       stepTour and the pad's route time), the event hold
                       (L31b: eventHoldOpen, eventHoldInput, noteEventHold,
                       the pad's and the tick sample's hold statements and the
                       action count), the case's start
                       in logic ticks (P64: the boundary functions, stepTour
                       and its load and settle cases, the pad's boundary);
     measured_dump.hpp keep() (the real header is included as well);
     game_startup.cpp  the travel's pending save state and its application,
                       and the title pools developerWarp keeps.
2. Source/platforms/3ds/tests/harness_rows_property_test.cpp (ASan/UBSan) over
   those statements. Every row has a negative control: the runner builds the
   test again with one planted mutant (or the code before the fix) per row and
   requires that row to fail.
3. Python properties and gates: measure_report.py (I-TEST-7), the protocol
   capture gate check_protocol_capture.py against a gpu-target.py mutant
   (I-TEST-3), the title-start pools and tour completion rules (I-TEST-11),
   forge_views_diff.py's real-speed refusal (I-TEST-12), and the
   workspace copy of build.sh with rsync (I-TEST-17).

Fixed seeds; a failure prints COUNTEREXAMPLE ... seed= and exits 1; a known,
documented counterexample prints KNOWN and is counted, not failed. The last
line is the one-line summary.

    python3 -I Tools/3ds/test_harness_rows.py
"""
import importlib.util
import io
import os
from pathlib import Path
import contextlib
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / 'Source'
NATIVE = SRC / 'platforms/3ds'
RUNTIME = NATIVE / 'runtime'
TOOLS = ROOT / 'Tools/3ds'
sys.path.insert(0, str(TOOLS))


def fail(message):
    print(f'test_harness_rows: {message}')
    sys.exit(1)


def exactly(text, needle, what, count=1):
    found = text.count(needle)
    if found != count:
        fail(f'{what}: expected {count} occurrence(s) of {needle!r}, found {found}')
    return needle


def line_of(text, prefix, what):
    """The single line (without indentation) that starts with prefix after its indentation."""
    found = [l.strip() for l in text.splitlines() if l.strip().startswith(prefix)]
    if len(found) != 1:
        fail(f'{what}: expected one line starting {prefix!r}, found {len(found)}')
    return found[0]


def function(text, head, what):
    """A function from its head line to the first line that is a lone closing brace."""
    at = text.find(head)
    if at < 0 or text.count(head) != 1:
        fail(f'{what}: function head {head!r} not found exactly once')
    end = text.index('\n}\n', at)
    return text[at:end + 3]


def between(text, start, stop, what):
    """From start through the end of the line that contains stop (both found exactly once after start)."""
    if text.count(start) != 1:
        fail(f'{what}: {start!r} found {text.count(start)} times')
    at = text.index(start)
    end = text.index(stop, at)
    end = text.index('\n', end)
    return text[at:end + 1]


# --------------------------------------------------------------------- extraction
# (include file, statement) in source order; L31 added the target phase's hold for its pictures
# (targetHold, notePictureCoverage, the second hold line); L31b the ticks an event held (pictureHeld).
ADVANCE = (
    ('hr_advance_from.inc', 'const unsigned from=tour.phaseFrame,to=from+(harness.ticks&&tour.phase!=profilePhase?status.ticks-caseRun.pictureHeld:1u);'),
    ('hr_advance_stalled.inc', 'caseRun.stalled+=caseRun.pictureHeld;caseRun.pictureHeld=0;'),
    ('hr_advance_target.inc', 'const bool targetHold=tour.phase==targetPhase&&targetHeld(caseRun.coverage.targetPictures+1,from);'),
    ('hr_advance_note.inc', 'notePictureCoverage(status);'),
    ('hr_advance_held.inc', 'const bool wasHeld=caseRun.held;'),
    ('hr_advance_to.inc', 'tour.phaseFrame=to;'),
    ('hr_advance_ended.inc', 'bool ended=tour.phaseFrame>=phaseFrames(tour.phase)&&!capturingIdle&&!roomMeasuresPending();'),
    ('hr_advance_still.inc', 'if(ended&&tour.phase==stillPhase&&stillProgram(status))ended=false;'),
    ('hr_advance_target_hold.inc', 'if(ended&&targetHold)ended=false;'),
    ('hr_advance_hold.inc', 'caseRun.held=tour.phaseFrame>=phaseFrames(tour.phase)&&!ended;'),
    ('hr_advance_length.inc', 'const unsigned length=phaseFrames(tour.phase);'),
    ('hr_advance_carry.inc', 'tour.phaseFrame=harness.ticks&&tour.phase<stillPhase&&!wasHeld?tour.phaseFrame-length:0;'),
    ('hr_advance_next.inc', 'if(++tour.phase==phaseCount){'),
    ('hr_advance_floor.inc', 'tour.phaseFrame=std::min(tour.phaseFrame,phaseFrames(tour.phase)-1); // a phase is never skipped whole'),
)
ADVANCE_LINES = tuple(line for _, line in ADVANCE)
PAD_ROUTE = ('unsigned phase=tour.phase,tick=tour.phaseFrame;',
             'if(harness.ticks&&phase!=profilePhase){tick+=padTickOffset-caseRun.pictureHeld;routePhase(phase,tick);}')
# L31b: the pad's hold right after its route time; the tick sample's hold and action count (devConsoleTourTick).
PAD_HOLD = 'unsigned rewind;if(eventHoldInput(phase,tick,rewind))return;'
TICK_HOLD = 'const bool held=tour.state==tourRun&&noteEventHold(phase,tick,t);'
TICK_ACTIONS = ('if(phase==3&&!held&&t.acting&&!run.wasActing)++c.actions;', 'run.wasActing=t.acting;')


def extract(out):
    console = (RUNTIME / 'dev_console.cpp').read_text()
    measured = (RUNTIME / 'measured_dump.hpp').read_text()
    startup = (RUNTIME / 'game_startup.cpp').read_text()
    pieces = {}
    pieces['hr_tour_mode.inc'] = line_of(console, 'enum TourMode {', 'tour modes')
    pieces['hr_phase_struct.inc'] = line_of(console, 'struct Phase {', 'phase struct')
    phases = between(console, 'constexpr Phase phases[]=', 'targetPhase=4;', 'phase table')
    pieces['hr_phases.inc'] = phases
    pieces['hr_has_story.inc'] = line_of(console, 'bool hasStory(int mode){', 'hasStory')
    pieces['hr_story_zone.inc'] = line_of(console, 'bool storyZone(unsigned index){', 'storyZone')
    pieces['hr_phase_frames.inc'] = function(console, 'unsigned phaseFrames(unsigned phase){', 'phaseFrames')
    pieces['hr_route_phase.inc'] = function(console, 'void routePhase(unsigned& phase,unsigned& tick){', 'routePhase')
    pieces['hr_target_held.inc'] = function(console, 'bool targetHeld(unsigned pictures,unsigned frame){', 'targetHeld')
    pieces['hr_note_coverage.inc'] = function(console, 'void notePictureCoverage(const DevGameStatus&){', 'notePictureCoverage')
    pieces['hr_listed_after.inc'] = function(console, 'unsigned listedAfter(unsigned index){', 'listedAfter')
    pieces['hr_last_zone.inc'] = function(console, 'unsigned lastZone(){', 'lastZone')
    pieces['hr_resume_point.inc'] = line_of(console, 'enum ResumePoint {', 'resume points')
    pieces['hr_number.inc'] = function(console, 'unsigned number(const char* text,const char* key,unsigned fallback){', 'number')
    pieces['hr_resume.inc'] = between(console, '        const unsigned failed=number(text,"next=",0);',
                                      '        }else unlink(statePath);', 'resume decision')
    pieces['hr_seconds.inc'] = line_of(console, 'std::uint64_t seconds(std::uint64_t ticks){', 'seconds')
    pieces['hr_warp_waited.inc'] = line_of(console, 'bool warpWaitedTooLong(){', 'warp wait')
    pieces['hr_one_draw_stop.inc'] = line_of(console, 'bool oneDrawStopRoom(const char* stage,int room){', 'one-draw stop room')
    pieces['hr_one_draw_set.inc'] = line_of(console, 'measured::setOneDrawPictures(', 'one-draw rule per picture')
    # The phase advance of stepTour's tourRun case, in source order.
    run = console[console.index('    case tourRun:{\n        // The phase\'s clock'):]
    run = run[:run.index('    case tourDump:')]
    at = 0
    for line in ADVANCE_LINES:
        where = run.find(line, at)
        if where < 0 or run.count(line) != 1:
            fail(f'phase advance: {line!r} missing, repeated or out of order in stepTour')
        at = where + len(line)
    for name, line in ADVANCE:
        pieces[name] = line + ('}' if line.endswith('{') else '')
    # The pad's route time: the same two statements in devConsoleTourTick and devConsoleVirtualPad.
    for line in PAD_ROUTE:
        exactly(console, line, 'pad route time', 2)
    pad = console[console.index('void devConsoleVirtualPad('):]
    pad = pad[pad.index('    // Route time of this tick'):]
    if not pad.startswith('    // Route time of this tick: with route=ticks the phase\'s tick (carried\n'
                          '    // into the next phase when this picture passes its end, routePhase).\n'
                          '    ' + PAD_ROUTE[0] + '\n    ' + PAD_ROUTE[1] + '\n'
                          '    // A game event\'s tick: no input, the phase\'s clock waits (L31b, eventHoldInput).\n'
                          '    ' + PAD_HOLD + '\n'):
        fail('pad route time: devConsoleVirtualPad no longer starts the room route with the two route statements and the event hold')
    pieces['hr_pad_route.inc'] = '\n'.join(PAD_ROUTE)
    pieces['hr_pad_hold.inc'] = exactly(console, PAD_HOLD, 'pad event hold')
    # The tick sample (devConsoleTourTick): the route time, then the hold, before the sample is kept.
    tick = function(console, 'void devConsoleTourTick(const TourTick& t){', 'devConsoleTourTick')
    order = [tick.find(PAD_ROUTE[0]), tick.find(PAD_ROUTE[1]), tick.find(TICK_HOLD), tick.find('run.tick=t;'),
             tick.find(TICK_ACTIONS[0]), tick.find(TICK_ACTIONS[1])]
    if min(order) < 0 or order != sorted(order):
        fail('devConsoleTourTick: route time, event hold, sample, action count not found in that order')
    pieces['hr_tick_hold.inc'] = exactly(console, TICK_HOLD, 'tick event hold')
    pieces['hr_tick_actions.inc'] = '\n'.join(exactly(console, line, 'action count') for line in TICK_ACTIONS)
    # The event hold's functions (L31b), from the phase mask through noteEventHold.
    first = 'constexpr std::uint32_t eventHoldPhases='
    exactly(console, first, 'event hold phases')
    hold = console[console.index(first):]
    hold = hold[:hold.index('\n}\n', hold.index('bool noteEventHold(')) + 3]
    for head in ('bool eventShown(', 'bool eventHoldOn(', 'bool eventHoldOpen(', 'bool eventHoldInput(', 'bool noteEventHold('):
        exactly(hold, head, 'event hold functions')
    pieces['hr_event_hold.inc'] = hold
    # The room case's start in logic ticks (P64): the boundary functions, the pad's and the tick sample's
    # boundary statements, stepTour and its load and settle cases.
    pieces['hr_tour_state.inc'] = line_of(console, 'enum TourState {', 'tour states')
    pieces['hr_settle_clock.inc'] = line_of(console, 'struct SettleClock {', 'settle clock')
    pieces['hr_case_view.inc'] = between(console, 'struct CaseView {', 'CaseView caseView(const TourTick& t){', 'case view')
    pieces['hr_case_active.inc'] = between(console, 'bool caseTickPending;', 'bool caseClockActive(){', 'case clock active')
    for name, head in (('hr_load_arrived.inc', 'bool loadArrived(const CaseView& v,unsigned count){'),
                       ('hr_settle_done.inc', 'bool settleDone(const CaseView& v,unsigned count){'),
                       ('hr_enter_settle.inc', 'void enterSettle(unsigned next){'),
                       ('hr_start_route.inc', 'void startRoute(unsigned next){'),
                       ('hr_case_clock.inc', 'bool caseClockTick(const CaseView& v,unsigned next){'),
                       ('hr_step_tour.inc', 'bool stepTour(const DevGameStatus& status){')):
        pieces[name] = function(console, head, name)
    pieces['hr_settle_length.inc'] = line_of(console, 'unsigned settleLength(){', 'settle length')
    for head in ('    case tourLoad:\n', '    case tourRun:{\n'):
        exactly(console, head, 'stepTour load, settle and run cases')
    pieces['hr_load_settle.inc'] = console[console.index('    case tourLoad:\n'):console.index('    case tourRun:{\n')]
    if not pieces['hr_load_settle.inc'].count('    case tourSettle:\n') == 1:
        fail('stepTour: the settle case does not follow the load case')
    pieces['hr_pad_boundary.inc'] = line_of(console, 'if constexpr(harnessBuilt)if(caseTickPending&&offset){', 'pad boundary')
    pieces['hr_tick_pending.inc'] = line_of(console, 'if(caseClockActive()){caseTickPending=true;', 'pending tick')
    # measured_dump.hpp: keep() with its writer named so the test can feed it.
    keep = function(measured, 'inline void keep(){', 'keep')
    exactly(keep, 'write(file);', 'keep writer')
    pieces['hr_keep.inc'] = keep.replace('write(file);', 'HR_KEEP_WRITE(file);')
    # game_startup.cpp: the travel's pending state, its application and the title pools.
    pieces['hr_pending_travel.inc'] = line_of(startup, 'struct PendingTravel {', 'pending travel')
    pieces['hr_apply_travel.inc'] = function(startup, 'void applyTravelLoadout(){', 'applyTravelLoadout')
    pieces['hr_set_travel.inc'] = line_of(startup, 'pendingTravel={', 'travel request')
    warp = function(startup, 'bool developerWarp(', 'developerWarp')
    pieces['hr_title_pools.inc'] = between(warp, 'auto& state=g_dComIfG_gameInfo.play;',
                                           'state.setMsgObjectClass(messageObject);', 'title pools')
    # Stage names of the room table, for the one-draw rows.
    table = (RUNTIME / 'zone_table.inc').read_text()
    stages = sorted(set(re.findall(r'\{"([A-Z][A-Za-z0-9_]{1,7})",', table)))
    if 'F_SP117' not in stages or len(stages) < 40:
        fail(f'zone table: {len(stages)} stage names read')
    pieces['hr_stages.inc'] = ','.join(f'"{s}"' for s in stages + ['F_SP117x', 'F_SP11', ''])
    out.mkdir(parents=True, exist_ok=True)
    for name, text in pieces.items():
        (out / name).write_text('// Generated by Tools/3ds/test_harness_rows.py from the production sources. Do not edit.\n'
                                + text.rstrip('\n') + '\n')
    return pieces, len(stages)


# Planted mutants: (label, row, file, old text, new text). Each must make its row fail. A mutant of
# measured_dump.hpp is planted into a copy of the header beside the generated files (found first).
MUTANTS = (
    ('I-TEST-5', 'I-TEST-5', 'hr_one_draw_set.inc', '||!oneDrawStopRoom(status.stage,status.room)', '||true'),
    # P46's old rule: the room read only in begin() (a walk-in runs the gpu stage in the stop room).
    ('I-TEST-5-W', 'I-TEST-5', 'measured_dump.hpp', 'inline void leaveOutOneDraw(){', 'inline void leaveOutOneDraw(){return;'),
    ('I-TEST-6', 'I-TEST-6', 'hr_keep.inc', 'if(failed||written<0||std::size_t(written)+1>=space){++pendingRefused;return;}', ''),
    ('I-TEST-8', 'I-TEST-8', 'hr_warp_waited.inc', 'return seconds(svcGetSystemTick()-tour.zoneTick)>=150;',
     'return ++tour.waitFrames>=900;'),
    ('I-TEST-9', 'I-TEST-9', 'hr_apply_travel.inc', 'const auto travel=pendingTravel;pendingTravel={};', 'const auto travel=pendingTravel;'),
    ('I-TEST-10', 'I-TEST-10', 'hr_resume.inc', '&&!number(text,"room_retry=",0)&&!gpuStop)', '&&!number(text,"room_retry=",0))'),
    ('I-TEST-11', 'I-TEST-11', 'hr_title_pools.inc', 'state.setMsgExpHeap(message);', ''),
    ('I-TEST-13', 'I-TEST-13', 'hr_advance_carry.inc', 'tour.phaseFrame-length:0;', '0:0;'),
    # L31: the pad carries out of a target phase that stepTour then holds for its pictures.
    ('I-TEST-13-HOLD', 'I-TEST-13', 'hr_route_phase.inc',
     'if(phase==targetPhase&&targetHeld(caseRun.coverage.targetPictures+1,tour.phaseFrame))return;', ''),
    # L31: stepTour asks with this picture already counted, the pad without it (one picture apart).
    ('I-TEST-13-COUNT', 'I-TEST-13', 'hr_advance_target.inc', 'targetHeld(caseRun.coverage.targetPictures+1,from)',
     'targetHeld(caseRun.coverage.targetPictures,from)'),
    # P64: the case's start in logic ticks. No boundary inside a picture (the code before P64 in effect),
    # no tick sample pending, the boundary's count without its offset, the load counted in pictures, a
    # state begun inside a picture counted from 0, the start picture counted whole, arrival logged late.
    ('I-TEST-13-START-PAD', 'I-TEST-13-START', 'hr_pad_boundary.inc', 'if(caseTickPending&&offset)', 'if(false&&caseTickPending&&offset)'),
    ('I-TEST-13-START-PENDING', 'I-TEST-13-START', 'hr_tick_pending.inc', 'caseTickPending=true;', ''),
    ('I-TEST-13-START-COUNT', 'I-TEST-13-START', 'hr_case_clock.inc', 'const unsigned count=tour.waitFrames+next;',
     'const unsigned count=tour.waitFrames;'),
    ('I-TEST-13-START-LOAD', 'I-TEST-13-START', 'hr_load_settle.inc',
     '        tour.waitFrames+=harness.ticks?status.ticks:1u;\n        if(!caseClockTick(', '        ++tour.waitFrames;\n        if(!caseClockTick('),
    ('I-TEST-13-START-SETTLE', 'I-TEST-13-START', 'hr_enter_settle.inc', 'tour.waitFrames=0u-next;', 'tour.waitFrames=0;'),
    ('I-TEST-13-START-ROUTE', 'I-TEST-13-START', 'hr_start_route.inc', 'tour.phaseFrame=0u-next;', 'tour.phaseFrame=0;'),
    ('I-TEST-13-START-SHIFT', 'I-TEST-13-START', 'hr_step_tour.inc', 'run.ticks=status.ticks-tour.routeStart;', 'run.ticks=status.ticks;'),
    ('I-TEST-13-START-ARRIVAL', 'I-TEST-13-START', 'hr_case_clock.inc', 'if(tour.stableFrames==1)', 'if(tour.stableFrames==2)'),
    # L31b: stepTour counts the held ticks (the pad and the clock disagree), the event's first tick moves the clock,
    # no replay of an action slot cut by an event, an event that outlived the cap stays refused after it ends.
    ('I-TEST-20-COUNT', 'I-TEST-20', 'hr_advance_from.inc', 'status.ticks-caseRun.pictureHeld:1u', 'status.ticks:1u'),
    ('I-TEST-20-AFTER', 'I-TEST-20', 'hr_event_hold.inc', '||eventShown(after);', ';'),
    ('I-TEST-20-REPLAY', 'I-TEST-20', 'hr_event_hold.inc', 'rewind=tick%route::actionSlotTicks;tick-=rewind;', ''),
    ('I-TEST-20-SPENT', 'I-TEST-20', 'hr_event_hold.inc', 'if(!eventShown(after))run.holdSpent=false;', ''),
)


def build(test, include, out, flags):
    common = ['-std=c++20', '-Wall', '-Wextra', '-Werror', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1',
              '-I' + str(include), '-I' + str(SRC / 'extern/aurora/include'), '-I' + str(RUNTIME)]
    # host_runtime_stubs.cpp: runtime symbols measured_dump.hpp calls that the test does not stand in for itself.
    run = subprocess.run(['clang++', *common, *flags, str(test), str(ROOT / 'Tools/3ds/host_runtime_stubs.cpp'), '-o', str(out)],
                         capture_output=True, text=True)
    if run.returncode:
        print(run.stdout + run.stderr[-6000:])
        fail(f'compiling {test.name} failed')


def cxx_rows(work):
    extracted = work / 'extracted'
    pieces, stage_count = extract(extracted)
    test = NATIVE / 'tests/harness_rows_property_test.cpp'
    binary = work / 'harness-rows'
    build(test, extracted, binary, ['-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer'])
    env = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
    run = subprocess.run([str(binary)], capture_output=True, text=True, env=env, timeout=600)
    print(run.stdout, end='')
    if run.returncode:
        print(run.stderr[-4000:], end='')
        fail('the C++ properties failed on the shipped statements')
    summary = run.stdout.strip().splitlines()[-1]
    # Negative controls: each planted mutant fails its own row.
    controls = []
    for label, row, name, old, new in MUTANTS:
        mutant = work / f'mutant-{label}'
        shutil.copytree(extracted, mutant, dirs_exist_ok=True)
        if not (mutant / name).is_file():
            shutil.copy(RUNTIME / name, mutant / name)
        text = (mutant / name).read_text()
        if text.count(old) != 1:
            fail(f'mutant {label}: {old!r} not found once in {name}')
        (mutant / name).write_text(text.replace(old, new))
        binary = work / f'harness-rows-{label}'
        build(test, mutant, binary, ['-O1', '-Wno-error', '-w'])  # a mutant may leave a variable unused
        result = subprocess.run([str(binary), row], capture_output=True, text=True, timeout=600)
        caught = result.returncode == 1 and f'COUNTEREXAMPLE {row} ' in result.stdout
        if not caught:
            print(result.stdout[-3000:] + result.stderr[-2000:])
            fail(f'negative control {label}: the planted mutant was not caught')
        controls.append(label)
    print(f'negative controls (C++): {len(controls)} of {len(MUTANTS)} planted mutants caught ({", ".join(controls)})')
    return summary, stage_count


# --------------------------------------------------------------------- I-TEST-7
def load(name):
    spec = importlib.util.spec_from_file_location(name, TOOLS / f'{name}.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def measure(kind, draws, indices, second_core='1', rested=0):
    return {'head': {'features': 'all'} if second_core is None else {'features': 'all', 'second_core': second_core},
            'label': {}, 'reference': kind == 'all', 'without': '' if kind in ('', 'all') else kind, 'rested': rested,
            'second_core': second_core, 'stages': {'processes': {'draws': draws, 'loop': 33.0, 'exec': 20.0}},
            'processes': [], 'sums': {}, 'named': [], 'parts': [],
            'gpu_owners': [], 'gpu_sum': {'indices': indices, 'ms': 10.0}, 'gpu_phases': [], 'owned': {}, 'compare': []}


def row_test_7():
    mr = load('measure_report')
    failures, cases = [], 0
    rnd = random.Random(7)
    threshold = mr.SAME_VIEW
    if threshold != 0.10:
        failures.append(f'SAME_VIEW is {threshold}, the row says 10 %')

    def oracle(a, b):
        return abs(a - b) <= 0.10 * max(a, b, 1)

    for seed in range(1, 20001):
        rnd.seed(seed)
        base = rnd.choice([rnd.randint(0, 5), rnd.randint(50, 400), rnd.randint(1000, 200000)])
        # Around the boundary: 9 %, 10 %, 11 % apart, exact and random.
        spread = rnd.choice([0.09, 0.0999, 0.10, 0.1001, 0.11, rnd.uniform(0, 0.3)])
        other = base * (1 + spread) if rnd.random() < 0.5 else base / (1 + spread)
        other = round(other) if rnd.random() < 0.7 else other
        pair = (base, other) if rnd.random() < 0.5 else (other, base)
        draws_close, ind = rnd.random() < 0.5, rnd.randint(1000, 90000)
        around = [measure('', pair[0], ind), measure('', pair[1], ind if draws_close else ind)]
        got = mr.same_view(around)
        want = oracle(*pair)
        cases += 1
        if got != want:
            failures.append(f'same_view draws {pair[0]} {pair[1]}: {got}, expected {want} seed={seed}')
        # The same on indices with draws equal.
        around = [measure('', 100, pair[0]), measure('', 100, pair[1])]
        if mr.same_view(around) != oracle(*pair):
            failures.append(f'same_view indices {pair[0]} {pair[1]} seed={seed}')
        # comparisons(): a changed measurement between those two is compared exactly when they agree,
        # and counted in `moved` otherwise; a missing second_core= is read as unknown, not as one core.
        core = rnd.choice(['1', '0', None])
        series = [measure('', 100, pair[0], core), measure('shadow', 95, 1000, core), measure('', 100, pair[1], core)]
        moved = []
        compared = mr.comparisons(series, moved)
        if bool(compared) != oracle(*pair) or bool(moved) == oracle(*pair):
            failures.append(f'comparisons with neighbours {pair[0]} {pair[1]}: compared={len(compared)} moved={len(moved)} seed={seed}')
        with contextlib.redirect_stdout(io.StringIO()) as printed:
            mr.report_series(series, {}, 'zone')
        alone = 'SECOND CORE OFF' in printed.getvalue()
        if alone != (core == '0'):
            failures.append(f'report_series second_core={core!r}: SECOND CORE OFF printed={alone} seed={seed}')
    # The suggested 9 % and 11 % cases. The rule measures the difference against the larger value:
    # 100 and 111 differ by 9.9 % of 111 and are compared; 100 and 112 (10.7 %) are left out.
    for a, b, want in ((100, 109, True), (100, 111, True), (100, 112, False), (1000, 1100, True), (1000, 1111, True),
                       (1000, 1112, False), (0, 0, True), (0, 1, False)):
        if mr.same_view([measure('', a, 5000), measure('', b, 5000)]) != want:
            failures.append(f'same_view {a} {b} expected {want}')
        cases += 1
    # Every measurement writes second_core= unconditionally (measured_dump.hpp write()).
    measured = (RUNTIME / 'measured_dump.hpp').read_text()
    write = function(measured, 'inline void write(std::FILE* file){', 'write')
    first = write.split('\n')[1:4]
    if first[0].strip() != 'if(!state.have)return;' or 'second_core=%d' not in first[2] or 'std::fprintf(file,"\\n[measure]' not in first[2]:
        failures.append('measured_dump.hpp write(): second_core= is no longer in the unconditional [measure] header')
    for line in failures[:10]:
        print('COUNTEREXAMPLE I-TEST-7', line)
    # Negative control: a 5 % threshold breaks the 9 % case.
    saved = mr.SAME_VIEW
    mr.SAME_VIEW = 0.05
    caught = not mr.same_view([measure('', 100, 5000), measure('', 109, 5000)])
    mr.SAME_VIEW = saved
    if not caught:
        failures.append('negative control: a 5 % threshold was not caught')
    print(f'I-TEST-7 measure_report: {cases} neighbour pairs (fixed seeds 1-20000, boundary 9/10/11/12 % and 0/1 draws), '
          f'second_core 1/0/missing, {len(failures)} counterexamples; negative control (5 % threshold) caught')
    return len(failures), cases


# --------------------------------------------------------------------- I-TEST-3
GPU_TARGET_LINE = '        if(status.eventRunning)++tour.eventPictures;'
GPU_TARGET_PATCH = '''        if(tour.state==tourRun && (tour.phase==1||tour.phase==targetPhase)){
            const char* name=tour.phase==1?"camera":"target";
            if(tour.phaseFrame==30){dusk::native::platformSetGpuDiagnostics(false,true);flagNextFrameTelemetry(telemetryDiagnosticFrame);}
            if(tour.phaseFrame==31){dusk::native::requestGpuListCapture(FT_OUTPUT,name,status.stage,status.room);flagNextFrameTelemetry(telemetryDiagnosticFrame);}
            if(tour.phaseFrame==36){dusk::native::platformSetGpuDiagnostics(false,false);flagNextFrameTelemetry(telemetryDiagnosticFrame);}
        }
'''


def row_test_3(work):
    gate = TOOLS / 'check_protocol_capture.py'
    shipped = subprocess.run([sys.executable, '-I', str(gate), str(SRC)], capture_output=True, text=True)
    if shipped.returncode:
        print(shipped.stdout + shipped.stderr)
        return 1, 'the gate refuses the tree itself'
    # Negative control: the workspace after Build/forge-test/scripts/gpu-target.py (its edit, verbatim).
    copy = work / 'workspace-gpu-target/Source'
    shutil.copytree(SRC / 'platforms/3ds/runtime', copy / 'platforms/3ds/runtime')
    console = copy / 'platforms/3ds/runtime/dev_console.cpp'
    text = console.read_text()
    if text.count(GPU_TARGET_LINE + '\n') != 1:
        return 1, 'gpu-target.py anchor line missing (the mutant cannot be planted)'
    console.write_text('#include "gpu_list_capture.hpp"\n#include "gpu_sync.hpp"\n' +
                       text.replace(GPU_TARGET_LINE + '\n', GPU_TARGET_PATCH + GPU_TARGET_LINE + '\n'))
    mutant = subprocess.run([sys.executable, '-I', str(gate), str(copy)], capture_output=True, text=True)
    if mutant.returncode != 1 or 'gpu-target' not in mutant.stdout:
        print(mutant.stdout + mutant.stderr)
        return 1, 'the gate accepted the gpu-target.py workspace'
    print(f'I-TEST-3 protocol capture gate: tree -> {shipped.stdout.strip().splitlines()[-1]}; '
          f'gpu-target.py workspace -> refused ({mutant.stdout.strip().splitlines()[-1]})')
    return 0, None


# --------------------------------------------------------------------- I-TEST-11 (source part)
def row_test_11_sources():
    problems = []
    startup = (RUNTIME / 'game_startup.cpp').read_text()
    warp = function(startup, 'bool developerWarp(', 'developerWarp')
    # The four pools of the title scene (a play scene that owns them) are kept around itemDataInit, only
    # when the travel starts from a scene other than PLAY (the title, the name scene, the menu scene).
    order = ['if(other){', 'if(!fopScnM_ChangeReq(other,fpcNm_PLAY_SCENE_e,0,5))return false;',
             'auto& state=g_dComIfG_gameInfo.play;', 'dComIfGp_itemDataInit();',
             'state.setMsgObjectClass(messageObject);', '}else dComIfGp_setNextStage(stage,point,room,layer);']
    at = 0
    for needle in order:
        where = warp.find(needle, at)
        if where < 0:
            problems.append(f'developerWarp: {needle!r} missing or out of order')
            break
        at = where
    if warp.count('dComIfGp_itemDataInit()') != 1:
        problems.append('developerWarp: dComIfGp_itemDataInit() is called more than once')
    # START+SELECT in the title reaches the test through the same travel (no other path clears the pools).
    for name in ('dComIfGp_itemDataInit()',):
        sites = [p.relative_to(SRC).as_posix() for p in (SRC / 'platforms/3ds').rglob('*.cpp')
                 if not p.name.startswith('.') and name in p.read_text() and 'platforms/3ds/tests/' not in p.as_posix()]
        if sites != ['platforms/3ds/runtime/game_startup.cpp']:
            problems.append(f'{name} is called from {sites} in the 3DS platform code')
    # The cadence gate counts a tour only with result=complete (analyze_cadence.py).
    cadence = (TOOLS / 'analyze_cadence.py').read_text()
    if "info.get('result') != 'complete'" not in cadence or "issues.append('full benchmark completion missing')" not in cadence:
        problems.append("analyze_cadence.py no longer refuses a tour without result=complete")
    console = (RUNTIME / 'dev_console.cpp').read_text()
    if 'std::fprintf(out,"result=%s\\nzones_finished=%u\\nfailures=%u\\nelapsed_seconds=%llu\\n",why,' not in console:
        problems.append('dev_console.cpp endTour no longer writes result= to tour.txt')
    if console.count('endTour("complete")') < 2:
        problems.append('dev_console.cpp: the complete result is not written where the itinerary ends')
    for line in problems:
        print('COUNTEREXAMPLE I-TEST-11', line, 'seed=0')
    print(f'I-TEST-11 sources: developerWarp keeps the title pools (order of {len(order)} statements), '
          f'analyze_cadence requires result=complete: {len(problems)} counterexamples')
    return len(problems)


# --------------------------------------------------------------------- I-TEST-8 (the warp branches)
def row_test_8_sources():
    """Both warp states (room case and story step) give up only through warpWaitedTooLong, and the zone's
    clock starts wherever the test enters the warp state."""
    console = (RUNTIME / 'dev_console.cpp').read_text()
    problems = []
    branch = '            ++tour.waitFrames;\n            if(warpWaitedTooLong())restartAfterStuckZone("warp-refused");\n'
    story = '            ++tour.waitFrames; // the virtual pad presses A by these, to pass the logos\n            if(warpWaitedTooLong())restartAfterStuckZone("warp-refused");\n'
    if console.count(branch) != 1 or console.count(story) != 1:
        problems.append('the two refused-warp branches are not the judged ones')
    if console.count('warpWaitedTooLong()') != 3:
        problems.append(f'warpWaitedTooLong() appears {console.count("warpWaitedTooLong()")} times (definition + 2 branches)')
    for m in re.finditer(r'tour\.state=tourWarp;', console):
        line = console[console.rfind('\n', 0, m.start()) + 1:console.find('\n', m.start())]
        if 'tour.zoneTick=svcGetSystemTick();' not in line and 'endTour(' not in line:
            problems.append(f'the warp state is entered without starting the zone clock: {line.strip()[:100]}')
    # The load after an accepted warp is bounded in seconds as well.
    if console.count('seconds(svcGetSystemTick()-tour.zoneTick)>=150)') != 2:
        problems.append('the load timeout is not in seconds in both the room and the story load')
    for line in problems:
        print('COUNTEREXAMPLE I-TEST-8', line, 'seed=0')
    print(f'I-TEST-8 sources: 2 refused-warp branches, the zone clock set at every entry to the warp state, load bound in '
          f'seconds: {len(problems)} counterexamples')
    return len(problems)


# --------------------------------------------------------------------- I-TEST-9 (call sites)
def enclosing(text, at):
    """Name of the function (a line at column 0 that opens a body) that contains position at."""
    heads = [m for m in re.finditer(r'^[A-Za-z][^\n;]*?\b(\w+)\([^\n;]*\)\s*\{', text, re.M) if m.start() < at]
    return heads[-1].group(1) if heads else None


def row_test_9_sources():
    problems = []
    calls = []
    for path in sorted((SRC).rglob('*')):
        if (path.suffix not in ('.cpp', '.hpp', '.h', '.inc') or 'platforms/3ds/tests/' in path.as_posix() or not path.is_file()
                or path.name.startswith('.')):
            continue
        text = path.read_text(errors='replace')
        for m in re.finditer(r'\bapplyTravelLoadout\(', text):
            calls.append((path.relative_to(SRC).as_posix(), enclosing(text, m.start())))
    want = [('platforms/3ds/runtime/game_startup.cpp', None), ('platforms/3ds/runtime/game_startup.hpp', None),
            ('src/d/d_s_play.cpp', 'phase_00')]
    got = sorted((f, fn if f == 'src/d/d_s_play.cpp' else None) for f, fn in calls)
    if got != want:
        problems.append(f'applyTravelLoadout sites {got}, want the definition, the declaration and d_s_play.cpp phase_00')
    play = (SRC / 'src/d/d_s_play.cpp').read_text()
    phase = play[play.index('static int phase_00(dScnPly_c* i_this) {'):]
    phase = phase[:phase.index('if (!i_this->resetGame()) {')]
    if ('if (fpcM_GetName(i_this) == fpcNm_PLAY_SCENE_e) {\n        dusk::native::applyTravelLoadout();' not in phase
            or phase.count('\n    ') > 6):
        problems.append('d_s_play.cpp phase_00 no longer starts with the PLAY_SCENE travel loadout')
    startup = (RUNTIME / 'game_startup.cpp').read_text()
    allowed = {'applyTravelLoadout', 'applyBootStageLoadout'}
    for name in (r'\bdeveloperLoadout\(', r'\bstoryCheckpoint\(', r'\bdComIfGs_init\(\)'):
        for m in re.finditer(name, startup):
            line = startup[startup.rfind('\n', 0, m.start()) + 1:startup.find('\n', m.start())]
            if line.startswith(('void developerLoadout(', 'void storyCheckpoint(')):
                continue
            owner = enclosing(startup, m.start())
            if owner not in allowed:
                problems.append(f'game_startup.cpp: {m.group(0)} called from {owner}, not at the next play scene')
    others = [p.relative_to(SRC).as_posix() for p in (SRC / 'platforms/3ds').rglob('*.cpp')
              if 'platforms/3ds/tests/' not in p.as_posix() and p.name != 'game_startup.cpp' and not p.name.startswith('.')
              and re.search(r'\b(developerLoadout|storyCheckpoint)\(', p.read_text(errors='replace'))]
    if others:
        problems.append(f'the travel loadout is applied from {others}')
    logo = (SRC / 'src/d/d_s_logo.cpp').read_text()
    if logo.count('dusk::native::applyBootStageLoadout();') != 1:
        problems.append('d_s_logo.cpp: the boot stage loadout is not called exactly once')
    for line in problems:
        print('COUNTEREXAMPLE I-TEST-9', line, 'seed=0')
    print(f'I-TEST-9 call sites: applyTravelLoadout only in d_s_play.cpp phase_00 (PLAY_SCENE); the save state is changed only by '
          f'applyTravelLoadout and the logo scene\'s boot loadout: {len(problems)} counterexamples')
    return len(problems)


# --------------------------------------------------------------------- I-TEST-13 (what the pad reads)
CASTLE_STEER = '    if(caseRun.haveTick)steerCastleStreetSurvey(caseRun.tick,phase,percent,circleX,circleY);'
CASTLE_STEER_OLD = '    steerCastleStreetSurvey(last,phase,percent,circleX,circleY);'  # Alpha 31 .. P26 (the KNOWN line)


def room_route_problems(room):
    """What the room route of devConsoleVirtualPad reads besides the route clock and the tick sample."""
    problems = []
    code = re.sub(r'//[^\n]*', '', room)  # comments may name the status
    reads = sorted(set(re.findall(r'[^\n]*\b(?:last|status)\b[^\n]*', code)))
    if reads:
        problems.append(f'the room route reads the picture status at {reads}')
    if room.count(CASTLE_STEER) != 1:
        problems.append('the castle-street survey steering is not called once with the tick sample (caseRun.tick)')
    return problems


def row_test_13_sources():
    """The room route's inputs come from the route clock and the tick's own sample (caseRun.tick): nothing in it
    reads the picture's status (`last`), which is the same for every tick of a picture. P49 moved the last
    reader, the castle-street survey steering, to the tick sample; the old call is the negative control."""
    console = (RUNTIME / 'dev_console.cpp').read_text()
    problems, known = [], 0
    for head in ('bool harnessMovement(', 'void targetPad(', 'bool applyRoomProbeMovement('):
        body = function(console, head, head)
        if re.search(r'\blast\.|\bstatus\.', body):
            problems.append(f'{head.strip("(")} reads the picture status')
    pad = console[console.index('void devConsoleVirtualPad('):]
    pad = pad[:pad.index('\n}\n')]
    room = pad[pad.index('    // Route time of this tick'):]
    problems += room_route_problems(room)
    # The tick overload reads the tick only (dev_console.hpp), and the sampler fills the fields it reads.
    header = (RUNTIME / 'dev_console.hpp').read_text()
    overload = function(header, 'inline void steerCastleStreetSurvey(const TourTick& tick,',
                        'castle-street steering from a tick')
    if re.search(r'\blast\b|\bstatus\b', overload) or 'tick.position' not in overload or 'tick.cameraYaw' not in overload:
        problems.append('the castle-street steering from a tick reads something other than the tick sample')
    startup = (RUNTIME / 'game_startup.cpp').read_text()
    sampler = function(startup, 'void sampleTourTick(){', 'sampleTourTick')
    for field in ('t.stage=', 't.room=', 't.point=', 't.nextStage=', 't.position[0]=', 't.cameraYaw='):
        if field not in sampler:
            problems.append(f'sampleTourTick does not set {field[:-1]} (the castle-street steering reads it)')
    # Negative control: the room route with the picture-status call (before P49) is refused.
    if not room_route_problems(room.replace(CASTLE_STEER, CASTLE_STEER_OLD)):
        problems.append('negative control: the picture-status castle-street call was not caught')
    # The picture loop hands the pad its tick index before each tick's input read, and 0 after the picture.
    startup = (RUNTIME / 'game_startup.cpp').read_text()
    loop = startup[startup.index('for(unsigned tick=0;tick<ticks;++tick){'):]
    tick_pad = loop.find('devConsolePadTick(tick, ')
    read_pad = loop.find('mDoCPd_c::read();')
    after = loop.find('devConsolePadTick(0);')
    execute = loop.find('fapGm_Execute();')
    if not (0 <= tick_pad < read_pad < execute < after):
        problems.append('the picture loop no longer sets the pad tick before each tick\'s input read')
    for line in problems:
        print('COUNTEREXAMPLE I-TEST-13', line, 'seed=0')
    print(f'I-TEST-13 pad sources: movement, target, probe and castle-street inputs read the tick sample only; {known} known, '
          f'{len(problems)} counterexamples; negative control (castle-street steering from the picture status) caught')
    return len(problems), known


# --------------------------------------------------------------------- I-TEST-13-START (sources)
BETWEEN_TICKS_REFUSED = ('abRestore(', 'coreIdleBegin(', 'directory(', 'std::fopen(', 'setFrameTelemetryTag(', 'features::')


def start_sources_problems(console, startup):
    """P64: the route may begin between two logic ticks inside a picture, so what runs there (startRoute and
    beginCaseRun) does no SD work and switches nothing of the build's; the tick sample carries arrival as the
    picture's status reads it; the game loop samples the load's ticks."""
    problems = []
    for head in ('void startRoute(unsigned next){', 'void beginCaseRun(){'):
        body = function(console, head, head)
        code = re.sub(r'//[^\n]*', '', body)
        found = [name for name in BETWEEN_TICKS_REFUSED if name in code]
        if found:
            problems.append(f'{head.strip("{")} runs {found} between two logic ticks')
    if 'bool devConsoleWantsTourTicks(){return roomCaseActive()||caseClockActive();}' not in console:
        problems.append('the game loop no longer samples the ticks of the load and the settle (devConsoleWantsTourTicks)')
    sampler = function(startup, 'void sampleTourTick(){', 'sampleTourTick')
    status = startup[startup.index('                DevGameStatus status;\n'):]
    status = status[:status.index('status.transitionHeld=transitionHeld();') + 40]
    pairs = (('t.playerReady=dComIfGp_getPlayer(0)!=nullptr;', 'auto* player=dComIfGp_getPlayer(0);'),
             ('t.playScene=t.playerReady&&fpcM_SearchByName(fpcNm_PLAY_SCENE_e)!=nullptr;',
              'status.playScene=status.playerReady&&fpcM_SearchByName(fpcNm_PLAY_SCENE_e)!=nullptr;'),
             ('t.transitionHeld=transitionHeld();', 'status.transitionHeld=transitionHeld();'),
             ('t.nextStage=dComIfGp_isEnableNextStage();', 'status.stageChanging=dComIfGp_isEnableNextStage();'),
             ('t.room=dComIfGp_roomControl_getStayNo();', 'status.room=dComIfGp_roomControl_getStayNo();'),
             ('t.eventRunning=dComIfGp_event_runCheck();', None),
             ('t.logicTick=duskNativeLogicTick;', None))
    for tick, picture in pairs:
        if tick not in sampler:
            problems.append(f'sampleTourTick does not set {tick!r}')
        if picture and picture not in status:
            problems.append(f'the picture status no longer reads {picture!r} (the tick sample must read it the same way)')
    observe = function(startup, 'void observeTourPad(DevGameStatus& status, camera_class* camera) {', 'observeTourPad')
    if 'status.eventRunning = dComIfGp_event_runCheck();' not in observe:
        problems.append('the picture status reads the arrival event otherwise than the tick sample')
    return problems


def row_test_13_start_sources():
    console = (RUNTIME / 'dev_console.cpp').read_text()
    startup = (RUNTIME / 'game_startup.cpp').read_text()
    problems = start_sources_problems(console, startup)
    # Negative control: beginCaseRun as before P64 (abRestore and the idle counters' start in it).
    before = console.replace('void beginCaseRun(){\n', 'void beginCaseRun(){\n    abRestore();\n', 1)
    if before == console or not start_sources_problems(before, startup):
        problems.append('negative control: beginCaseRun with abRestore was not refused')
    for line in problems:
        print('COUNTEREXAMPLE I-TEST-13-START', line, 'seed=0')
    print(f'I-TEST-13-START sources: startRoute and beginCaseRun run between ticks without SD or a build switch, the tick sample '
          f'reads arrival as the picture status does: {len(problems)} counterexamples; negative control (beginCaseRun with abRestore) refused')
    return len(problems)


# --------------------------------------------------------------------- I-TEST-12
SPEED_LOG = {'off': 'Native game speed: one logic tick per picture (SD switch real-speed-off.txt)\n',
             'real': 'Native game speed: 30 logic ticks per second of real time, up to 4 per picture\n', None: None}


def row_test_12(work):
    """forge_views_diff.py compares the view pictures of two runs only when both ran one logic tick a picture
    (real-speed-off.txt): every pair of run kinds below, by its exit status and per-view status; with
    --real-speed it compares and marks every view. Negative control: the comparison without the speed check
    (before P47) accepts the real-speed pair."""
    import forge_fixture as ff
    import forge_views_diff as fv
    # kind: (ticks per picture of the run, its log line, the column kept)
    kinds = {'one-tick': (1, None, True), 'real': (2, None, True), 'log-off': (1, 'off', True), 'log-real': (1, 'real', True),
             'log-off-2': (2, 'off', True), 'unknown': (1, None, False), 'mixed': ([1, 1, 2], None, True)}
    valid = {'one-tick', 'log-off'}
    runs = {}
    for name, (ticks, log, keep) in kinds.items():
        folder = work / 'speed' / name
        ff.make_run(folder, [{'phase': 'still', 'count': 520, 'ms': 40.0, 'ticks': ticks}], views=True)
        for view in range(4):
            ff.write_bmp(folder / f'view-{view}.bmp', 8, 4, lambda x, y, v=view: (10 * v, 20, 30))
        if SPEED_LOG[log]:
            (folder / 'log.txt').write_text('Native entry: Citro3D ready\n' + SPEED_LOG[log])
        if not keep:
            frames = folder / 'play-frames.csv'
            lines = frames.read_text().splitlines()
            at = lines[0].split(',').index('ticks')
            frames.write_text('\n'.join(','.join(c for i, c in enumerate(line.split(',')) if i != at) for line in lines) + '\n')
        runs[name] = folder
    problems, pairs = [], 0
    quiet = contextlib.redirect_stdout(io.StringIO())
    for a in kinds:
        for b in kinds:
            pairs += 1
            want = a in valid and b in valid
            result = fv.compare_run_views(fc_run(runs[a]), fc_run(runs[b]))
            statuses = {v['status'] for v in result}
            with quiet:
                code = fv.main([str(runs[a]), str(runs[b])])
                forced_code = fv.main([str(runs[a]), str(runs[b]), '--real-speed'])
            forced = fv.compare_run_views(fc_run(runs[a]), fc_run(runs[b]), allow_real_speed=True)
            if len(result) != 4 or statuses != ({'compared'} if want else {'refused'}) or code != (0 if want else 3):
                problems.append(f'{a} against {b}: views {sorted(statuses)}, exit {code} (want '
                                f'{"compared, 0" if want else "refused, 3"})')
            elif not want and not all('real-speed-off.txt' in v['reason'] for v in result):
                problems.append(f'{a} against {b}: the refusal does not name real-speed-off.txt')
            if forced_code != 0 or any(v['status'] != 'compared' or ('remark' in v) == want for v in forced):
                problems.append(f'{a} against {b} with --real-speed: exit {forced_code}, remarks '
                                f'{[("remark" in v) for v in forced]} (want {not want})')
    for line in problems[:10]:
        print('COUNTEREXAMPLE I-TEST-12', line, 'seed=0')
    # Negative control: the comparison before P47 (no speed check) accepts a real-speed pair.
    old = fv.compare_run_views(fc_run(runs['real']), fc_run(runs['real']), speed_check=False)
    caught = bool(old) and all(v['status'] == 'compared' for v in old)
    if not caught:
        problems.append('negative control: without the speed check the real-speed pair was not compared')
        print('COUNTEREXAMPLE I-TEST-12 negative control: without the speed check the real-speed pair was not compared seed=0')
    print(f'I-TEST-12 pixel A/B rule: forge_views_diff.py over {pairs} run pairs ({len(kinds)} kinds: one tick, 2 ticks, '
          f'log real-speed-off / real speed, mixed, unknown): {len(problems)} counterexamples; negative control '
          f'(no speed check) compares the real-speed pair; no tool in the tree runs the emulator A/B')
    return len(problems), pairs


def fc_run(folder):
    import forge_common as fc
    return fc.Run(folder)


# --------------------------------------------------------------------- I-TEST-17
def rsync_sync(source, target, flags):
    subprocess.run(['rsync', *flags, f'{source}/', f'{target}/'], check=True, capture_output=True)


def row_test_17(work, seeds=40):
    """The workspace copy of build.sh (rsync -rlc): after switching experiments every source whose
    content changed is newer than the object compiled from the previous experiment, whatever the
    repository's own times (git checkout, stash, worktrees). With -a (times kept) it is not."""
    if not shutil.which('rsync'):
        print('I-TEST-17 rsync: not installed here, skipped')
        return 0, 0, 0
    failures = known_a = 0
    files = 0
    for seed in range(1, seeds + 1):
        rnd = random.Random(seed)
        for flags, expect in ((['-rlc', '--delete'], True), (['-a', '--delete'], False)):
            base = work / f'rsync-{seed}-{flags[0]}'
            repo, ws, obj = base / 'repo', base / 'ws', base / 'obj'
            for d in (repo, ws, obj):
                d.mkdir(parents=True)
            names = [f'f{i}.cpp' for i in range(rnd.randint(3, 12))]
            old = 1_700_000_000
            for name in names:
                (repo / name).write_text(f'// experiment A {rnd.random()}\n' * rnd.randint(1, 4))
                os.utime(repo / name, (old, old))
            rsync_sync(repo, ws, flags)
            # Build experiment A a while ago: the workspace copy is older than its objects, which are
            # older than now (the next copy happens after the build).
            copied, built = time.time() - 200, time.time() - 100
            for name in names:
                os.utime(ws / name, (copied, copied))
                (obj / (name + '.o')).write_text('object')
                os.utime(obj / (name + '.o'), (built, built))
            # Experiment B: some files change content; the repository gives them times older than the objects
            # (a checkout of an older commit or a stash keeps the editor's time), some keep their size.
            changed = set(rnd.sample(names, rnd.randint(1, len(names))))
            for name in changed:
                text = (repo / name).read_text()
                new = text.replace('experiment A', 'experiment B') if rnd.random() < 0.5 else text + '// B\n'
                (repo / name).write_text(new)
                when = old + rnd.randint(0, 5)
                os.utime(repo / name, (when, when))
            rsync_sync(repo, ws, flags)
            files += len(names)
            stale = [n for n in changed if (ws / n).stat().st_mtime <= (obj / (n + '.o')).stat().st_mtime]
            contents = [n for n in names if (ws / n).read_text() != (repo / n).read_text()]
            if contents and expect:
                failures += 1
                print(f'COUNTEREXAMPLE I-TEST-17 rsync {flags[0]} left old content in {contents[:3]} seed={seed}')
            if expect and stale:
                failures += 1
                print(f'COUNTEREXAMPLE I-TEST-17 rsync -rlc left {len(stale)} changed sources older than their objects '
                      f'({stale[:3]}) seed={seed}')
            if not expect and (stale or contents):
                known_a += 1
            shutil.rmtree(base)
    if known_a == 0:
        failures += 1
        print('COUNTEREXAMPLE I-TEST-17 negative control: rsync -a never left a changed source stale (old content or older than its object) seed=0')
    print(f'I-TEST-17 workspace copy: {seeds} experiment switches, {files} files: rsync -rlc {failures} counterexamples; '
          f'negative control rsync -a stale (old content or older than its object) in {known_a} of {seeds}')
    return failures, seeds, known_a


def build_sh_rule(path):
    """The copy rule of a protocol build.sh: Source/ is copied by checksum with fresh times, never with -a or -t."""
    text = Path(path).read_text()
    lines = [l.strip() for l in text.splitlines() if l.strip().startswith('rsync') and 'Source/' in l]
    problems = []
    if not lines:
        problems.append('no rsync of Source/')
    for line in lines:
        words = line.split()
        flags = ''.join(w[1:] for w in words if w.startswith('-') and not w.startswith('--'))
        if 'a' in flags or 't' in flags or 'c' not in flags or any(w in ('--times', '--archive') for w in words):
            problems.append(f'copies Source/ with {line!r}')
    return problems


def row_test_17_static(work):
    good = work / 'build-good.sh'
    bad = work / 'build-bad.sh'
    good.write_text('rsync -rlc --delete Source/ "$w/Source/"\n')
    bad.write_text('rsync -a --delete Source/ "$w/Source/"\n')
    if build_sh_rule(good) or not build_sh_rule(bad):
        return 1, []
    checked = []
    # The protocol's own build scripts when this checkout sits in the project folder (not in CI).
    project = ROOT
    for _ in range(4):
        if (project / 'Build/forge-test/scripts/build.sh').is_file():
            break
        project = project.parent
    for candidate in (project / 'Build/forge-test/scripts/build.sh', project / 'Build/batch-1203/harness/forge-test/build.sh'):
        if candidate.is_file():
            problems = build_sh_rule(candidate)
            for p in problems:
                print(f'COUNTEREXAMPLE I-TEST-17 {candidate}: {p} seed=0')
            checked.append((candidate, len(problems)))
            if problems:
                return 1, checked
    return 0, checked


# --------------------------------------------------------------------- main
def main():
    with tempfile.TemporaryDirectory(prefix='harness-rows-') as temp:
        work = Path(temp)
        cxx_summary, stage_count = cxx_rows(work)
        failures = 0
        f7, cases7 = row_test_7()
        failures += f7
        f3, why = row_test_3(work)
        if f3:
            print(f'COUNTEREXAMPLE I-TEST-3 {why} seed=0')
        failures += f3
        failures += row_test_11_sources()
        failures += row_test_8_sources()
        failures += row_test_9_sources()
        f13, known13 = row_test_13_sources()
        failures += f13
        failures += row_test_13_start_sources()
        f12, pairs12 = row_test_12(work)
        failures += f12
        f17, seeds17, stale_a = row_test_17(work)
        failures += f17
        f17s, checked = row_test_17_static(work)
        failures += f17s
        print('I-TEST-17 build.sh copy rule: ' + (', '.join(f'{p.name} in {p.parent.name}: {n} problems' for p, n in checked)
                                                   if checked else 'no protocol build.sh beside this checkout (CI)'))
    print(f'harness rows: C++ [{cxx_summary}]; I-TEST-7 {cases7} pairs; I-TEST-3 gate + gpu-target mutant; '
          f'I-TEST-8 branches; I-TEST-9 call sites; I-TEST-11 sources; I-TEST-12 {pairs12} pairs; I-TEST-13 pad sources {known13} known; I-TEST-17 {seeds17} switches (rsync -a stale {stale_a}); '
          f'{failures} counterexamples')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
