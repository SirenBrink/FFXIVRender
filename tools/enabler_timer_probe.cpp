#include "xivrender/enabler_pacing.hpp"
#include <iostream>
#include <numeric>
#include <vector>
int main(){
    using Clock=std::chrono::steady_clock;
    HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    if(!timer)return 1;
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL);
    for(bool precise:{false,true}){
        std::vector<double> delays;
        for(unsigned i=0;i<160;++i){
            const auto deadline=Clock::now()+std::chrono::microseconds(3000+(i%4)*2000);
            if(precise)xivrender::fg::enabler_wait_until(timer,deadline);
            else{
                const auto us=std::chrono::duration<double,std::micro>(deadline-Clock::now()).count();
                LARGE_INTEGER due{};due.QuadPart=-static_cast<LONGLONG>(us*10);
                if(!SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE)||WaitForSingleObject(timer,1000)!=WAIT_OBJECT_0){CloseHandle(timer);return 1;}
            }
            delays.push_back(std::chrono::duration<double,std::milli>(Clock::now()-deadline).count());
        }
        std::sort(delays.begin(),delays.end());
        std::cout<<(precise?"precision":"sleep-only")<<" mean_ms="<<std::accumulate(delays.begin(),delays.end(),0.0)/delays.size()<<" median_ms="<<delays[delays.size()/2]<<" p95_ms="<<delays[delays.size()*95/100]<<" max_ms="<<delays.back()<<'\n';
        // Deadline accuracy varies with system load; report it, don't turn a
        // benchmark threshold into a claim of guaranteed display smoothness.
        if(precise&&delays.front()<-.05){CloseHandle(timer);return 1;}
    }
    CloseHandle(timer);return 0;
}
