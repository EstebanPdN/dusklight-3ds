// Emit a trace for the host reader test, including a cross-step, two-second stall.
#include "tour_cadence.hpp"
#include "frame_telemetry.hpp"
#include "clock.hpp"
#include "tour_load_cost.hpp"
#include <cstdarg>
#include <cstdio>
using namespace dusk::native;

extern "C" void OSReport(const char* format, ...) {
    va_list args;
    va_start(args,format);
    std::vprintf(format,args);
    va_end(args);
}
int main(int argc,char** argv){
    if(argc!=2)return 1;
    FrameTelemetryInput sample{};
    sample.stage="F_SP104";sample.room=1;sample.submitTick=123;
    beginTourCadence(argv[1],1,sample.submitTick);
    for(unsigned n=0;n<1025;++n){
        ++sample.frame;sample.submitTick+=nativeTickFrequency/28;
        recordTourCadence(sample,1,0);
    }
    // Work done after the last picture (including checkpoint I/O) belongs
    // to the next interval even when the step changes halfway through it.
    beginTourCadence(argv[1],2,sample.submitTick+nativeTickFrequency);
    ++sample.frame;sample.submitTick+=2*nativeTickFrequency;
    sample.demoFrame=123;sample.sceneFlags=3;
    sample.playerProc=0x101;sample.equippedItem=0x102;sample.abilityTicks=2;
    recordTourCadence(sample,255,1);
    if(!endTourCadence())return 1;
    beginTourCadence(argv[1],3,sample.submitTick);
    ++sample.frame;sample.submitTick+=2*nativeTickFrequency;
    recordTourCadence(sample,8,0);
    if(!saveInterruptedTourCadence() || tourCadenceActive())return 1;
    beginTourCadence(argv[1],4,sample.submitTick);
    ++sample.frame;sample.submitTick+=nativeTickFrequency/30;
    recordTourCadence(sample,1,0);
    if(!endTourCadence())return 1;
    beginTourCadence(argv[1],97,sample.submitTick);
    sample.sceneFlags=0;
    sample.frame=2000;sample.submitTick+=nativeTickFrequency;
    sample.loopTicks=nativeTickFrequency/2;sample.executionTicks=nativeTickFrequency/4;
    itemRenderJoinTicks=nativeTickFrequency/8;
    recordTourCadence(sample,5,0);
    ++sample.frame;sample.submitTick+=2*nativeTickFrequency;
    recordTourCadence(sample,5,1);
    return endTourCadence()?0:1;
}
