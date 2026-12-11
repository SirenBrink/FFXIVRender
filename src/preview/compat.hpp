#pragma once
#include "xivrender/preview.hpp"
#include "xivrender/preview_ngx.hpp"
#include "xivrender/fg_diagnostics.hpp"
#include <atomic>
#include <format>
#include <mutex>
#include <array>
#include <wrl/client.h>
#include <dxgi1_4.h>
namespace xivrender::preview {
inline std::atomic<bool> requested{false},stopping{false},ngx_ready{false},taau_forced{false};
inline std::atomic<bool> main_hdr{false};
inline std::atomic<unsigned> limit{1};
inline std::atomic<uint64_t> frame_number{0};
inline std::atomic<bool> retire_requested{false};
inline Ngx ngx;
template<class... A> void log(std::format_string<A...> fmt,A&&...args){
    const auto text=std::format(fmt,std::forward<A>(args)...);
    fg::diagnostics::event("preview",0,0,0,0,0,text.c_str());
}
}
#define LOG_INFO(...) xivrender::preview::log(__VA_ARGS__)
#define LOG_WARN(...) xivrender::preview::log(__VA_ARGS__)
inline constexpr GUID previewUiTag{0xb114618d,0x9e86,0x4cc6,{0xad,0x11,0x70,0x86,0x31,0xea,0x01,0x32}};
namespace NVNGXProxy {
inline bool InitDx11(ID3D11Device*){return xivrender::preview::ngx_ready.load();}
inline auto D3D11_AllocateParameters(){return xivrender::preview::ngx.allocate;}
inline auto D3D11_DestroyParameters(){return xivrender::preview::ngx.destroy;}
inline auto D3D11_CreateFeature(){return xivrender::preview::ngx.create;}
inline auto D3D11_EvaluateFeature(){return xivrender::preview::ngx.evaluate;}
inline auto D3D11_ReleaseFeature(){return xivrender::preview::ngx.release;}
}
namespace GraphicsMemoryBudget {
inline bool PreviewAllowed(ID3D11Device *device,uint64_t required){
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    Microsoft::WRL::ComPtr<IDXGIAdapter3> budget;DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    return SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter)) &&
        SUCCEEDED(adapter.As(&budget)) && SUCCEEDED(budget->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&info)) &&
        info.Budget>info.CurrentUsage && info.Budget-info.CurrentUsage>512ull*1024*1024 &&
        info.Budget-info.CurrentUsage-512ull*1024*1024>required;
}
}
namespace FfxivPreviewDLSS {
inline std::atomic<unsigned long long> evaluated{0},fallbacks{0},jittered{0};
inline std::atomic<unsigned> instances{0};
void Tag(ID3D11PixelShader*,unsigned);
void Draw(ID3D11DeviceContext*,const std::function<void()>&);
void Copy(ID3D11DeviceContext*,ID3D11Resource*,ID3D11Resource*,bool);
void ClearDepth(ID3D11DeviceContext*,ID3D11DepthStencilView*,UINT);
void Tick();void Shutdown();
}
