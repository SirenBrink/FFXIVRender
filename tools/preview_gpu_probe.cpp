// Isolated real NVIDIA preview-feature probe, named as an NGX caller module.
#include "../src/preview/preview.cpp"
#include "xivrender/ngx_parameters.hpp"
#include "xivrender/hdr.hpp"
#include <filesystem>
#include <iostream>
#include <vector>
#include <cmath>
#include <DirectXPackedVector.h>
namespace {
using namespace FfxivPreviewDLSS;
decltype(xivrender::preview::Ngx::create) rawCreate=nullptr;
bool forceSdrPreview=false;
unsigned signedHdrProbe=0;
std::array<float,3> probeColour{-.1f,.3f,-.02f};
NVSDK_NGX_Result ProbeCreate(ID3D11DeviceContext*c,NVSDK_NGX_Feature f,NVSDK_NGX_Parameter*p,NVSDK_NGX_Handle**h){
    unsigned w=0,flags=0;p->Get(NVSDK_NGX_Parameter_Width,&w);p->Get(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,&flags);
    if(w==288 && forceSdrPreview){
        flags&=~unsigned(NVSDK_NGX_DLSS_Feature_Flags_IsHDR);
        p->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,flags);
    }
    return rawCreate(c,f,p,h);
}
std::vector<float> Pixels(ID3D11Device*d,ID3D11DeviceContext*c,ID3D11Texture2D*t,bool rgb=false){
    D3D11_TEXTURE2D_DESC desc{};t->GetDesc(&desc);desc.BindFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> copy;if(FAILED(d->CreateTexture2D(&desc,nullptr,&copy)))return {};
    c->CopyResource(copy.Get(),t);D3D11_MAPPED_SUBRESOURCE map{};if(FAILED(c->Map(copy.Get(),0,D3D11_MAP_READ,0,&map)))return {};
    const unsigned channels=rgb?3u:1u;
    std::vector<float> result(size_t(desc.Width)*desc.Height*channels);
    for(UINT y=0;y<desc.Height;++y){auto row=reinterpret_cast<const uint16_t*>(static_cast<const char*>(map.pData)+size_t(y)*map.RowPitch);
        for(UINT x=0;x<desc.Width;++x)for(unsigned k=0;k<channels;++k)result[(size_t(y)*desc.Width+x)*channels+k]=DirectX::PackedVector::XMConvertHalfToFloat(row[x*4+k]);}
    c->Unmap(copy.Get(),0);return result;
}
bool MainSequence(Data&s,ID3D11DeviceContext*c,const xivrender::preview::Ngx&api,Texture&native,bool interleave,bool hdr,std::vector<float>&result){
    constexpr UINT w=512,h=288;
    Slot main;
    // Match the game's main contract: FP16 HDR, Balanced, explicit preset L,
    // while previews use their own SDR/default-model features.
    if(api.allocate(&main.params)!=NVSDK_NGX_Result_Success)return false;
    auto* create=main.params;
    create->Set(NVSDK_NGX_Parameter_Width,w);create->Set(NVSDK_NGX_Parameter_Height,h);
    create->Set(NVSDK_NGX_Parameter_OutWidth,w*2);create->Set(NVSDK_NGX_Parameter_OutHeight,h*2);
    create->Set(NVSDK_NGX_Parameter_PerfQualityValue,int(NVSDK_NGX_PerfQuality_Value_Balanced));
    create->Set(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,12u);
    create->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,int((hdr?NVSDK_NGX_DLSS_Feature_Flags_IsHDR:0)|NVSDK_NGX_DLSS_Feature_Flags_MVLowRes|NVSDK_NGX_DLSS_Feature_Flags_DepthInverted));
    if(api.create(c,NVSDK_NGX_Feature_SuperSampling,create,&main.handle)!=NVSDK_NGX_Result_Success)return false;
    xivrender::preview::set_main_hdr(hdr);
    D3D11_QUERY_DESC query{D3D11_QUERY_EVENT,0};
    if(FAILED(s.device->CreateQuery(&query,&main.done)) ||
       !Make(main.input,s.device.Get(),w,h,hdr?DXGI_FORMAT_R16G16B16A16_FLOAT:DXGI_FORMAT_R8G8B8A8_UNORM) ||
       !Make(main.output,s.device.Get(),w*2,h*2,DXGI_FORMAT_R16G16B16A16_FLOAT) ||
       !Make(main.depth,s.device.Get(),w,h,DXGI_FORMAT_R32_FLOAT) ||
       !Make(main.motion,s.device.Get(),w,h,DXGI_FORMAT_R16G16_FLOAT))return false;
    const float z[]{.5f,.5f,.5f,.5f},zero[4]{};c->ClearRenderTargetView(main.depth.target.Get(),z);c->ClearRenderTargetView(main.motion.target.Get(),zero);
    auto*p=main.params;
    p->Set(NVSDK_NGX_Parameter_Color,static_cast<ID3D11Resource*>(main.input.texture.Get()));
    p->Set(NVSDK_NGX_Parameter_Output,static_cast<ID3D11Resource*>(main.output.texture.Get()));
    p->Set(NVSDK_NGX_Parameter_Depth,static_cast<ID3D11Resource*>(main.depth.texture.Get()));
    p->Set(NVSDK_NGX_Parameter_MotionVectors,static_cast<ID3D11Resource*>(main.motion.texture.Get()));
    p->Set(NVSDK_NGX_Parameter_MV_Scale_X,float(w));p->Set(NVSDK_NGX_Parameter_MV_Scale_Y,float(h));
    p->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width,w);p->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height,h);
    p->Set(NVSDK_NGX_Parameter_DLSS_Pre_Exposure,1.f);p->Set(NVSDK_NGX_Parameter_DLSS_Exposure_Scale,1.f);
    std::vector<uint16_t> input(w*h*4);
    std::vector<uint32_t> sdr(w*h);
    xivrender::hdr::DlssInput hdrInput;
    for(unsigned frame=0;frame<48;++frame){
        const float jx=TemporalSampling::Halton(frame%32+1,2),jy=TemporalSampling::Halton(frame%32+1,3);
        for(UINT y=0;y<h;++y)for(UINT x=0;x<w;++x){
            const float edge=std::clamp((float(x)-jx)-.71f*(float(y)-jy)-95.3f+.5f,0.f,1.f);
            const auto v=DirectX::PackedVector::XMConvertFloatToHalf(.125f+edge*4.f);const auto at=(size_t(y)*w+x)*4;
            input[at]=input[at+1]=input[at+2]=v;input[at+3]=DirectX::PackedVector::XMConvertFloatToHalf(1.f);
            if(signedHdrProbe) {
                for(unsigned k=0;k<3;++k)input[at+k]=DirectX::PackedVector::XMConvertFloatToHalf(probeColour[k]);
            }
            const auto gamma=uint32_t(32+edge*192);sdr[size_t(y)*w+x]=0xff000000u|gamma|(gamma<<8)|(gamma<<16);}
        c->UpdateSubresource(main.input.texture.Get(),0,nullptr,hdr?static_cast<const void*>(input.data()):sdr.data(),w*(hdr?8:4),0);
        if(signedHdrProbe==2) {
            if(!xivrender::hdr::prepare_dlss(c,main.input.texture.Get(),w,h,0,0,w*2,h*2,hdrInput))return false;
            // Inject known linear HDR at the scene-capture boundary, then use
            // the production conversion around the real NVIDIA evaluation.
            c->CopyResource(hdrInput.color.Get(),main.input.texture.Get());
            if(!xivrender::hdr::encode_dlss(c))return false;
            p->Set(NVSDK_NGX_Parameter_Color,static_cast<ID3D11Resource*>(hdrInput.color.Get()));
            p->Set(NVSDK_NGX_Parameter_Output,static_cast<ID3D11Resource*>(hdrInput.output.Get()));
        }
        p->Set(NVSDK_NGX_Parameter_Jitter_Offset_X,jx);p->Set(NVSDK_NGX_Parameter_Jitter_Offset_Y,jy);p->Set(NVSDK_NGX_Parameter_Reset,int(frame==0));
        if(api.evaluate(c,main.handle,p,nullptr)!=NVSDK_NGX_Result_Success)return false;
        if(signedHdrProbe==2 && !xivrender::hdr::begin_nr(c))return false;
        if(frame>=15 && frame%8==7){const auto pixels=Pixels(s.device.Get(),c,signedHdrProbe==2?hdrInput.working.Get():main.output.texture.Get(),signedHdrProbe!=0);if(pixels.empty())return false;result.insert(result.end(),pixels.begin(),pixels.end());}
        if(interleave && frame>=8 && frame<40){
            auto&slot=s.slots[0];slot.native=native.texture;slot.lastUsed=GetTickCount64();s.frame=frame+1;s.motion=true;
            Finish(s,c,native.texture.Get(),288,480);if(!slot.valid)return false;
            if(frame==23||frame==39){c->End(slot.done.Get());c->Flush();const auto end=GetTickCount64()+10000;
                while(!Ready(slot,c)&&GetTickCount64()<end)Sleep(1);if(!Ready(slot,c)||!Release(slot))return false;}
        }
    }
    c->End(main.done.Get());c->Flush();const auto end=GetTickCount64()+10000;
    while(!Ready(main,c)&&GetTickCount64()<end)Sleep(1);
    return !result.empty()&&Ready(main,c)&&Release(main);
}
}
extern "C" __declspec(dllexport) int ProbeOptimal(const wchar_t*model,int(__cdecl*)()){
    using namespace FfxivPreviewDLSS;
    const auto module=LoadLibraryExW(model,nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if(!module)return 2;
    using Init=unsigned(__cdecl*)(unsigned long long,const wchar_t*,ID3D11Device*,unsigned,const void*);
    using Stop=unsigned(__cdecl*)(ID3D11Device*);
    const auto init=reinterpret_cast<Init>(GetProcAddress(module,"NVSDK_NGX_D3D11_Init_Ext"));
    const auto stop=reinterpret_cast<Stop>(GetProcAddress(module,"NVSDK_NGX_D3D11_Shutdown1"));
    xivrender::preview::Ngx api;
    api.allocate=[](NVSDK_NGX_Parameter**p){*p=new xivrender::ngx::Parameters;return NVSDK_NGX_Result_Success;};
    api.destroy=[](NVSDK_NGX_Parameter*p){delete static_cast<xivrender::ngx::Parameters*>(p);return NVSDK_NGX_Result_Success;};
    rawCreate=reinterpret_cast<decltype(api.create)>(GetProcAddress(module,"NVSDK_NGX_D3D11_CreateFeature"));
    api.create=ProbeCreate;
    wchar_t mode[8]{};GetEnvironmentVariableW(L"XIVRENDER_PREVIEW_PROBE_FORCE_SDR",mode,8);forceSdrPreview=_wtoi(mode)!=0;
    api.evaluate=reinterpret_cast<decltype(api.evaluate)>(GetProcAddress(module,"NVSDK_NGX_D3D11_EvaluateFeature"));
    api.release=reinterpret_cast<decltype(api.release)>(GetProcAddress(module,"NVSDK_NGX_D3D11_ReleaseFeature"));
    if(!init||!stop||!rawCreate||!api.evaluate||!api.release)return 3;
    ComPtr<ID3D11Device>d;ComPtr<ID3D11DeviceContext>c;
    if(FAILED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&d,nullptr,&c)))return 4;
    const auto cache=std::filesystem::absolute(L"build/preview-gpu-data");std::filesystem::create_directories(cache);
    volatile auto initialized=init(0,cache.c_str(),d.Get(),0x15,nullptr);if(initialized!=1)return 5;
    xivrender::preview::set_ngx(api);xivrender::preview::configure(true,1);
    auto&s=Get();if(!Initialize(s,d.Get()))return 6;
    Texture native,depth;
    if(!Make(native,d.Get(),288,480,DXGI_FORMAT_R8G8B8A8_UNORM)||!Make(depth,d.Get(),288,480,DXGI_FORMAT_R32_FLOAT))return 7;
    const float rgba[]{.3f,.5f,.7f,.5f},z[]{.5f,.5f,.5f,.5f};c->ClearRenderTargetView(native.target.Get(),rgba);c->ClearRenderTargetView(depth.target.Get(),z);
    if(!FfxivPreviewMotion::Ensure(FfxivPreviewMotion::Data(),c.Get(),288,480))return 8;
    s.nativeDepth=depth.texture;s.depthView=depth.view;s.width=288;s.height=480;s.motion=true;s.inverted=true;
    auto&slot=s.slots[0];slot.native=native.texture;slot.lastUsed=GetTickCount64();
    if(!CreateFeature(s,slot,c.Get(),288,480,true)){std::cerr<<"Preview real feature creation failed\n";return 9;}
    for(unsigned i=0;i<12;++i){slot.lastUsed=GetTickCount64();s.frame=i+1;s.motion=true;Finish(s,c.Get(),native.texture.Get(),288,480);if(!slot.valid)return 10;}
    c->Flush();const auto end=GetTickCount64()+10000;while(!Ready(slot,c.Get())&&GetTickCount64()<end)Sleep(1);
    if(!Ready(slot,c.Get())||!Release(slot))return 11;
    wchar_t colourMode[8]{};GetEnvironmentVariableW(L"XIVRENDER_HDR_COLOUR_PROBE",colourMode,8);
    if(_wtoi(colourMode)!=0) {
        xivrender::Settings cfg;cfg.hdr.enabled=true;xivrender::hdr::configure(cfg,true);
        for(unsigned modeIndex:{1u,2u}) {
            signedHdrProbe=modeIndex;std::vector<float> pixels;
            if(!MainSequence(s,c.Get(),api,native,false,true,pixels))return 16;
            std::array<double,3> mean{};
            for(size_t i=0;i<pixels.size();++i){if(!std::isfinite(pixels[i]))return 17;mean[i%3]+=pixels[i];}
            for(auto &value:mean)value/=pixels.size()/3;
            std::cout<<"Native HDR signed colour: BT.2020 boundary="<<(modeIndex==2)<<" input=(-0.1,0.3,-0.02), mean output=("<<mean[0]<<","<<mean[1]<<","<<mean[2]<<")"<<std::endl;
            if(modeIndex==2)for(unsigned k=0;k<3;++k)if(std::abs(mean[k]-probeColour[k])>.003)return 18;
        }
        xivrender::hdr::shutdown();
        xivrender::preview::shutdown();volatile auto stopped=stop(d.Get());if(stopped!=1)return 12;
        std::cout<<"PASS: production BT.2020 boundary preserves wide-gamut colour through actual NVIDIA HDR DLSS\n";return 0;
    }
    bool mismatch=false;
    for(const bool hdr:{false,true}){
        std::vector<float> baseline,concurrent;
        if(!MainSequence(s,c.Get(),api,native,false,hdr,baseline)||!MainSequence(s,c.Get(),api,native,true,hdr,concurrent)||baseline.size()!=concurrent.size())return 13;
        double mean=0;float maximum=0;
        for(size_t i=0;i<baseline.size();++i){const auto delta=std::abs(baseline[i]-concurrent[i]);if(!std::isfinite(delta))return 14;mean+=delta;maximum=std::max(maximum,delta);}
        mean/=baseline.size();std::cout<<"Main temporal output with preview create/evaluate/close/reopen: HDR="<<hdr<<" mean="<<mean<<" max="<<maximum<<'\n';
        mismatch|=mean>.001||maximum>.02f;
    }
    xivrender::preview::shutdown();volatile auto stopped=stop(d.Get());
    if(stopped!=1)return 12;
    if(mismatch)return 15;
    std::cout<<"PASS: HDR preset L main scene remains identical through SDR-preview colour conversion and feature reopening\n";
    std::cout<<"PASS: actual NVIDIA preview DLSS, 288x480 -> 576x960, 12 evaluations and clean feature retirement\n";
    return 0;
}
