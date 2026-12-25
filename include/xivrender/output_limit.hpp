#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <Windows.h>
namespace xivrender::fg {
inline float vrr_output_cap(float hz){return std::isfinite(hz)&&hz>=30?std::floor((1000.f/(1000.f/hz+.3f))*10.f)/10.f:0.f;}
class OutputLimit {
    std::mutex mutex, waiter;
    std::condition_variable changed;
    HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    HANDLE changed_event=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    float fps=0;
    unsigned revision=0;
    std::chrono::steady_clock::time_point last{};
public:
    ~OutputLimit(){if(timer)CloseHandle(timer);if(changed_event)CloseHandle(changed_event);}
    void configure(float limit,bool preserve_deadline=false){
        std::lock_guard lock(mutex);
        limit=std::isfinite(limit)&&limit>0?std::clamp(limit,preserve_deadline?1.f:30.f,1000.f):0;
        if(fps==limit)return;
        fps=limit;
        if(preserve_deadline)return;
        last={};++revision;changed.notify_all();if(changed_event)SetEvent(changed_event);
    }
    void wait(unsigned factor){
        using namespace std::chrono;
        std::lock_guard single_waiter(waiter);
        std::unique_lock lock(mutex);
        if(!fps){last={};return;}
        const auto now=steady_clock::now();
        const auto period=duration_cast<steady_clock::duration>(duration<double>(std::clamp(factor,1u,6u)/double(fps)));
        if(last.time_since_epoch().count()&&now-last<seconds(1)){
            const auto epoch=revision;
            const auto deadline=last+period;
            if(timer&&changed_event){
                ResetEvent(changed_event);
                while(epoch==revision&&steady_clock::now()<deadline){
                    const auto remaining=duration<double,std::micro>(deadline-steady_clock::now()).count();
                    if(remaining<=300){do{YieldProcessor();}while(steady_clock::now()<deadline);break;}
                    LARGE_INTEGER due{};due.QuadPart=-std::max<LONGLONG>(1,static_cast<LONGLONG>((remaining-300)*10));
                    if(!SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE)){
                        changed.wait_until(lock,deadline,[&]{return epoch!=revision;});break;
                    }
                    HANDLE events[]{changed_event,timer};
                    lock.unlock();const auto result=WaitForMultipleObjects(2,events,FALSE,1000);lock.lock();
                    if(result==WAIT_FAILED){changed.wait_until(lock,deadline,[&]{return epoch!=revision;});break;}
                }
            }else changed.wait_until(lock,deadline,[&]{return epoch!=revision;});
            if(epoch!=revision)return;
        }
        const auto actual=steady_clock::now();
        // Phase-lock to deadline when on time so sub-ms timer jitter never drifts;
        // reset to actual wakeup after a hitch so we never catch up in bursts.
        if(last.time_since_epoch().count()&&actual>=last+period&&actual-(last+period)<period/2)
            last=last+period;
        else
            last=actual;
    }
};
}
