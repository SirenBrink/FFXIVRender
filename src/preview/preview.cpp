#include "compat.hpp"
#include "FfxivPreviewDLSSShaders.h"
#include "FfxivPreviewCamera.h"
#include "FfxivPreviewRaster.h"
#include "FfxivPreviewMotion.h"
#include "TemporalSampling.h"
#include "PreviewGuides.h"
#include "PreviewColour.h"
#include "PreviewBudget.h"
#include "xivrender/preview_effects.hpp"
#include "xivrender/mip_bias.hpp"
#include "xivrender/d3d11_work.hpp"
#include <d3dcompiler.h>
#include <algorithm>
namespace FfxivPreviewDLSS {
using Microsoft::WRL::ComPtr;
namespace {
constexpr GUID producerTag{0xb62d551f,0x43a3,0x4f60,{0x92,0x1a,0x32,0xa6,0x1c,0x42,0x99,0x67}};
thread_local bool privateDraw=false,managing=false;
struct ManagerGuard{bool prior=managing;ManagerGuard(){managing=true;}~ManagerGuard(){managing=prior;}};
// Native SR/NR and presentation share this immediate context. Never wait for
// their lock from inside an intercepted draw or while holding a slot mutex.
// An optional preview may fall back for a frame; retirement may retry later.
struct PrivateWork {
    std::unique_lock<std::recursive_mutex> lock{xivrender::d3d11_work::mutex(),std::defer_lock};
    PrivateWork(){if(!xivrender::d3d11_work::in_private_work())(void)lock.try_lock();}
    explicit operator bool()const{return lock.owns_lock();}
};
struct Texture {ComPtr<ID3D11Texture2D> texture;ComPtr<ID3D11ShaderResourceView> view;ComPtr<ID3D11RenderTargetView> target;};
struct Slot {
    ComPtr<ID3D11Texture2D> native;
    Texture input,depth,motion,taauHistory,output,composed;
    Texture effectColour,effectDepth,effectMotion;
    xivrender::preview::effects::Owner effects;
    ComPtr<ID3D11Query> done;
    NVSDK_NGX_Parameter* params=nullptr;NVSDK_NGX_Handle* handle=nullptr;
    UINT width=0,height=0;UINT64 lastUsed=0,lastEval=0,serial=0;
    bool valid=false,failed=false,inverted=false,hdr=false,taau=false,taauHistoryValid=false,queryPending=false;
    xivrender::BoundedRetry retry;
};
struct Data {
    std::mutex mutex;ComPtr<ID3D11Device> device;ComPtr<ID3DDeviceContextState> privateState;
    ComPtr<ID3D11VertexShader> vs;ComPtr<ID3D11PixelShader> copy,guide,alpha,taau,cas,effectGuide,hdrInput,hdrOutput;
    ComPtr<ID3D11SamplerState> sampler;ComPtr<ID3D11Buffer> constants;FfxivPreviewCamera::Snapshot camera;
    ComPtr<ID3D11Texture2D> nativeDepth;ComPtr<ID3D11ShaderResourceView> depthView;
    std::array<Slot,16> slots{};
    struct Candidate{ComPtr<ID3D11Texture2D> native;UINT64 seen=0,serial=0;};
    std::array<Candidate,16> candidates{};
    UINT width=0,height=0;UINT64 serial=0,lastSweep=0,frame=0,depthClears=0;float jitterX=0,jitterY=0;
    std::array<bool,7> reported{};
    struct DepthCycle{ComPtr<ID3D11Texture2D> texture;UINT64 cleared=0;};
    std::array<DepthCycle,2> depthCycles{};
    bool building=false,prepassSeen=false,motion=false,cameraCaptured=false,requested=false,inverted=false,failed=false,shutdown=false;
    xivrender::BoundedRetry initRetry;
    xivrender::preview::PreviewStatus diag;
    std::string blockedReason,pausedReason;
};
Data& Get(){static auto* value=new Data;return *value;}
const char* code=FfxivPreviewDLSSShaders::code;
struct Guard{xivrender::mip::PrivateBindings samplers;bool savedPrivate=privateDraw;Guard(){privateDraw=true;}~Guard(){privateDraw=savedPrivate;}};
struct ContextState {
    PrivateWork work;
    ComPtr<ID3D11DeviceContext1> context;ComPtr<ID3DDeviceContextState> saved;
    ContextState(Data& s,ID3D11DeviceContext*c){
        if(work && s.privateState && SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&context))))context->SwapDeviceContextState(s.privateState.Get(),&saved);
    }
    explicit operator bool()const{return bool(saved);}
    ~ContextState(){if(saved){context->ClearState();context->SwapDeviceContextState(saved.Get(),nullptr);}}
};


bool Make(Texture& t,ID3D11Device* d,UINT w,UINT h,DXGI_FORMAT format){
    D3D11_TEXTURE2D_DESC desc{};desc.Width=w;desc.Height=h;desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;desc.Format=format;
    desc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
    D3D11_SHADER_RESOURCE_VIEW_DESC srv{};srv.Format=format==DXGI_FORMAT_R8G8B8A8_TYPELESS?DXGI_FORMAT_R8G8B8A8_UNORM:format;
    srv.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;srv.Texture2D.MipLevels=1;
    D3D11_RENDER_TARGET_VIEW_DESC rtv{};rtv.Format=srv.Format;rtv.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2D;
    return SUCCEEDED(d->CreateTexture2D(&desc,nullptr,&t.texture)) && SUCCEEDED(d->CreateShaderResourceView(t.texture.Get(),&srv,&t.view)) && SUCCEEDED(d->CreateRenderTargetView(t.texture.Get(),&rtv,&t.target));
}
bool Ready(Slot& slot,ID3D11DeviceContext* c){
    if(!slot.done || !slot.queryPending)return true;
    if(c->GetData(slot.done.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK){
        slot.queryPending=false;
        return true;
    }
    return false;
}
bool Release(Slot& slot){
    if(slot.handle){if(!NVNGXProxy::D3D11_ReleaseFeature() || NVNGXProxy::D3D11_ReleaseFeature()(slot.handle)!=NVSDK_NGX_Result_Success)return false;slot.handle=nullptr;}
    if(slot.params){if(!NVNGXProxy::D3D11_DestroyParameters() || NVNGXProxy::D3D11_DestroyParameters()(slot.params)!=NVSDK_NGX_Result_Success)return false;slot.params=nullptr;}
    slot=Slot{};return true;
}
bool Initialize(Data& s,ID3D11Device* d){
    if(s.failed || s.shutdown)return false;
    if(s.device)return s.device.Get()==d;
    s.device=d;ComPtr<ID3D11Device1> d1;if(FAILED(d->QueryInterface(IID_PPV_ARGS(&d1))))return false;
    D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0,chosen{};
    if(FAILED(d1->CreateDeviceContextState(0,&level,1,D3D11_SDK_VERSION,__uuidof(ID3D11Device),&chosen,&s.privateState)))return false;
    ComPtr<ID3DBlob> blob,error;
    if(FAILED(D3DCompile(code,strlen(code),nullptr,nullptr,nullptr,"VS","vs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&blob,&error)) || FAILED(d->CreateVertexShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,&s.vs)))return false;
    for(auto [entry,dest]:std::array<std::pair<const char*,ComPtr<ID3D11PixelShader>*>,5>{{{"Copy",&s.copy},{"Guides",&s.guide},{"Alpha",&s.alpha},{"Taau",&s.taau},{"Cas",&s.cas}}}){
        blob.Reset();if(FAILED(D3DCompile(code,strlen(code),nullptr,nullptr,nullptr,entry,"ps_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&blob,&error)) || FAILED(d->CreatePixelShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,dest->GetAddressOf())))return false;
    }
    D3D11_SAMPLER_DESC samp{};samp.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;samp.AddressU=samp.AddressV=samp.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;samp.MaxLOD=D3D11_FLOAT32_MAX;
    if(FAILED(d->CreateSamplerState(&samp,&s.sampler)))return false;
    blob.Reset();
    if(FAILED(D3DCompile(xivrender::preview::effect_guides,strlen(xivrender::preview::effect_guides),nullptr,nullptr,nullptr,"PS","ps_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&blob,&error)) ||
       FAILED(d->CreatePixelShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,&s.effectGuide)))return false;
    for(auto [entry,dest]:std::array<std::pair<const char*,ComPtr<ID3D11PixelShader>*>,2>{{{"Input",&s.hdrInput},{"Output",&s.hdrOutput}}}){
        blob.Reset();if(FAILED(D3DCompile(xivrender::preview::preview_colour,strlen(xivrender::preview::preview_colour),nullptr,nullptr,nullptr,entry,"ps_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&blob,&error)) ||
            FAILED(d->CreatePixelShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,dest->GetAddressOf())))return false;
    }
    D3D11_BUFFER_DESC cb{};cb.ByteWidth=32;cb.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
    if(FAILED(d->CreateBuffer(&cb,nullptr,&s.constants)))return false;
    return true;
}

void Setup(Data& s,ID3D11DeviceContext* c,UINT w,UINT h){
    D3D11_VIEWPORT vp{0,0,float(w),float(h),0,1};c->RSSetViewports(1,&vp);c->RSSetState(nullptr);
    c->OMSetBlendState(nullptr,nullptr,~0u);c->OMSetDepthStencilState(nullptr,0);
    c->IASetInputLayout(nullptr);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(s.vs.Get(),nullptr,0);c->GSSetShader(nullptr,nullptr,0);c->HSSetShader(nullptr,nullptr,0);c->DSSetShader(nullptr,nullptr,0);
    c->PSSetSamplers(0,1,s.sampler.GetAddressOf());c->PSSetConstantBuffers(0,1,s.constants.GetAddressOf());FfxivPreviewCamera::Bind(c,s.camera);
}
void Blit(Data& s,ID3D11DeviceContext* c,ID3D11PixelShader* ps,Texture& target,ID3D11ShaderResourceView* input,UINT w,UINT h){
    Setup(s,c,w,h);c->OMSetRenderTargets(1,target.target.GetAddressOf(),nullptr);c->PSSetShader(ps,nullptr,0);c->PSSetShaderResources(0,1,&input);c->Draw(3,0);
    ID3D11ShaderResourceView* empty[6]{};c->PSSetShaderResources(0,6,empty);c->OMSetRenderTargets(0,nullptr,nullptr);
}
bool EnsureTaau(Slot& slot,ID3D11Device* d,ID3D11DeviceContext* c,UINT w,UINT h,bool inverted){
    const bool hdr=xivrender::preview::main_hdr.load();
    if(slot.taau && slot.width==w && slot.height==h && slot.hdr==hdr && slot.input.texture && slot.output.texture && slot.taauHistory.texture){
        slot.inverted=inverted;return true;
    }
    if(slot.width && !Ready(slot,c))return false;
    slot.effects={};
    slot.effectColour={};slot.effectDepth={};slot.effectMotion={};
    if(!slot.done){D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};if(FAILED(d->CreateQuery(&q,&slot.done)))return false;slot.queryPending=false;}
    const auto matches=[](const Texture& t,UINT tw,UINT th,DXGI_FORMAT fmt){
        if(!t.texture || !t.view || !t.target)return false;
        D3D11_TEXTURE2D_DESC desc{};t.texture->GetDesc(&desc);
        return desc.Width==tw && desc.Height==th && desc.Format==fmt;
    };
    const DXGI_FORMAT inFmt=hdr?DXGI_FORMAT_R16G16B16A16_FLOAT:DXGI_FORMAT_R8G8B8A8_UNORM;
    slot.hdr=hdr;slot.taau=true;slot.taauHistoryValid=false;
    if((!matches(slot.input,w,h,inFmt) && !Make(slot.input,d,w,h,inFmt)) ||
       (!matches(slot.depth,w,h,DXGI_FORMAT_R32_FLOAT) && !Make(slot.depth,d,w,h,DXGI_FORMAT_R32_FLOAT)) ||
       (!matches(slot.motion,w,h,DXGI_FORMAT_R16G16_FLOAT) && !Make(slot.motion,d,w,h,DXGI_FORMAT_R16G16_FLOAT)) ||
       (!matches(slot.taauHistory,w*2,h*2,DXGI_FORMAT_R16G16B16A16_FLOAT) && !Make(slot.taauHistory,d,w*2,h*2,DXGI_FORMAT_R16G16B16A16_FLOAT)) ||
       (!matches(slot.output,w*2,h*2,DXGI_FORMAT_R16G16B16A16_FLOAT) && !Make(slot.output,d,w*2,h*2,DXGI_FORMAT_R16G16B16A16_FLOAT)) ||
       (!matches(slot.composed,w*2,h*2,DXGI_FORMAT_R8G8B8A8_UNORM) && !Make(slot.composed,d,w*2,h*2,DXGI_FORMAT_R8G8B8A8_UNORM)))return false;
    slot.width=w;slot.height=h;slot.inverted=inverted;
    LOG_INFO("CharaView 2X TAAU: isolated feature {}x{} -> {}x{}, main HDR {}",w,h,w*2,h*2,slot.hdr);
    return true;
}
bool CreateFeature(Data& s,Slot& slot,ID3D11DeviceContext* c,UINT w,UINT h,bool inverted){
    if(!NVNGXProxy::InitDx11(s.device.Get()) || !NVNGXProxy::D3D11_AllocateParameters() || !NVNGXProxy::D3D11_CreateFeature() || !NVNGXProxy::D3D11_EvaluateFeature())return false;
    // Clear any prior TAAU fallback state/history when switching back to DLSS.
    slot.taau=false;slot.taauHistoryValid=false;slot.taauHistory={};
    auto cleanup_fail=[&]{
        if(slot.handle && NVNGXProxy::D3D11_ReleaseFeature()){NVNGXProxy::D3D11_ReleaseFeature()(slot.handle);slot.handle=nullptr;}
        if(slot.params && NVNGXProxy::D3D11_DestroyParameters()){NVNGXProxy::D3D11_DestroyParameters()(slot.params);slot.params=nullptr;}
        slot.input={};slot.depth={};slot.motion={};slot.output={};slot.composed={};
        return false;
    };
    if(NVNGXProxy::D3D11_AllocateParameters()(&slot.params)!=NVSDK_NGX_Result_Success || !slot.params)return cleanup_fail();
    if(!slot.done){D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};if(FAILED(s.device->CreateQuery(&q,&slot.done)))return cleanup_fail();slot.queryPending=false;}
    auto p=slot.params;p->Set(NVSDK_NGX_Parameter_Width,w);p->Set(NVSDK_NGX_Parameter_Height,h);
    p->Set(NVSDK_NGX_Parameter_OutWidth,w*2);p->Set(NVSDK_NGX_Parameter_OutHeight,h*2);
    p->Set(NVSDK_NGX_Parameter_PerfQualityValue,int(NVSDK_NGX_PerfQuality_Value_MaxPerf));
    slot.hdr=xivrender::preview::main_hdr.load();
    p->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,int(NVSDK_NGX_DLSS_Feature_Flags_MVLowRes|NVSDK_NGX_DLSS_Feature_Flags_AutoExposure|(inverted?NVSDK_NGX_DLSS_Feature_Flags_DepthInverted:0)|(slot.hdr?NVSDK_NGX_DLSS_Feature_Flags_IsHDR:0)));
    if(NVNGXProxy::D3D11_CreateFeature()(c,NVSDK_NGX_Feature_SuperSampling,p,&slot.handle)!=NVSDK_NGX_Result_Success)return cleanup_fail();
    if(!Make(slot.input,s.device.Get(),w,h,slot.hdr?DXGI_FORMAT_R16G16B16A16_FLOAT:DXGI_FORMAT_R8G8B8A8_UNORM) || !Make(slot.depth,s.device.Get(),w,h,DXGI_FORMAT_R32_FLOAT) ||
       !Make(slot.motion,s.device.Get(),w,h,DXGI_FORMAT_R16G16_FLOAT) || !Make(slot.output,s.device.Get(),w*2,h*2,DXGI_FORMAT_R16G16B16A16_FLOAT) ||
       !Make(slot.composed,s.device.Get(),w*2,h*2,DXGI_FORMAT_R8G8B8A8_UNORM))return cleanup_fail();
    slot.width=w;slot.height=h;slot.inverted=inverted;
    LOG_INFO("CharaView DLSS: isolated feature {}x{} -> {}x{}, main HDR {}, native alpha retained",w,h,w*2,h*2,slot.hdr);return true;
}
void Finish(Data& s,ID3D11DeviceContext* c,ID3D11Texture2D* native,UINT w,UINT h){
    s.building=false;
    if(w!=s.width || h!=s.height || w*2>8192 || h*2>8192){++fallbacks;return;}
    const auto now=GetTickCount64();
    Data::Candidate* candidate=nullptr;
    for(auto& item:s.candidates)if(item.native.Get()==native){candidate=&item;break;}
    if(!candidate)for(auto& item:s.candidates)if(!item.native){candidate=&item;item.native=native;break;}
    if(candidate){candidate->seen=now;candidate->serial=s.serial;}
    Slot* slot=nullptr;
    for(auto& item:s.slots)if(item.native.Get()==native){slot=&item;break;}
    // The UI must actually sample this preview before it gets a DLSS instance.
    if(!slot || now-slot->lastUsed>250)return;
    if(!s.motion || !s.nativeDepth || !s.depthView){
        if(!s.reported[0]){s.reported[0]=true;LOG_WARN("CharaView DLSS waiting for guides: motion {}, camera {}, depth {}, depth SRV {}; native preview retained",s.motion,s.cameraCaptured,bool(s.nativeDepth),bool(s.depthView));}
        slot->valid=false;++fallbacks;return;
    }
    const bool force_taau=xivrender::preview::taau_forced.load() || !xivrender::preview::ngx_ready.load();
    Guard guard;ContextState state(s,c);if(!state){slot->valid=false;++fallbacks;return;}
    if((slot->handle || slot->taau) && ((slot->handle && force_taau) || slot->width!=w || slot->height!=h || slot->inverted!=s.inverted || slot->hdr!=xivrender::preview::main_hdr.load())){
        if(!Ready(*slot,c)){slot->valid=false;++fallbacks;return;}if(!Release(*slot)){slot->valid=false;return;}slot->native=native;slot->lastUsed=now;
    }
    bool use_taau=force_taau;
    if(!use_taau && slot->failed){
        if(slot->retry.ready(now) && Ready(*slot,c)){
            auto keepNative=slot->native;auto keepUsed=slot->lastUsed;auto keepRetry=slot->retry;
            if(Release(*slot)){slot->native=keepNative;slot->lastUsed=keepUsed;slot->retry=keepRetry;slot->failed=false;}
        }
        if(slot->failed)use_taau=true;
    }
    if(!use_taau && !slot->handle && !GraphicsMemoryBudget::PreviewAllowed(s.device.Get(),xivrender::preview::storage_budget(w,h,xivrender::preview::main_hdr.load(),false))){
        s.diag.failed=true;s.diag.category=xivrender::FailureCategory::MemoryPressure;
        s.diag.detail="Preview DLSS paused: insufficient GPU memory budget";
        s.diag.remediation="Close GPU-heavy apps or lower maximum preview DLSS instances; previews will resume when VRAM frees up.";
        s.diag.retries_exhausted=false;
        slot->valid=false;++fallbacks;return;
    }
    ComPtr<ID3D11ShaderResourceView> source;if(FAILED(s.device->CreateShaderResourceView(native,nullptr,&source))){slot->valid=false;++fallbacks;return;}
    if(!use_taau && !slot->handle && !CreateFeature(s,*slot,c,w,h,s.inverted)){
        const std::string detail="Preview DLSS feature creation failed; 2X TAAU backup active";
        const auto d=xivrender::diagnose_failure(detail);
        slot->retry.record_failure(now,d.retryable);
        s.diag.failed=true;s.diag.category=d.category;s.diag.detail=detail;s.diag.remediation=d.remediation;
        s.diag.retry_attempts=std::min(slot->retry.attempts,slot->retry.max_attempts);
        s.diag.max_retries=slot->retry.max_attempts;s.diag.retries_exhausted=slot->retry.exhausted();
        LOG_WARN("CharaView DLSS unavailable: feature creation failed; using 2X TAAU backup");
        slot->failed=true;use_taau=true;
    }
    if(use_taau && !EnsureTaau(*slot,s.device.Get(),c,w,h,s.inverted)){slot->valid=false;++fallbacks;return;}
    // NGX owns its compute bindings. Unbind them inside our private state
    // before reading/writing the same textures in fullscreen passes.
    c->ClearState();
    bool reset_history=!slot->lastEval || now-slot->lastEval>250 || (use_taau && !slot->taauHistoryValid);
    float settings[8]{s.jitterX,s.jitterY,1.0f/w,1.0f/h,float(slot->inverted),float(reset_history),0,0};c->UpdateSubresource(s.constants.Get(),0,nullptr,settings,0,0);
    Blit(s,c,slot->hdr?s.hdrInput.Get():s.copy.Get(),slot->input,source.Get(),w,h);
    auto& motion=FfxivPreviewMotion::Data();ComPtr<ID3D11ShaderResourceView> motionView;
    if(FAILED(s.device->CreateShaderResourceView(motion.texture.Get(),nullptr,&motionView))){slot->valid=false;if(slot->done){c->End(slot->done.Get());slot->queryPending=true;}++fallbacks;return;}
    Setup(s,c,w,h);ID3D11RenderTargetView* rt[2]{slot->depth.target.Get(),slot->motion.target.Get()};c->OMSetRenderTargets(2,rt,nullptr);
    ID3D11ShaderResourceView* inputs[3]{nullptr,motionView.Get(),s.depthView.Get()};c->PSSetShaderResources(0,3,inputs);c->PSSetShader(s.guide.Get(),nullptr,0);c->Draw(3,0);
    ID3D11ShaderResourceView* empty[4]{};c->PSSetShaderResources(0,4,empty);c->OMSetRenderTargets(0,nullptr,nullptr);
    if(!use_taau){
        auto p=slot->params;
        p->Set(NVSDK_NGX_Parameter_Color,static_cast<ID3D11Resource*>(slot->input.texture.Get()));
        p->Set(NVSDK_NGX_Parameter_Output,static_cast<ID3D11Resource*>(slot->output.texture.Get()));
        p->Set(NVSDK_NGX_Parameter_Depth,static_cast<ID3D11Resource*>(slot->depth.texture.Get()));
        p->Set(NVSDK_NGX_Parameter_MotionVectors,static_cast<ID3D11Resource*>(slot->motion.texture.Get()));
        p->Set(NVSDK_NGX_Parameter_Jitter_Offset_X,s.jitterX);p->Set(NVSDK_NGX_Parameter_Jitter_Offset_Y,s.jitterY);
        p->Set(NVSDK_NGX_Parameter_MV_Scale_X,float(w));p->Set(NVSDK_NGX_Parameter_MV_Scale_Y,float(h));
        p->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width,w);p->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height,h);
        p->Set(NVSDK_NGX_Parameter_DLSS_Pre_Exposure,1.0f);p->Set(NVSDK_NGX_Parameter_DLSS_Exposure_Scale,1.0f);
        p->Set(NVSDK_NGX_Parameter_Reset,int(reset_history));
        p->Set(NVSDK_NGX_Parameter_Sharpness,0.0f);
        const auto result=NVNGXProxy::D3D11_EvaluateFeature()(c,slot->handle,p,nullptr);
        slot->valid=result==NVSDK_NGX_Result_Success;
        if(!slot->valid){
            char hex[32]{};sprintf_s(hex,"0x%08X",UINT(result));
            const std::string detail=std::string("Preview DLSS evaluation failed (NGX ")+hex+"); 2X TAAU backup active";
            const auto d=xivrender::diagnose_failure(detail,UINT(result));
            slot->retry.record_failure(now,d.retryable);
            s.diag.failed=true;s.diag.category=d.category;s.diag.detail=detail;s.diag.remediation=d.remediation;
            s.diag.retry_attempts=std::min(slot->retry.attempts,slot->retry.max_attempts);
            s.diag.max_retries=slot->retry.max_attempts;s.diag.retries_exhausted=slot->retry.exhausted();
            ++fallbacks;LOG_WARN("CharaView DLSS evaluate {:X}; switching to 2X TAAU backup",UINT(result));slot->failed=true;
            if(Ready(*slot,c)){
                if(slot->handle && NVNGXProxy::D3D11_ReleaseFeature()){NVNGXProxy::D3D11_ReleaseFeature()(slot->handle);slot->handle=nullptr;}
                if(slot->params && NVNGXProxy::D3D11_DestroyParameters()){NVNGXProxy::D3D11_DestroyParameters()(slot->params);slot->params=nullptr;}
            }
            use_taau=EnsureTaau(*slot,s.device.Get(),c,w,h,s.inverted);
            if(use_taau){
                reset_history=true;
                settings[5]=1.0f;
                c->UpdateSubresource(s.constants.Get(),0,nullptr,settings,0,0);
            }
        }
    }
    if(use_taau){
        if(reset_history){const FLOAT zero[4]{};c->ClearRenderTargetView(slot->taauHistory.target.Get(),zero);}
        Setup(s,c,w*2,h*2);
        c->OMSetRenderTargets(1,slot->output.target.GetAddressOf(),nullptr);
        ID3D11ShaderResourceView* taauInputs[4]{slot->input.view.Get(),slot->motion.view.Get(),slot->depth.view.Get(),slot->taauHistory.view.Get()};
        c->PSSetShaderResources(0,4,taauInputs);c->PSSetShader(s.taau.Get(),nullptr,0);c->Draw(3,0);
        c->PSSetShaderResources(0,4,empty);c->OMSetRenderTargets(0,nullptr,nullptr);
        c->CopyResource(slot->taauHistory.texture.Get(),slot->output.texture.Get());
        Blit(s,c,s.cas.Get(),slot->output,slot->taauHistory.view.Get(),w*2,h*2);
        slot->taauHistoryValid=true;
        slot->valid=true;
    }
    if(slot->valid){
        c->ClearState();
        Setup(s,c,w*2,h*2);c->PSSetShaderResources(3,1,source.GetAddressOf());
        Blit(s,c,slot->hdr?s.hdrOutput.Get():s.alpha.Get(),slot->composed,slot->output.view.Get(),w*2,h*2);
        if(xivrender::preview::effects::can_render(slot->effects)){
            if(!slot->effectColour.texture && GraphicsMemoryBudget::PreviewAllowed(s.device.Get(),xivrender::preview::storage_budget(w,h,slot->hdr,true))){
                if(!Make(slot->effectColour,s.device.Get(),w*2,h*2,DXGI_FORMAT_R8G8B8A8_TYPELESS) ||
                   !Make(slot->effectDepth,s.device.Get(),w*2,h*2,DXGI_FORMAT_R32_FLOAT) ||
                   !Make(slot->effectMotion,s.device.Get(),w*2,h*2,DXGI_FORMAT_R16G16_FLOAT)){
                    slot->effectColour={};slot->effectDepth={};slot->effectMotion={};
                }
            }
            if(slot->effectColour.texture){
                Setup(s,c,w*2,h*2);
                ID3D11RenderTargetView* targets[]{slot->effectDepth.target.Get(),slot->effectMotion.target.Get()};
                ID3D11ShaderResourceView* guides[]{slot->depth.view.Get(),slot->motion.view.Get()};
                c->OMSetRenderTargets(2,targets,nullptr);c->PSSetShaderResources(0,2,guides);
                c->PSSetShader(s.effectGuide.Get(),nullptr,0);c->Draw(3,0);
                c->PSSetShaderResources(0,4,empty);c->OMSetRenderTargets(0,nullptr,nullptr);
                Blit(s,c,s.copy.Get(),slot->effectColour,slot->composed.view.Get(),w*2,h*2);
                xivrender::preview::effects::render(slot->effects,s.device.Get(),c,slot->effectColour.texture.Get(),slot->effectDepth.view.Get(),slot->effectMotion.view.Get());
                c->ClearState();Setup(s,c,w*2,h*2);c->PSSetShaderResources(3,1,source.GetAddressOf());
                Blit(s,c,s.alpha.Get(),slot->composed,slot->effectColour.view.Get(),w*2,h*2);
            }
        }
        slot->lastEval=now;slot->serial=s.serial;
        if(!use_taau){slot->retry.reset();s.diag={};}
        if(s.jitterX!=0 || s.jitterY!=0)++jittered;
        if(++evaluated==1 || evaluated.load()%300==0)LOG_INFO("CharaView {}: {} evaluations, {}x{} input -> {}x{} output, jitter {}/{}, {} jittered evaluations",use_taau?"2X TAAU":"DLSS",evaluated.load(),w,h,w*2,h*2,s.jitterX,s.jitterY,jittered.load());
    }else if(!use_taau){
        ++fallbacks;
    }
    if(slot->done){c->End(slot->done.Get());slot->queryPending=true;}
}
void Collect(Data& s,ID3D11DeviceContext* c,UINT64 now){
    PrivateWork work;if(!work)return;
    Guard guard;
    // ReShade/NGX destruction is GPU work too. Retire owners under the same
    // isolation as evaluation, before returning to the intercepted game draw.
    std::optional<ContextState> state;
    const auto isolated=[&]{if(!state)state.emplace(s,c);return bool(*state);};
    const bool enabled=xivrender::preview::requested.load();UINT count=0;
    for(auto& slot:s.slots){
        if(xivrender::preview::effects::needs_reset(slot.effects) && Ready(slot,c) && isolated())slot.effects.reset();
        if(!xivrender::preview::effects::can_render(slot.effects) && slot.effectColour.texture && Ready(slot,c) && isolated()){
            // Keep a failed runtime's cheap latch, so cleanup cannot turn an
            // initialization failure into a per-frame allocation/retry loop.
            slot.effectColour={};slot.effectDepth={};slot.effectMotion={};
        }
        const bool retire=now-slot.lastUsed>1000 || !enabled || count>=xivrender::preview::limit.load();
        if(slot.native && retire){slot.valid=false;if(Ready(slot,c) && isolated())Release(slot);}
        if(slot.handle || slot.taau)++count;
    }
    for(auto& item:s.candidates)if(item.native && now-item.seen>250)item={};
    instances.store(count);s.lastSweep=now;
    const bool visible_candidates=std::any_of(s.candidates.begin(),s.candidates.end(),[](const Data::Candidate&v){return bool(v.native);});
    if(!count && (!enabled || !visible_candidates)){
        s.candidates={};s.depthCycles={};s.nativeDepth.Reset();s.depthView.Reset();s.camera={};
        FfxivPreviewMotion::Shutdown();
    }
}
} // namespace
void Tag(ID3D11PixelShader* ps,unsigned crc){if(ps && crc==4256363772u){UINT yes=1;ps->SetPrivateData(producerTag,sizeof(yes),&yes);}}
void Draw(ID3D11DeviceContext* c,const std::function<void()>& draw){
    if(privateDraw || managing || FfxivPreviewMotion::replaying || c->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE || !xivrender::preview::requested.load() || xivrender::preview::stopping.load()){draw();return;}
    PrivateWork work;if(!work){draw();return;}
    ManagerGuard manager;
    auto& s=Get();std::unique_lock lock(s.mutex);if(s.shutdown){lock.unlock();draw();return;}
    const auto frame=xivrender::preview::frame_number.load();if(frame!=s.frame){s.frame=frame;s.building=false;s.depthCycles={};}
    const auto now=GetTickCount64();if(s.device && !s.building && now-s.lastSweep>=100)Collect(s,c,now);
    ComPtr<ID3D11Device> device;c->GetDevice(&device);
    ComPtr<ID3D11RenderTargetView> target;ComPtr<ID3D11DepthStencilView> dsv;c->OMGetRenderTargets(1,&target,&dsv);
    ComPtr<ID3D11Resource> resource;ComPtr<ID3D11Texture2D> texture;D3D11_TEXTURE2D_DESC desc{};int entry=-1;
    if(target){target->GetResource(&resource);if(SUCCEEDED(resource.As(&texture))){texture->GetDesc(&desc);entry=FfxivCharaViewTrace::Match(FfxivCharaViewTrace::Current(),texture.Get(),desc.Width,desc.Height);}}
    bool prepass=false,geometryPass=false,freshDepth=false,depthWrites=false;
    if(dsv){
        ComPtr<ID3D11Resource> r;ComPtr<ID3D11Texture2D> depth;dsv->GetResource(&r);
        if(SUCCEEDED(r.As(&depth))){D3D11_TEXTURE2D_DESC dd{};depth->GetDesc(&dd);
            const int depthEntry=FfxivCharaViewTrace::Match(FfxivCharaViewTrace::Current(),depth.Get(),dd.Width,dd.Height);
            const bool previewDepth=depthEntry==18 || depthEntry==19;
            ComPtr<ID3D11DepthStencilState> state;UINT reference;c->OMGetDepthStencilState(&state,&reference);
            D3D11_DEPTH_STENCIL_DESC ds{};if(state)state->GetDesc(&ds);else {ds.DepthEnable=true;ds.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;}
            depthWrites=ds.DepthEnable && ds.DepthWriteMask==D3D11_DEPTH_WRITE_MASK_ALL;
            ComPtr<ID3D11InputLayout> layout;c->IAGetInputLayout(&layout);
            geometryPass=FfxivPreviewRaster::Geometry(previewDepth,ds.DepthEnable,entry) ||
                         FfxivPreviewRaster::Mesh(previewDepth,ds.DepthEnable,bool(layout));
            prepass=FfxivPreviewRaster::DepthPrepass(previewDepth,ds.DepthEnable,0,entry,depthWrites);
            if(previewDepth){auto& cycle=s.depthCycles[depthEntry-18];freshDepth=cycle.texture==depth && GetTickCount64()-cycle.cleared<250;}
            if(prepass)desc=dd;
        }
    }
    ComPtr<ID3D11PixelShader> ps;c->PSGetShader(&ps,nullptr,nullptr);UINT marked=0,bytes=sizeof(marked);
    bool producer=ps && SUCCEEDED(ps->GetPrivateData(producerTag,&bytes,&marked)) && marked;
    // Finishing shaders can be created before our device hook is installed.
    // Recover only an exact engine-owned output that samples the current
    // native geometry buffer; dimensions alone are never sufficient.
    if(!producer && s.building && entry>=0 && entry<8 && desc.Width==s.width && desc.Height==s.height && desc.Format==DXGI_FORMAT_B8G8R8A8_UNORM){
        ID3D11ShaderResourceView* finishing[16]{};c->PSGetShaderResources(0,16,finishing);
        for(auto view:finishing)if(view){
            ComPtr<ID3D11Resource> input;ComPtr<ID3D11Texture2D> t;view->GetResource(&input);
            if(SUCCEEDED(input.As(&t))){D3D11_TEXTURE2D_DESC td{};t->GetDesc(&td);
                if(FfxivCharaViewTrace::Match(FfxivCharaViewTrace::Current(),t.Get(),td.Width,td.Height)==8)producer=true;}
            view->Release();
        }
        if(producer && !s.reported[1]){s.reported[1]=true;LOG_INFO("CharaView DLSS: recovered early-created native finisher, output entry {}",entry);}
    }
    UINT ui=0,uiBytes=sizeof(ui),displayCrc=0,crcBytes=sizeof(displayCrc);
    const GUID displayTag{0xd2b564c4,0x7708,0x48f0,{0xa7,0xb5,0x55,0x22,0x19,0x42,0x31,0xf0}};
    if(ps){ps->GetPrivateData(previewUiTag,&uiBytes,&ui);ps->GetPrivateData(displayTag,&crcBytes,&displayCrc);}
    if(!prepass && !geometryPass && !producer && !ui && displayCrc!=2067850010u){lock.unlock();draw();return;}
    if(s.failed && s.initRetry.ready(now)){s.failed=false;s.device.Reset();}
    if(!Initialize(s,device.Get())){
        if(!s.failed){
            const std::string detail="Preview DLSS shader/state initialization failed; native preview retained";
            const auto d=xivrender::diagnose_failure(detail);
            s.initRetry.record_failure(now,d.retryable);
            s.diag.failed=true;s.diag.category=d.category;s.diag.detail=detail;s.diag.remediation=d.remediation;
            s.diag.retry_attempts=std::min(s.initRetry.attempts,s.initRetry.max_attempts);
            s.diag.max_retries=s.initRetry.max_attempts;s.diag.retries_exhausted=s.initRetry.exhausted();
            LOG_WARN("CharaView DLSS initialization failed: private state {}, VS {}, copy {}, guides {}, alpha {}, sampler {}, constants {}; native preview retained",bool(s.privateState),bool(s.vs),bool(s.copy),bool(s.guide),bool(s.alpha),bool(s.sampler),bool(s.constants));
        }
        s.failed=true;lock.unlock();draw();return;
    }
    if((prepass || geometryPass) && dsv && desc.SampleDesc.Count==1 && desc.Width<=4096 && desc.Height<=4096){
        D3D11_VIEWPORT vp{};UINT count=1;c->RSGetViewports(&count,&vp);
        if(count!=1 || vp.Width!=desc.Width || vp.Height!=desc.Height){lock.unlock();draw();return;}
        if(!s.building){
            s.building=true;s.prepassSeen=depthWrites && freshDepth;s.motion=false;s.cameraCaptured=false;s.width=desc.Width;s.height=desc.Height;++s.serial;
            s.requested=std::any_of(s.slots.begin(),s.slots.end(),[&](const Slot& slot){return slot.native && (slot.taau || !slot.failed || xivrender::preview::taau_forced.load() || !xivrender::preview::ngx_ready.load()) && now-slot.lastUsed<250;});
            // Bootstrap and all failed feature paths keep native rasterisation
            // unchanged. Start temporal jitter only after NGX or TAAU has evaluated.
            const bool historyReady=std::any_of(s.slots.begin(),s.slots.end(),[](const Slot& slot){return slot.valid && (slot.taau || !slot.failed);});
            const bool running=FfxivPreviewRaster::CanJitter(s.requested,historyReady,freshDepth,depthWrites);
            // All previews in one real frame share the phase. Advancing once
            // per portrait can otherwise make each view sample only a subset
            // of the sequence when several portraits are open together.
            const auto phase=s.frame?s.frame:s.serial;
            const auto phases=TemporalSampling::PhaseCount(s.width,s.height,s.width*2,s.height*2);
            s.jitterX=running?TemporalSampling::Halton(phase%phases+1,2):0;
            s.jitterY=running?TemporalSampling::Halton(phase%phases+1,3):0;
            auto& m=FfxivPreviewMotion::Data();std::lock_guard ml(m.mutex);
            if(s.requested && FfxivPreviewMotion::Ensure(m,c,s.width,s.height)){const FLOAT zero[4]{};c->ClearRenderTargetView(m.target.Get(),zero);}
        }
        if(!s.requested){draw();return;}
        if(prepass){
            s.prepassSeen|=freshDepth && depthWrites;
            // The later G-buffer draw can use EQUAL against this prepass.
            // Moving only that draw rejects native geometry before DLSS sees it.
            auto shifted=vp;shifted.TopLeftX+=s.jitterX;shifted.TopLeftY+=s.jitterY;
            c->RSSetViewports(1,&shifted);draw();c->RSSetViewports(1,&vp);
            if(!s.reported[4]){s.reported[4]=true;LOG_INFO("CharaView DLSS: native preview depth-associated stage found (colour target {}, writes depth {})",entry,depthWrites);}
            return;
        }
        if(!s.prepassSeen){
            s.jitterX=s.jitterY=0;
            if(!s.reported[6]){s.reported[6]=true;LOG_INFO("CharaView DLSS: no intercepted depth-writing stage before preview geometry; native raster positions retained");}
        }
        UINT geometry=0,tagSize=sizeof(geometry);if(ps)ps->GetPrivateData(FfxivPreviewMotion::tag,&tagSize,&geometry);
        if(entry==8 && geometry && !s.cameraCaptured && FfxivPreviewCamera::Capture(c,s.camera)){
            s.cameraCaptured=true;
            if(!s.reported[2]){s.reported[2]=true;LOG_INFO("CharaView DLSS camera captured: buffer {} bytes, first constant {}, range {} constants",s.camera.bytes,s.camera.first,s.camera.count);}
            ComPtr<ID3D11Resource> depthResource;ComPtr<ID3D11Texture2D> nextDepth;dsv->GetResource(&depthResource);depthResource.As(&nextDepth);
            if(nextDepth!=s.nativeDepth){s.nativeDepth=nextDepth;s.depthView.Reset();}
            D3D11_SHADER_RESOURCE_VIEW_DESC view{};view.Format=DXGI_FORMAT_R24_UNORM_X8_TYPELESS;view.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;view.Texture2D.MipLevels=1;
            if(s.nativeDepth && !s.depthView)s.device->CreateShaderResourceView(s.nativeDepth.Get(),&view,&s.depthView);
            ComPtr<ID3D11DepthStencilState> ds;UINT ref;c->OMGetDepthStencilState(&ds,&ref);D3D11_DEPTH_STENCIL_DESC dd{};if(ds)ds->GetDesc(&dd);
            s.inverted=ds && (dd.DepthFunc==D3D11_COMPARISON_GREATER || dd.DepthFunc==D3D11_COMPARISON_GREATER_EQUAL);
            if(!s.reported[5]){s.reported[5]=true;LOG_INFO("CharaView DLSS geometry depth comparison {}",UINT(dd.DepthFunc));}
        }
        else if(entry==8 && geometry && !s.cameraCaptured && !s.reported[3]){
            s.reported[3]=true;ComPtr<ID3D11Buffer> camera;c->PSGetConstantBuffers(2,1,&camera);D3D11_BUFFER_DESC cameraDesc{};if(camera)camera->GetDesc(&cameraDesc);
            LOG_WARN("CharaView DLSS camera capture rejected: native buffer {} bytes; native preview retained",cameraDesc.ByteWidth);
        }
        const auto before=FfxivPreviewMotion::draws.load();
        auto shifted=vp;shifted.TopLeftX+=s.jitterX;shifted.TopLeftY+=s.jitterY;c->RSSetViewports(1,&shifted);
        FfxivPreviewMotion::Around(c,draw);c->RSSetViewports(1,&vp);
        s.motion|=FfxivPreviewMotion::draws.load()>before;return;
    }
    bool depthInactive=!dsv;
    if(producer && dsv){ComPtr<ID3D11DepthStencilState> ds;UINT ref;c->OMGetDepthStencilState(&ds,&ref);D3D11_DEPTH_STENCIL_DESC dd{};if(ds)ds->GetDesc(&dd);depthInactive=ds && !dd.DepthEnable && !dd.StencilEnable;}
    if(producer && texture && depthInactive && s.building && desc.Width==s.width && desc.Height==s.height && desc.Format==DXGI_FORMAT_B8G8R8A8_UNORM){
        D3D11_VIEWPORT vp{};UINT count=1;c->RSGetViewports(&count,&vp);
        draw();
        if(count==1 && vp.TopLeftX>=0 && vp.TopLeftX<=.5f && vp.TopLeftY>=0 && vp.TopLeftY<=.5f && vp.Width==desc.Width && vp.Height==desc.Height){
            auto& motion=FfxivPreviewMotion::Data();if(false){std::lock_guard ml(motion.mutex);FfxivPreviewMotion::Report(motion,c);}
            Finish(s,c,texture.Get(),desc.Width,desc.Height);
        }
        else{s.building=false;++fallbacks;}
        return;
    }
    // Replace only textures produced by the verified native preview finisher.
    // Whole-resource SRVs only: an atlas needs separate subrect histories.
    ID3D11ShaderResourceView* raw[8]{};c->PSGetShaderResources(0,8,raw);std::array<ComPtr<ID3D11ShaderResourceView>,8> saved;bool changed=false;
    for(UINT i=0;i<8;++i){saved[i].Attach(raw[i]);if(!raw[i])continue;raw[i]->GetResource(&resource);
        Slot* active=nullptr;
        for(auto& slot:s.slots)if(slot.native.Get()==resource.Get()){active=&slot;break;}
        if(!active)for(auto& candidate:s.candidates)if(candidate.native.Get()==resource.Get() && GetTickCount64()-candidate.seen<250){
            D3D11_TEXTURE2D_DESC td{};candidate.native->GetDesc(&td);
            for(auto& slot:s.slots)if(slot.handle && !slot.failed && now-slot.lastUsed>250 &&
                slot.width==td.Width && slot.height==td.Height && Ready(slot,c)){
                slot.native=candidate.native;slot.lastUsed=now;slot.lastEval=0;slot.valid=false;active=&slot;break;
            }
            if(!active && std::count_if(s.slots.begin(),s.slots.end(),[](const Slot& x){return bool(x.native);})<xivrender::preview::limit.load())for(auto& slot:s.slots)if(!slot.native){slot.native=candidate.native;slot.lastUsed=now;active=&slot;break;}
            break;
        }
        if(active)active->lastUsed=GetTickCount64();
        for(unsigned history=0;history<s.slots.size();++history){auto& slot=s.slots[history];if(slot.valid && slot.native.Get()==resource.Get()){
            D3D11_SHADER_RESOURCE_VIEW_DESC view{};raw[i]->GetDesc(&view);if(view.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D || view.Texture2D.MostDetailedMip!=0)break;
            raw[i]=slot.composed.view.Get();slot.lastUsed=GetTickCount64();changed=true;break;
        }}
    }
    if(changed)c->PSSetShaderResources(0,8,raw);
    draw();if(changed){
        // The last UI consumer is part of the resource's GPU lifetime too.
        for(auto& slot:s.slots)if(slot.valid && slot.done)c->End(slot.done.Get());
        for(UINT i=0;i<8;++i)raw[i]=saved[i].Get();c->PSSetShaderResources(0,8,raw);
    }
}
void Copy(ID3D11DeviceContext* c,ID3D11Resource* destination,ID3D11Resource* source,bool full){
    if(!full || privateDraw || managing || c->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE || !xivrender::preview::requested.load())return;
    PrivateWork work;if(!work)return;
    auto& s=Get();std::lock_guard lock(s.mutex);if(!s.device || s.shutdown)return;
    for(auto& cycle:s.depthCycles)if(cycle.texture.Get()==source && GetTickCount64()-cycle.cleared<250){
        ComPtr<ID3D11Texture2D> t;if(SUCCEEDED(destination->QueryInterface(IID_PPV_ARGS(&t)))){D3D11_TEXTURE2D_DESC dd{};t->GetDesc(&dd);
            const int entry=FfxivCharaViewTrace::Match(FfxivCharaViewTrace::Current(),t.Get(),dd.Width,dd.Height);
            if(entry==18 || entry==19)s.depthCycles[entry-18]={t,cycle.cleared};}
        break;
    }
    bool current=false;
    for(auto& item:s.candidates)if(item.native.Get()==source && GetTickCount64()-item.seen<250){current=item.serial==s.serial;break;}
    if(!current)return; // Never use shared geometry after another preview has replaced it.
    ComPtr<ID3D11Texture2D> texture;if(FAILED(destination->QueryInterface(IID_PPV_ARGS(&texture))))return;
    D3D11_TEXTURE2D_DESC desc{};texture->GetDesc(&desc);
    if(desc.Width!=s.width || desc.Height!=s.height || desc.Format!=DXGI_FORMAT_B8G8R8A8_UNORM || !(desc.BindFlags&D3D11_BIND_SHADER_RESOURCE))return;
    // Portraits may copy a common finishing target into separate UI textures.
    // Give each copied texture its own history; do not share the parent's NGX feature.
    Finish(s,c,texture.Get(),desc.Width,desc.Height);
}
void ClearDepth(ID3D11DeviceContext* c,ID3D11DepthStencilView* view,UINT flags){
    if(!view || !(flags&D3D11_CLEAR_DEPTH) || privateDraw || managing || FfxivPreviewMotion::replaying || c->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE || !xivrender::preview::requested.load())return;
    PrivateWork work;if(!work)return;
    ComPtr<ID3D11Resource> resource;ComPtr<ID3D11Texture2D> texture;view->GetResource(&resource);if(FAILED(resource.As(&texture)))return;
    D3D11_TEXTURE2D_DESC desc{};texture->GetDesc(&desc);
    const int entry=FfxivCharaViewTrace::Match(FfxivCharaViewTrace::Current(),texture.Get(),desc.Width,desc.Height);
    if(entry!=18 && entry!=19)return;
    auto& s=Get();std::lock_guard lock(s.mutex);if(s.shutdown)return;
    s.depthCycles[entry-18]={texture,GetTickCount64()};
    if(++s.depthClears==1)LOG_INFO("CharaView DLSS: verified native depth clear entry {}, {}x{}",entry,desc.Width,desc.Height);
}
void Tick(){++xivrender::preview::frame_number;}
void Service(ID3D11DeviceContext *c){
    if(privateDraw || managing || FfxivPreviewMotion::replaying || xivrender::preview::stopping || c->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return;
    PrivateWork work;if(!work)return;
    ManagerGuard manager;
    auto&s=Get();std::lock_guard lock(s.mutex);
    ComPtr<ID3D11Device> device;c->GetDevice(&device);if(device!=s.device)return;
    Collect(s,c,GetTickCount64());
    if(!instances.load())xivrender::preview::retire_requested=false;
}
void Shutdown(){
    Guard guard;
    auto& s=Get();std::lock_guard lock(s.mutex);if(s.shutdown)return;s.shutdown=true;
    for(auto& slot:s.slots)xivrender::preview::effects::retain_for_exit(slot.effects);
    if(s.device){ComPtr<ID3D11DeviceContext> c;s.device->GetImmediateContext(&c);for(auto& slot:s.slots)if(Ready(slot,c.Get()))Release(slot);}
    instances.store(0); // Busy NGX owners remain retained through process teardown.
}
} // namespace

namespace xivrender::preview {
void set_main_hdr(bool enabled){if(main_hdr.exchange(enabled)!=enabled)LOG_INFO("CharaView DLSS follows main feature HDR mode {}",enabled);}
void set_ngx(Ngx api){ngx=api;ngx_ready=api.allocate&&api.destroy&&api.create&&api.evaluate&&api.release;}
void configure(bool enabled,unsigned count){
    const auto previous=requested.exchange(enabled);const auto previousLimit=limit.exchange(std::clamp(count,1u,4u));
    if(!enabled && previous)retire_requested=true;
    if(enabled!=previous || previousLimit!=limit.load())log("Preview settings: DLSS {}, limit {}, active {}, retirement pending {}",enabled,limit.load(),FfxivPreviewDLSS::instances.load(),retire_requested.load());
}
void tag(ID3D11PixelShader *shader,unsigned crc){
    FfxivPreviewDLSS::Tag(shader,crc);FfxivPreviewMotion::Tag(shader,crc);
    switch(crc){
    case 3865947726u:case 2966694105u:case 3759127293u:case 1898885941u:
    case 4076256744u:case 3915247300u:case 1823062889u:{UINT value=1;shader->SetPrivateData(previewUiTag,sizeof(value),&value);break;}
    }
    const GUID displayTag{0xd2b564c4,0x7708,0x48f0,{0xa7,0xb5,0x55,0x22,0x19,0x42,0x31,0xf0}};
    shader->SetPrivateData(displayTag,sizeof(crc),&crc);
}
void draw(ID3D11DeviceContext*c,const std::function<void()>&f){
    if(!requested || (!ngx_ready && !taau_forced) || stopping){if(retire_requested && !stopping)FfxivPreviewDLSS::Service(c);f();return;}FfxivPreviewDLSS::Draw(c,f);
}
void copy(ID3D11DeviceContext*c,ID3D11Resource*d,ID3D11Resource*s,bool full){if(requested && (ngx_ready || taau_forced) && !stopping)FfxivPreviewDLSS::Copy(c,d,s,full);}
void clear_depth(ID3D11DeviceContext*c,ID3D11DepthStencilView*v,UINT flags){if(requested && (ngx_ready || taau_forced) && !stopping)FfxivPreviewDLSS::ClearDepth(c,v,flags);}
bool queries_active() noexcept {
    return requested.load(std::memory_order_relaxed) || FfxivPreviewMotion::activeQueries.load(std::memory_order_relaxed) != 0;
}
void query(ID3D11Asynchronous*a,bool begin){
    Microsoft::WRL::ComPtr<ID3D11Query> q;if(!a || FAILED(a->QueryInterface(IID_PPV_ARGS(&q))))return;
    D3D11_QUERY_DESC desc{};q->GetDesc(&desc);if(!FfxivPreviewMotion::BlocksReplay(desc.Query))return;
    if(begin)++FfxivPreviewMotion::activeQueries;
    else {auto n=FfxivPreviewMotion::activeQueries.load();while(n && !FfxivPreviewMotion::activeQueries.compare_exchange_weak(n,n-1)){};}
}
void tick(){if(!stopping)FfxivPreviewDLSS::Tick();}
void shutdown(){stopping=true;requested=false;FfxivPreviewDLSS::Shutdown();FfxivPreviewMotion::Shutdown();}
void set_taau_fallback(bool forced, const std::string &reason){
    taau_forced.store(forced);
    auto& s=FfxivPreviewDLSS::Get();std::lock_guard lock(s.mutex);
    s.pausedReason=forced?reason:"";
}
void set_blocked_reason(const std::string &reason){
    auto& s=FfxivPreviewDLSS::Get();std::lock_guard lock(s.mutex);
    s.blockedReason=reason;
}
void set_paused_reason(const std::string &reason){
    auto& s=FfxivPreviewDLSS::Get();std::lock_guard lock(s.mutex);
    s.pausedReason=reason;
}
void retry(){
    auto& s=FfxivPreviewDLSS::Get();std::lock_guard lock(s.mutex);
    s.failed=false;s.initRetry.reset();s.diag={};
    for(auto& slot:s.slots){slot.failed=false;slot.retry.reset();}
}
PreviewStatus diagnostics(){
    auto& s=FfxivPreviewDLSS::Get();std::lock_guard lock(s.mutex);
    if(!s.blockedReason.empty()){
        const auto d=xivrender::diagnose_failure(s.blockedReason);
        PreviewStatus p;p.blocked=true;p.failed=true;p.retries_exhausted=true;
        p.category=d.category;p.detail=s.blockedReason;p.remediation=d.remediation;
        return p;
    }
    return s.diag;
}
std::string status(){
    const auto d=diagnostics();
    const auto count=FfxivPreviewDLSS::instances.load();
    if(d.blocked)return d.detail;
    if(!requested)return count?"Preview DLSS off; retiring "+std::to_string(count)+" instances":"Preview DLSS off; using native previews";
    if(taau_forced.load()){
        std::string reason;
        {auto& s=FfxivPreviewDLSS::Get();std::lock_guard lock(s.mutex);reason=s.pausedReason;}
        return (reason.empty()?"Preview 2X TAAU active":reason)+"; active instances="+std::to_string(count)+" / "+std::to_string(limit.load());
    }
    if(d.failed){
        std::string text=d.detail;
        if(d.retries_exhausted && d.retry_attempts)
            text+=" (stopped after "+std::to_string(d.max_retries)+" automatic attempts)";
        else if(d.retry_attempts)
            text+=" (automatic retry "+std::to_string(d.retry_attempts)+"/"+std::to_string(d.max_retries)+")";
        return text;
    }
    return std::string(ngx_ready?"Preview DLSS ready":"Waiting for native DLSS")+"; active instances="+std::to_string(count)+" / "+std::to_string(limit.load());
}
}
