#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <Windows.h>
namespace xivrender::fg {
class EnablerCadence {
    std::array<double,8> samples{};
    unsigned count=0,index=0;
    double estimate=16.67;
public:
    double update(double source_ms,bool reset){
        // A reset interval includes resize/context creation, not steady render
        // work. Keep the last estimate, discard its samples and re-learn from
        // the next ordinary frame instead of spreading the setup stall.
        if(reset){count=index=0;return estimate;}
        // Pause/startup discontinuities must not slow the next several groups.
        if(!std::isfinite(source_ms)||source_ms>100||source_ms<=0)return estimate;
        samples[index]=std::clamp(source_ms,1.0,100.0);
        index=(index+1)%unsigned(samples.size());count=std::min(count+1,unsigned(samples.size()));
        auto ordered=samples;std::sort(ordered.begin(),ordered.begin()+count);
        const unsigned trim=count>=5?1u:0u;double total=0;
        for(unsigned i=trim;i<count-trim;++i)total+=ordered[i];
        estimate=total/(count-2*trim);return estimate;
    }
};
inline void enabler_wait_until(HANDLE timer,std::chrono::steady_clock::time_point deadline){
    // Sleep for the bulk of the interval, then use a bounded sub-millisecond
    // precision tail. Sleeping all the way to the deadline compounds Windows
    // timer overshoot once per generated frame.
    for(;;){
        const auto us=std::chrono::duration<double,std::micro>(deadline-std::chrono::steady_clock::now()).count();
        if(us<=0)return;
        if(us<=500){do{YieldProcessor();}while(std::chrono::steady_clock::now()<deadline);return;}
        LARGE_INTEGER due{};due.QuadPart=-std::max<LONGLONG>(1,static_cast<LONGLONG>((us-500)*10));
        if(!SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE)||WaitForSingleObject(timer,1000)!=WAIT_OBJECT_0)Sleep(1);
    }
}
}
