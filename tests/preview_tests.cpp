// Include the private implementation to exercise the complete rendering and
// retirement path without pretending the fixture is a live FFXIV CharaView.
#include "../src/preview/preview.cpp"
#include "xivrender/ngx_parameters.hpp"
#include "xivrender/d3d11_work.hpp"
#include "xivrender/hdr_ui.hpp"
#include <future>
#include <thread>
#include <cassert>
#include <iostream>
#include <DirectXPackedVector.h>
using Microsoft::WRL::ComPtr;
unsigned releases=0;
unsigned lastFlags=0;
NVSDK_NGX_Result allocate(NVSDK_NGX_Parameter**p){*p=new xivrender::ngx::Parameters;return NVSDK_NGX_Result_Success;}
NVSDK_NGX_Result destroy(NVSDK_NGX_Parameter*p){delete static_cast<xivrender::ngx::Parameters*>(p);return NVSDK_NGX_Result_Success;}
NVSDK_NGX_Result create(ID3D11DeviceContext*,NVSDK_NGX_Feature,NVSDK_NGX_Parameter*p,NVSDK_NGX_Handle**h){
    unsigned w=0,out=0;p->Get(NVSDK_NGX_Parameter_Width,&w);p->Get(NVSDK_NGX_Parameter_OutWidth,&out);assert(w==8 && out==16);
    p->Get(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,&lastFlags);
    *h=reinterpret_cast<NVSDK_NGX_Handle*>(uintptr_t(1));return NVSDK_NGX_Result_Success;
}
NVSDK_NGX_Result evaluate(ID3D11DeviceContext*c,const NVSDK_NGX_Handle*,const NVSDK_NGX_Parameter*p,PFN_NVSDK_NGX_ProgressCallback){
    ID3D11Resource *out=nullptr,*depth=nullptr,*motion=nullptr;
    p->Get(NVSDK_NGX_Parameter_Output,&out);p->Get(NVSDK_NGX_Parameter_Depth,&depth);p->Get(NVSDK_NGX_Parameter_MotionVectors,&motion);
    assert(out&&depth&&motion);ComPtr<ID3D11Device>d;c->GetDevice(&d);ComPtr<ID3D11RenderTargetView>view;
    assert(SUCCEEDED(d->CreateRenderTargetView(out,nullptr,&view)));const float colour[]{.25f,.5f,.75f,1};c->ClearRenderTargetView(view.Get(),colour);return NVSDK_NGX_Result_Success;
}
NVSDK_NGX_Result release(NVSDK_NGX_Handle*){++releases;return NVSDK_NGX_Result_Success;}
int main(){
    assert(xivrender::preview::storage_budget(576,960,true,false)==256ull*1024*1024);
    assert(xivrender::preview::storage_budget(4096,4096,true,false)==1024ull*1024*1024);
    assert(xivrender::preview::storage_budget(4096,4096,false,true)==768ull*1024*1024);
    assert(xivrender::preview::storage_budget(8192,1,false,false)==UINT64_MAX);
    ComPtr<ID3D11Device>d;ComPtr<ID3D11DeviceContext>c;
    assert(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&d,nullptr,&c)));
    xivrender::preview::set_ngx({allocate,destroy,create,evaluate,release});xivrender::preview::configure(true,1);
    auto&s=FfxivPreviewDLSS::Get();assert(FfxivPreviewDLSS::Initialize(s,d.Get()));
    FfxivPreviewDLSS::Texture native,depth;
    assert(FfxivPreviewDLSS::Make(native,d.Get(),8,4,DXGI_FORMAT_R8G8B8A8_UNORM));
    assert(FfxivPreviewDLSS::Make(depth,d.Get(),8,4,DXGI_FORMAT_R32_FLOAT));
    const float colour[]{.4f,.4f,.4f,.25f},z[]{.5f,.5f,.5f,.5f};
    c->ClearRenderTargetView(native.target.Get(),colour);c->ClearRenderTargetView(depth.target.Get(),z);
    auto&motion=FfxivPreviewMotion::Data();assert(FfxivPreviewMotion::Ensure(motion,c.Get(),8,4));
    s.nativeDepth=depth.texture;s.depthView=depth.view;s.width=8;s.height=4;s.motion=true;s.frame=1;s.inverted=true;
    auto&slot=s.slots[0];slot.native=native.texture;slot.lastUsed=GetTickCount64();
    assert(FfxivPreviewDLSS::CreateFeature(s,slot,c.Get(),8,4,true));
    D3D11_VIEWPORT viewport{3,5,19,23,0,1};c->RSSetViewports(1,&viewport);
    FfxivPreviewDLSS::Finish(s,c.Get(),native.texture.Get(),8,4);
    assert(slot.valid && slot.width==8 && slot.height==4 && FfxivPreviewDLSS::evaluated==1);
    D3D11_VIEWPORT restored{};UINT count=1;c->RSGetViewports(&count,&restored);assert(!memcmp(&viewport,&restored,sizeof(viewport)));
    D3D11_TEXTURE2D_DESC desc{};slot.composed.texture->GetDesc(&desc);assert(desc.Width==16&&desc.Height==8);
    desc.BindFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D>read;assert(SUCCEEDED(d->CreateTexture2D(&desc,nullptr,&read)));c->CopyResource(read.Get(),slot.composed.texture.Get());
    D3D11_MAPPED_SUBRESOURCE map{};assert(SUCCEEDED(c->Map(read.Get(),0,D3D11_MAP_READ,0,&map)));
    const auto*pixel=static_cast<unsigned char*>(map.pData);assert(abs(int(pixel[0])-64)<=1&&abs(int(pixel[1])-128)<=1&&abs(int(pixel[2])-191)<=1&&abs(int(pixel[3])-64)<=1);c->Unmap(read.Get(),0);
    // UI coverage must sample the same replacement as the visible draw.
    // Deliberately different alpha distinguishes native and displayed sources;
    // filtered/de-jittered coverage can differ at real preview boundaries.
    {
        constexpr char fixture[]="Texture2D<float4> T:register(t0);float4 VS(uint i:SV_VertexID):SV_Position{float2 u=float2((i<<1)&2,i&2);return float4(u*float2(2,-2)+float2(-1,1),0,1);}float4 PS():SV_Target{return T.Load(int3(0,0,0));}";
        ComPtr<ID3DBlob> code;ComPtr<ID3D11VertexShader> vs;ComPtr<ID3D11PixelShader> ps;
        assert(SUCCEEDED(D3DCompile(fixture,sizeof(fixture),nullptr,nullptr,nullptr,"VS","vs_5_0",0,0,&code,nullptr)));
        assert(SUCCEEDED(d->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&vs)));code.Reset();
        assert(SUCCEEDED(D3DCompile(fixture,sizeof(fixture),nullptr,nullptr,nullptr,"PS","ps_5_0",0,0,&code,nullptr)));
        assert(SUCCEEDED(d->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&ps)));
        xivrender::preview::tag(ps.Get(),2067850010u);xivrender::hdr::ui::Tag(ps.Get(),2067850010u);
        FfxivPreviewDLSS::Texture hud;assert(FfxivPreviewDLSS::Make(hud,d.Get(),640,360,DXGI_FORMAT_R8G8B8A8_UNORM));
        D3D11_BLEND_DESC bd{};auto&b=bd.RenderTarget[0];b.BlendEnable=TRUE;b.SrcBlend=D3D11_BLEND_SRC_ALPHA;b.DestBlend=D3D11_BLEND_INV_SRC_ALPHA;
        b.BlendOp=b.BlendOpAlpha=D3D11_BLEND_OP_ADD;b.SrcBlendAlpha=D3D11_BLEND_ONE;b.DestBlendAlpha=D3D11_BLEND_ZERO;b.RenderTargetWriteMask=15;
        ComPtr<ID3D11BlendState> blend;assert(SUCCEEDED(d->CreateBlendState(&bd,&blend)));
        const float opaque[]{.4f,.4f,.4f,1};c->ClearRenderTargetView(slot.composed.target.Get(),opaque);
        c->ClearState();c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);c->VSSetShader(vs.Get(),nullptr,0);c->PSSetShader(ps.Get(),nullptr,0);
        c->PSSetShaderResources(0,1,native.view.GetAddressOf());c->OMSetRenderTargets(1,hud.target.GetAddressOf(),nullptr);c->OMSetBlendState(blend.Get(),nullptr,~0u);
        D3D11_VIEWPORT vp{0,0,640,360,0,1};c->RSSetViewports(1,&vp);
        slot.lastUsed=s.lastSweep=GetTickCount64();
        xivrender::hdr::ui::DrawWithPreview(c.Get(),[&]{c->Draw(3,0);});
        auto mask=xivrender::hdr::ui::State().current;assert(mask);
        D3D11_TEXTURE2D_DESC md{};mask->texture->GetDesc(&md);md.BindFlags=0;md.Usage=D3D11_USAGE_STAGING;md.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D>mr;assert(SUCCEEDED(d->CreateTexture2D(&md,nullptr,&mr)));c->CopyResource(mr.Get(),mask->texture.Get());
        assert(SUCCEEDED(c->Map(mr.Get(),0,D3D11_MAP_READ,0,&map)));const auto transmission=*static_cast<unsigned char*>(map.pData);c->Unmap(mr.Get(),0);
        if(transmission){std::cerr<<"FAIL: HDR coverage sampled native alpha instead of displayed preview alpha\n";return 1;}
        ComPtr<ID3D11ShaderResourceView> restoredSource;c->PSGetShaderResources(0,1,&restoredSource);assert(restoredSource==native.view);
        c->ClearState();xivrender::hdr::ui::Reset();
        c->RSSetViewports(1,&viewport);
    }
    // A live main HDR transition replaces the preview feature behind its
    // completion query. Decode input to FP16; encode output back to native SDR.
    const auto wait=[&]{c->Flush();for(unsigned i=0;i<1000&&!FfxivPreviewDLSS::Ready(slot,c.Get());++i)Sleep(1);assert(FfxivPreviewDLSS::Ready(slot,c.Get()));};
    wait();xivrender::preview::set_main_hdr(true);slot.lastUsed=GetTickCount64();
    FfxivPreviewDLSS::Finish(s,c.Get(),native.texture.Get(),8,4);
    assert(slot.valid&&slot.hdr&&releases==1&&(lastFlags&NVSDK_NGX_DLSS_Feature_Flags_IsHDR));
    c->CopyResource(read.Get(),slot.composed.texture.Get());assert(SUCCEEDED(c->Map(read.Get(),0,D3D11_MAP_READ,0,&map)));
    pixel=static_cast<unsigned char*>(map.pData);assert(abs(int(pixel[0])-137)<=1&&abs(int(pixel[1])-188)<=1&&abs(int(pixel[2])-225)<=1&&abs(int(pixel[3])-64)<=1);c->Unmap(read.Get(),0);
    slot.input.texture->GetDesc(&desc);assert(desc.Format==DXGI_FORMAT_R16G16B16A16_FLOAT);
    desc.BindFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> linear;assert(SUCCEEDED(d->CreateTexture2D(&desc,nullptr,&linear)));c->CopyResource(linear.Get(),slot.input.texture.Get());
    assert(SUCCEEDED(c->Map(linear.Get(),0,D3D11_MAP_READ,0,&map)));
    assert(std::abs(DirectX::PackedVector::XMConvertHalfToFloat(*static_cast<const uint16_t*>(map.pData))-.132868f)<.0002f);c->Unmap(linear.Get(),0);
    wait();xivrender::preview::set_main_hdr(false);slot.lastUsed=GetTickCount64();
    FfxivPreviewDLSS::Finish(s,c.Get(),native.texture.Get(),8,4);
    assert(slot.valid&&!slot.hdr&&releases==2&&!(lastFlags&NVSDK_NGX_DLSS_Feature_Flags_IsHDR));
    slot.input.texture->GetDesc(&desc);assert(desc.Format==DXGI_FORMAT_R8G8B8A8_UNORM);
    // Lowering a live instance limit retires excess owners and their textures.
    xivrender::preview::configure(true,3);
    std::array<FfxivPreviewDLSS::Texture,2> extra;
    for(unsigned i=0;i<2;++i){assert(FfxivPreviewDLSS::Make(extra[i],d.Get(),8,4,DXGI_FORMAT_R8G8B8A8_UNORM));
        auto& other=s.slots[i+1];other.native=extra[i].texture;other.lastUsed=GetTickCount64();
        assert(FfxivPreviewDLSS::CreateFeature(s,other,c.Get(),8,4,true));c->End(other.done.Get());}
    c->Flush();for(auto& other:s.slots)if(other.handle){for(unsigned n=0;n<1000&&!FfxivPreviewDLSS::Ready(other,c.Get());++n)Sleep(1);assert(FfxivPreviewDLSS::Ready(other,c.Get()));}
    FfxivPreviewDLSS::Collect(s,c.Get(),GetTickCount64());assert(FfxivPreviewDLSS::instances==3);
    xivrender::preview::configure(true,1);FfxivPreviewDLSS::Collect(s,c.Get(),GetTickCount64());
    assert(FfxivPreviewDLSS::instances==1&&releases==4&&!s.slots[1].handle&&!s.slots[2].input.texture);
    // Missing current guides retain the native view, never the old output.
    s.motion=false;FfxivPreviewDLSS::Finish(s,c.Get(),native.texture.Get(),8,4);assert(!slot.valid);
    xivrender::preview::configure(false,1);c->Flush();
    // Toggling off can be observed by a draw while another private renderer
    // owns the immediate context. Cleanup must defer without swapping state
    // or releasing the live preview, rather than blocking either thread.
    std::promise<void> acquired,resume;auto resumed=resume.get_future();
    std::thread other([&]{xivrender::d3d11_work::Guard owner;acquired.set_value();resumed.wait();});
    acquired.get_future().wait();
    FfxivPreviewDLSS::Service(c.Get());const bool retained=bool(slot.handle);
    resume.set_value();other.join();
    if(!retained){std::cerr<<"FAIL: preview disable retired resources while another renderer owned the context\n";return 1;}
    {
        xivrender::d3d11_work::Guard mainRender;
        xivrender::preview::draw(c.Get(),[]{});
        if(!slot.handle){std::cerr<<"FAIL: preview disable retired resources inside a native SR/NR transaction\n";return 1;}
    }
    // Re-entry through a private NGX/ReShade draw must not retire its caller.
    FfxivPreviewDLSS::managing=true;bool nativeCalled=false;
    xivrender::preview::draw(c.Get(),[&]{nativeCalled=true;});
    FfxivPreviewDLSS::managing=false;
    assert(nativeCalled&&slot.handle&&releases==4);
    for(unsigned i=0;i<100;++i){FfxivPreviewDLSS::Service(c.Get());if(!slot.handle)break;Sleep(1);}
    assert(releases==5&&!slot.native&&!FfxivPreviewMotion::Data().texture);
    // Exact accessor matching rejects ambiguous or unrelated functions.
    std::array<unsigned char,40> code{0x48,0x8b,0x05,0,0,0,0,0x8b,0xca,0x48,0x8b,0x84,0xc8,0xc8,0x02,0,0,0xc3};
    assert(FfxivCharaViewTrace::FindAccessor(code.data(),code.size(),0x1000)==0x1007);
    memcpy(code.data()+20,code.data(),18);assert(!FfxivCharaViewTrace::FindAccessor(code.data(),code.size(),0x1000));
    xivrender::preview::set_blocked_reason("Preview processing disabled: game layout needs verification");
    {
        const auto blocked = xivrender::preview::diagnostics();
        assert(blocked.blocked && blocked.failed && blocked.retries_exhausted &&
               blocked.category == xivrender::FailureCategory::ConfigurationConflict);
        assert(xivrender::preview::status().find("game layout needs verification") != std::string::npos);
        xivrender::preview::set_blocked_reason("");
        xivrender::preview::retry();
        assert(!xivrender::preview::diagnostics().failed);
    }
    {
        // 2X TAAU fallback must produce 2X upscaled output without calling NGX.
        xivrender::preview::configure(true,1);
        xivrender::preview::set_taau_fallback(true,"Preview 2X TAAU active (DLSS Preset L/M compatibility)");
        assert(xivrender::preview::status().find("2X TAAU")!=std::string::npos);
        assert(FfxivPreviewMotion::Ensure(motion,c.Get(),8,4));
        s.nativeDepth=depth.texture;s.depthView=depth.view;s.width=8;s.height=4;s.motion=true;s.frame=2;s.inverted=true;
        slot.native=native.texture;slot.lastUsed=GetTickCount64();
        FfxivPreviewDLSS::Finish(s,c.Get(),native.texture.Get(),8,4);
        assert(slot.valid&&slot.taau&&!slot.handle&&releases==5);
        D3D11_TEXTURE2D_DESC td{};slot.composed.texture->GetDesc(&td);assert(td.Width==16&&td.Height==8);
        c->CopyResource(read.Get(),slot.composed.texture.Get());
        assert(SUCCEEDED(c->Map(read.Get(),0,D3D11_MAP_READ,0,&map)));
        pixel=static_cast<unsigned char*>(map.pData);
        assert(abs(int(pixel[0])-102)<=2&&abs(int(pixel[1])-102)<=2&&abs(int(pixel[2])-102)<=2&&abs(int(pixel[3])-64)<=1);
        c->Unmap(read.Get(),0);
        xivrender::preview::set_taau_fallback(false);
    }
    xivrender::preview::shutdown();xivrender::preview::shutdown();assert(releases==5);
    std::cout<<"PASS: isolated preview 2X dimensions, private guides, alpha, state restoration, missing-guide fallback, failure diagnostics and idle resource retirement\n";
}
