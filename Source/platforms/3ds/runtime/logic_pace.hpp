#pragma once
// The pace of the original logic on the native loop (game_startup.cpp).
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace dusk::native {

// The original logic runs 30 ticks per second of real time, whatever the
// picture rate. A picture that took longer than one tick is followed by the
// ticks it owes (at most maxTicks per picture, so pictures never fall below
// about a quarter of the logic rate); a stall of more than staleTicks
// (loading, a dump, the HOME menu) is not caught up. Alpha 0 ran one tick per
// picture: at the console's ~14 pictures per second the whole game, its
// cutscene cameras included, ran at 47 % of its speed.
//
// tick-pace.txt (SD, read at start) changes that, words separated by spaces:
// - fixed=N (1-4): every picture carries exactly N ticks, whatever its time.
//   For comparisons only: two runs with the same input then run the same
//   ticks, drawn and undrawn, picture for picture (the game's speed follows
//   the picture rate, as with real-speed-off.txt).
// - cap=N (1-4) debt=M: at most N ticks per picture; ticks owed beyond that
//   wait for the next pictures, and when M pictures in a row could not pay
//   them they are dropped (the game's clock falls behind real time by them).
//   Without the file: cap=4 and the debt waits until it exceeds staleTicks.
struct LogicPace {
    static constexpr unsigned maxTicks=4,staleTicks=8;
    std::uint64_t frequency{};  // clock ticks per second
    std::uint64_t period{},clock{};bool anchored{};
    unsigned fixed{},cap{maxTicks},debtPictures{~0u},cappedRun{};
    // Census of the pictures since the last report.
    unsigned byTicks[maxTicks+1]{},capped{},dropped{};
    unsigned due(std::uint64_t now){
        if(fixed){byTicks[fixed]++;return fixed;}
        if(!period)period=frequency/30;
        if(!anchored||now<clock){clock=now-period;anchored=true;}
        std::uint64_t owed=(now-clock)/period;
        if(owed>staleTicks){clock=now-period;owed=1;}
        const unsigned ticks=owed<1?1:owed>cap?cap:unsigned(owed);
        // Running ahead of real time earns no credit for later pictures.
        clock+=ticks*period;if(clock>now)clock=now;
        if(owed>ticks){
            capped++;
            if(++cappedRun>debtPictures){
                const std::uint64_t left=(now-clock)/period;
                dropped+=unsigned(left);clock+=left*period;cappedRun=0;
            }
        }else cappedRun=0;
        byTicks[ticks]++;
        return ticks;
    }
    void reset(){anchored=false;cappedRun=0;}
    // One log line for the pictures since the last report, then a new count.
    template<class Print> void report(Print print){
        print("Native logic pace, last pictures: by ticks 1/2/3/4 %u/%u/%u/%u; capped %u, ticks dropped %u (cap %u%s)\n",
            byTicks[1],byTicks[2],byTicks[3],byTicks[4],capped,dropped,fixed?fixed:cap,fixed?" fixed":"");
        for(auto& n:byTicks)n=0;
        capped=dropped=0;
    }
};
// The words of tick-pace.txt ("fixed=N", "cap=N debt=M"); unknown words and
// values out of range are left out.
inline void parseLogicPace(const char* words,LogicPace& pace){
    unsigned value=0,debt=0;
    if(const char* at=std::strstr(words,"fixed=");at&&std::sscanf(at+6,"%u",&value)==1&&value>=1&&value<=LogicPace::maxTicks)
        pace.fixed=value;
    if(const char* at=std::strstr(words,"cap=");at&&std::sscanf(at+4,"%u",&value)==1&&value>=1&&value<=LogicPace::maxTicks)
        pace.cap=value;
    if(const char* at=std::strstr(words,"debt=");at&&std::sscanf(at+5,"%u",&debt)==1)pace.debtPictures=debt;
}

}  // namespace dusk::native
