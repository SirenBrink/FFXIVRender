#pragma once
#include <algorithm>
#include <d3d12.h>
#include <wrl/client.h>
#include <array>
#include <cstring>
namespace xivrender::fg {
// Producer timestamps, observed only after their queue fence has completed.
// The CPU never waits for these samples, and an in-flight slot is never reused.
class GpuCadence {
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap;
    Microsoft::WRL::ComPtr<ID3D12Resource> readback;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    struct Slot {UINT64 serial=0;bool reset=false;unsigned epoch=0;};
    std::array<Slot,4> slots{};
    UINT64 frequency=0,serial=0,previous_tick=0;
    unsigned next=0,pending=4,epoch=0;
    std::array<double,5> samples{};
    unsigned sample_count=0,sample_next=0;
    double milliseconds=0;
    bool skipped=false;
public:
    void reset(){++epoch;previous_tick=0;milliseconds=0;sample_count=sample_next=0;}
    bool initialize(ID3D12Device *d,ID3D12CommandQueue *q){
        D3D12_QUERY_HEAP_DESC query{};query.Type=D3D12_QUERY_HEAP_TYPE_TIMESTAMP;query.Count=4;
        D3D12_HEAP_PROPERTIES h{};h.Type=D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC r{};r.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;r.Width=4*sizeof(UINT64);
        r.Height=1;r.DepthOrArraySize=1;r.MipLevels=1;r.SampleDesc.Count=1;r.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        return SUCCEEDED(q->GetTimestampFrequency(&frequency))&&frequency&&
            SUCCEEDED(d->CreateQueryHeap(&query,IID_PPV_ARGS(&heap)))&&
            SUCCEEDED(d->CreateCommittedResource(&h,D3D12_HEAP_FLAG_NONE,&r,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&readback)))&&
            SUCCEEDED(d->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)));
    }
    double observe(){
        const auto done=fence->GetCompletedValue();
        if(done==UINT64_MAX)return 0;
        // Serial order remains correct when several slots complete together.
        for(unsigned n=0;n<slots.size();++n){
            unsigned oldest=4;
            for(unsigned i=0;i<slots.size();++i)
                if(slots[i].serial&&slots[i].serial<=done&&(oldest==4||slots[i].serial<slots[oldest].serial))oldest=i;
            if(oldest==4)break;
            if(slots[oldest].epoch!=epoch){slots[oldest].serial=0;continue;}
            D3D12_RANGE range{oldest*sizeof(UINT64),(oldest+1)*sizeof(UINT64)};void *mapped=nullptr;
            if(FAILED(readback->Map(0,&range,&mapped)))return 0;
            UINT64 tick;std::memcpy(&tick,static_cast<const char*>(mapped)+range.Begin,sizeof(tick));
            D3D12_RANGE none{};readback->Unmap(0,&none);
            const double elapsed=previous_tick&&tick>previous_tick?double(tick-previous_tick)*1000/frequency:0;
            if(slots[oldest].reset||elapsed>250){sample_count=sample_next=0;milliseconds=0;}
            else if(elapsed>0&&elapsed<=100){
                // 5-sample median resists dual-frame hitches and NR cadence
                // ripples; gentle EMA prevents abrupt output-clock steps.
                samples[sample_next]=elapsed;sample_next=(sample_next+1)%5;
                sample_count=std::min(sample_count+1,5u);
                auto ordered=samples;std::sort(ordered.begin(),ordered.begin()+sample_count);
                const double med=ordered[sample_count/2];
                milliseconds=milliseconds>0?(milliseconds*.7+med*.3):med;
            }
            previous_tick=tick;slots[oldest].serial=0;
        }
        return milliseconds;
    }
    void record(ID3D12GraphicsCommandList *cmd,bool reset){
        pending=4;
        if(slots[next].serial){skipped=true;return;}
        cmd->EndQuery(heap.Get(),D3D12_QUERY_TYPE_TIMESTAMP,next);
        cmd->ResolveQueryData(heap.Get(),D3D12_QUERY_TYPE_TIMESTAMP,next,1,readback.Get(),next*sizeof(UINT64));
        // A missed slot spans several source frames; never treat that whole
        // interval as the cost of one frame after the queue catches up.
        slots[next].reset=reset||skipped;skipped=false;
        slots[next].epoch=epoch;pending=next;next=(next+1)%4;
    }
    bool submit(ID3D12CommandQueue *q){
        if(pending==4)return true;
        slots[pending].serial=++serial;pending=4;
        return SUCCEEDED(q->Signal(fence.Get(),serial));
    }
};
}
