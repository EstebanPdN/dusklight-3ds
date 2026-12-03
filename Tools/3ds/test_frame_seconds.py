#!/usr/bin/env python3
"""End-to-end host fixture for the production seconds writer and recovered reports."""
import csv
import subprocess
import tempfile
from pathlib import Path
from contextlib import redirect_stdout
from io import StringIO
from collections import defaultdict

from report_frame_seconds import CLOCK, Stats, main as report, seconds, tour_outcomes

RUNTIME = Path(__file__).resolve().parents[2] / 'Source/platforms/3ds/runtime'
FIXTURE = r'''
#include "bootstrap.hpp"
#include "clock.hpp"
#include "frame_telemetry.hpp"
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <thread>
#include <string_view>
// tour_cadence.cpp reports through OSReport; the host fixture discards it.
extern "C" void OSReport(const char*, ...) {}
using namespace dusk::native;
bool asyncWriter;
bool driveWorker;
bool dusk::native::kickNativeSdWriterAsync(){ if (driveWorker) { assert(writePendingZoneFrameCsv()); return true; } return asyncWriter; }
int main(int, char** argv) {
    asyncWriter=std::string_view(argv[1])=="async";
    driveWorker=std::string_view(argv[1])=="interrupt";
    initializeFrameTelemetry();
    FrameTelemetryInput s{};
    s.stage="A"; s.room=1; s.submitTick=10*nativeTickFrequency;
    auto record = [&](std::uint64_t delta) {
        s.frame++; s.loopTicks=1; s.submitTick+=delta;
        if (s.frame==1) s.loopTicks=delta;
        s.draws=7; s.paintTicks=123;
        recordFrameTelemetry(s);
    };
    setFrameTelemetryActivity("room-play",2);
    if (std::string_view(argv[1])=="overflow") {
        for(int i=0;i<320;++i){ s.room=i%2; record(1000); }
    } else {
        record(nativeTickFrequency/20); // largest tick count <= 50 ms
        record(nativeTickFrequency/20+1);
        record(nativeTickFrequency/2);
        setFrameTelemetryActivity("carga",3);
        s.stage="B"; s.room=2;
        flagNextFrameTelemetry(telemetryFullDump|telemetryCaptureWriter);
        record(2*nativeTickFrequency); // one picture, crosses second 1
        record(nativeTickFrequency/4);
        record(nativeTickFrequency/4);
        if (std::string_view(argv[1])=="interrupt") { record(nativeTickFrequency/8); std::_Exit(0); }
    }
    if (asyncWriter) {
        assert(std::filesystem::is_empty("sdmc:/3ds/DuskLight"));
        std::thread([]{ assert(writePendingZoneFrameCsv()); }).join();
    }
    assert(writeFrameTelemetry(true));
    if (asyncWriter) std::thread([]{ assert(writePendingZoneFrameCsv()); }).join();
    return 0;
}
'''


def main():
    with tempfile.TemporaryDirectory() as temp:
        tmp = Path(temp)
        fixture, exe = tmp/'writer.cpp', tmp/'writer'
        fixture.write_text(FIXTURE)
        subprocess.run(['c++','-std=c++20','-D__3DS__','-Wall','-Wextra','-Werror','-I',str(RUNTIME),
                        str(fixture),str(RUNTIME/'frame_telemetry.cpp'),str(RUNTIME/'tour_cadence.cpp'),
                        '-o',str(exe)],check=True)
        for mode in ('complete','async','interrupt','overflow'):
            cwd = tmp/mode
            sd = cwd/'sdmc:/3ds/DuskLight'
            sd.mkdir(parents=True)
            subprocess.run([exe,mode],cwd=cwd,check=True)
            path, = sd.glob('frame-seconds-*.csv')
            groups = defaultdict(Stats), defaultdict(Stats)
            output = StringIO()
            with redirect_stdout(output):
                seconds(path, groups, True)
            result = output.getvalue()
            if mode == 'overflow':
                assert '64 frames lost' in result
                continue
            a = groups[0]['A/1','no diagnostic mark']
            assert (a.frames,a.slow,a.worst) == (3,2,CLOCK//2)
            b = groups[0]['B/2','diagnostic']
            assert (b.frames,b.worst,b.ticks) == (1,2*CLOCK,2*CLOCK)
            assert '#4' in b.evidence and 's2' in b.evidence
            assert '| 1 | 0 | — | — | — | — |' in result
            assert a.costs['draws']==(21,3)
            with path.open() as f:
                rows = list(csv.DictReader(line for line in f if not line.startswith('#')))
            assert all(int(r['paint_ticks'])==int(r['frames'])*123 for r in rows)
            assert 'SD writer+dump' in str(groups[1].keys())
            if mode == 'interrupt':
                assert 'partial capture' in result and '6 frames saved' in result
                with path.open('a') as f:
                    f.write('3,B,2,incomplete')
                with redirect_stdout(output):
                    seconds(path, (defaultdict(Stats), defaultdict(Stats)))
                assert 'Unconfirmed tail' in output.getvalue()
            else:
                assert '6 frames saved' in result and '0 frames lost' in result
                clean = groups[0]['B/2','no diagnostic mark']
                assert clean.frames == 2 and clean.ticks == CLOCK//2
            if mode == 'complete':
                multi = tmp/'two-sessions'
                multi.mkdir()
                for stamp in (1, 2):
                    (multi/f'frame-seconds-{stamp}-0.csv').write_bytes(path.read_bytes())
                tour = multi/'tour/011'
                tour.mkdir(parents=True)
                (tour/'tour.txt').write_text('build=alpha31-r17-mud\nzones=399\n')
                (tour/'summary.csv').write_text('zone,status\n1,pass\n')
                comparison = StringIO()
                with redirect_stdout(comparison):
                    report(multi, True)
                text = comparison.getvalue()
                assert text.count('## Situations\n') == 2
                assert text.count('| A/1 | no diagnostic mark | threshold exceeded | 0.600 | 3 |') == 2
                assert 'Tour 011 · alpha31-r17-mud' in text and '1 of 399 cases with receipt' in text
                # A same-stage reload can remove Link before the recorded room number changes.
                receipts = []
                for case, (status, final_room, life) in enumerate([
                        ('ok', '10', '-1'), ('ok', '-1', '-1'), ('ok', '11', '12'),
                        ('ok', '10', '12'), ('moved', '10', '12')], 82):
                    folder = tour/f'{case:03}-D_MN08-r10-h'
                    folder.mkdir()
                    (folder/'report.txt').write_text(f'final_stage=D_MN08\nfinal_room={final_room}\nlife_at_end={life}\n')
                    receipts.append(dict(zone=case, stage='D_MN08', room='10', form='human', status=status))
                outcomes = StringIO()
                with redirect_stdout(outcomes):
                    tour_outcomes(tour, {'mode':'everything', 'failures':'0'}, receipts)
                audit = outcomes.getvalue()
                assert 'incompatible ending: 4.' in audit and audit.count('no player or no room') == 2
                assert 'ended in D_MN08/11' in audit and '86 D_MN08/10 (moved)' in audit
                assert '85 D_MN08' not in audit
    print('Frame seconds: weighted intervals, strict threshold, multi-second stall, context, checkpoints and losses OK')


if __name__ == '__main__':
    main()
