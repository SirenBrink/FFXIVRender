#include "xivrender/screenshots.hpp"
#include "xivrender/screenshot_image.hpp"
#include "xivrender/d3d11_identity.hpp"
#include "xivrender/utf8_path.hpp"
#include <future>
#include <mutex>
#include <chrono>
#include <atomic>
namespace xivrender::screenshots {
namespace {
using Microsoft::WRL::ComPtr;
struct State {
    std::mutex mutex;
    std::atomic<bool> working{false};
    bool enabled=false, icc=true, requested=false, capture_icc=true;
    unsigned width=0,height=0;
    unsigned completed=0;
    ULONGLONG requested_at=0;
    std::filesystem::path path;
    ComPtr<ID3D11Texture2D> staging;
    ComPtr<ID3D11Query> done;
    std::future<std::string> writer;
    std::string message="HDR capture follows ReShade screenshots";
};
State &state(){static auto *s=new State;return *s;}
void release_gpu(State &s){s.staging.Reset();s.done.Reset();s.requested=false;}
}
void configure(bool enabled,bool icc_only){auto&s=state();std::lock_guard lock(s.mutex);s.enabled=enabled;s.icc=icc_only;if(!enabled)release_gpu(s);}
void request(const std::filesystem::path &source,unsigned width,unsigned height){
    auto&s=state();std::lock_guard lock(s.mutex);
    if(!s.enabled || s.requested || s.staging || s.writer.valid() || source.empty())return;
    try{
    if(!width||!height||width>16384||height>16384){s.message="HDR screenshot dimensions are invalid";return;}
    auto path=source.parent_path()/(source.stem().wstring()+L"-HDR.png");
    const auto valid=[](const auto&p){return p.filename().native().size()<=255&&p.native().size()<32760;};
    if(!valid(path)){s.message="HDR screenshot path is too long; original ReShade screenshot retained";return;}
    // Never overwrite an earlier capture, including before/after effect pairs.
    std::error_code error;const bool exists=std::filesystem::exists(path,error);
    if(error){s.message="HDR screenshot path is unavailable; original ReShade screenshot retained";return;}
    if(exists)path=source.parent_path()/(source.stem().wstring()+L"-HDR-"+std::to_wstring(GetTickCount64())+L".png");
    if(!valid(path)){s.message="HDR screenshot path is too long; original ReShade screenshot retained";return;}
    s.path=std::move(path);
    s.width=width;s.height=height;s.capture_icc=s.icc;s.requested=true;s.requested_at=GetTickCount64();
    s.working=true;
    s.message="HDR screenshot queued";
    }catch(...){s.message="HDR screenshot request failed; original ReShade screenshot retained";}
}
void present(ID3D11DeviceContext *context,ID3D11RenderTargetView *target){
    if(!state().working.load(std::memory_order_relaxed))return;
    if(!context || !target || context->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return;
    const auto native=d3d11_identity::native_context(context);if(!native)return;context=native.Get();
    auto&s=state();std::lock_guard lock(s.mutex);
    try {
        if(s.writer.valid() && s.writer.wait_for(std::chrono::seconds(0))==std::future_status::ready){s.message=s.writer.get();if(s.message.starts_with("Saved"))++s.completed;}
        if(!s.requested && !s.staging && !s.writer.valid()){s.working=false;return;}
        if((s.requested || s.staging) && GetTickCount64()-s.requested_at>5000){release_gpu(s);s.message="HDR screenshot expired: "+s.message;}
        if(s.staging){
            ComPtr<ID3D11Device> owner,caller;s.staging->GetDevice(&owner);context->GetDevice(&caller);
            if(d3d11_identity::native_device(owner.Get())!=d3d11_identity::native_device(caller.Get())){s.message="waiting for capture device";return;}
            if(context->GetData(s.done.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK){s.message="waiting for capture GPU copy";return;}
            D3D11_TEXTURE2D_DESC desc{};s.staging->GetDesc(&desc);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if(context->Map(s.staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&mapped)!=S_OK)return;
            const unsigned pitch=desc.Width*(desc.Format==DXGI_FORMAT_R16G16B16A16_FLOAT?8:4);
            std::vector<unsigned char> bytes;
            try {bytes.resize(size_t(pitch)*desc.Height);}catch(...){context->Unmap(s.staging.Get(),0);throw;}
            for(unsigned y=0;y<desc.Height;++y)std::memcpy(bytes.data()+size_t(y)*pitch,static_cast<const char*>(mapped.pData)+size_t(y)*mapped.RowPitch,pitch);
            context->Unmap(s.staging.Get(),0);release_gpu(s);
            const auto path=s.path;const bool icc=s.capture_icc;
            s.writer=std::async(std::launch::async,[bytes=std::move(bytes),path,desc,pitch,icc]{
                const HRESULT initialized=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
                std::string result;
                const auto temporary=std::filesystem::path(path.wstring()+L".tmp");
                try {
                    std::filesystem::create_directories(path.parent_path());
                    screenshot_image::SavePng(temporary,bytes.data(),desc.Width,desc.Height,pitch,true,desc.Format,icc);
                    std::filesystem::rename(temporary,path);
                    result="Saved HDR screenshot: "+utf8_path(path);
                }catch(...){std::error_code error;std::filesystem::remove(temporary,error);result="HDR screenshot encoding failed; original ReShade screenshot retained";}
                if(SUCCEEDED(initialized))CoUninitialize();return result;
            });
            s.message="Encoding HDR screenshot";return;
        }
        if(!s.requested)return;
        ComPtr<ID3D11Resource> resource;ComPtr<ID3D11Texture2D> image;target->GetResource(&resource);
        if(FAILED(resource.As(&image)))return;
        D3D11_TEXTURE2D_DESC desc{};image->GetDesc(&desc);
        if(desc.Width!=s.width || desc.Height!=s.height){s.message="waiting for matching output "+std::to_string(s.width)+"x"+std::to_string(s.height)+" (found "+std::to_string(desc.Width)+"x"+std::to_string(desc.Height)+")";return;}
        if(desc.SampleDesc.Count!=1 || desc.ArraySize!=1 || desc.MipLevels!=1 ||
           (desc.Format!=DXGI_FORMAT_R10G10B10A2_UNORM && desc.Format!=DXGI_FORMAT_R16G16B16A16_FLOAT)){
            release_gpu(s);s.message="HDR screenshot unavailable for this output";return;
        }
        if(uint64_t(desc.Width)*desc.Height*8>256ull*1024*1024){release_gpu(s);s.message="HDR screenshot exceeds capture memory limit";return;}
        desc.BindFlags=desc.MiscFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Device> device;context->GetDevice(&device);
        D3D11_QUERY_DESC query{D3D11_QUERY_EVENT,0};
        if(FAILED(device->CreateTexture2D(&desc,nullptr,&s.staging)) || FAILED(device->CreateQuery(&query,&s.done))){
            release_gpu(s);s.message="HDR screenshot allocation failed";return;
        }
        context->CopyResource(s.staging.Get(),image.Get());context->End(s.done.Get());s.requested=false;
        // Submit once for this requested capture. An occluded presentation
        // need not submit D3D11 work; polling never flushes or waits for it.
        context->Flush();
    }catch(...){release_gpu(s);s.message="HDR screenshot failed; rendering continues";}
}
std::string status(){auto&s=state();std::lock_guard lock(s.mutex);return s.message;}
unsigned completed(){auto&s=state();std::lock_guard lock(s.mutex);return s.completed;}
void shutdown(){auto&s=state();std::lock_guard lock(s.mutex);s.enabled=false;release_gpu(s);s.working=false;
    if(s.writer.valid())try{s.message=s.writer.get();}catch(...){s.message="HDR screenshot writer failed during shutdown";}}
}
