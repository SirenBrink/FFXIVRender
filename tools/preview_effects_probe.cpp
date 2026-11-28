// Test-only integration: production preview composition and standalone ReShade.
#include "../src/preview/preview_effects.cpp"
#include "../src/preview/preview.cpp"
#include "xivrender/ngx_parameters.hpp"
#include "xivrender/d3d12_identity.hpp"
#include <iostream>
#include <cassert>
#include <MinHook.h>
using namespace FfxivPreviewDLSS;
namespace pe=xivrender::preview::effects;
NVSDK_NGX_Result allocate(NVSDK_NGX_Parameter**p){*p=new xivrender::ngx::Parameters;return NVSDK_NGX_Result_Success;}
NVSDK_NGX_Result destroy(NVSDK_NGX_Parameter*p){delete static_cast<xivrender::ngx::Parameters*>(p);return NVSDK_NGX_Result_Success;}
NVSDK_NGX_Result create(ID3D11DeviceContext*,NVSDK_NGX_Feature,NVSDK_NGX_Parameter*,NVSDK_NGX_Handle**h){static uintptr_t n=0;*h=reinterpret_cast<NVSDK_NGX_Handle*>(++n);return NVSDK_NGX_Result_Success;}
NVSDK_NGX_Result evaluate(ID3D11DeviceContext*c,const NVSDK_NGX_Handle*,const NVSDK_NGX_Parameter*p,PFN_NVSDK_NGX_ProgressCallback){
    ID3D11Resource*out=nullptr;p->Get(NVSDK_NGX_Parameter_Output,&out);ComPtr<ID3D11Device>d;c->GetDevice(&d);
    ComPtr<ID3D11RenderTargetView>v;assert(SUCCEEDED(d->CreateRenderTargetView(out,nullptr,&v)));
    float colour[]{.2f,.3f,.4f,1};c->ClearRenderTargetView(v.Get(),colour);return NVSDK_NGX_Result_Success;
}
NVSDK_NGX_Result release(NVSDK_NGX_Handle*){return NVSDK_NGX_Result_Success;}
std::vector<unsigned char> readback(ID3D11Device*d,ID3D11DeviceContext*c,ID3D11Texture2D*t){
    D3D11_TEXTURE2D_DESC desc{};t->GetDesc(&desc);desc.BindFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D>copy;assert(SUCCEEDED(d->CreateTexture2D(&desc,nullptr,&copy)));c->CopyResource(copy.Get(),t);
    D3D11_MAPPED_SUBRESOURCE m{};assert(SUCCEEDED(c->Map(copy.Get(),0,D3D11_MAP_READ,0,&m)));
    std::vector<unsigned char> pixels(size_t(desc.Width)*desc.Height*4);
    for(UINT y=0;y<desc.Height;++y)memcpy(pixels.data()+size_t(y)*desc.Width*4,static_cast<char*>(m.pData)+size_t(y)*m.RowPitch,size_t(desc.Width)*4);
    c->Unmap(copy.Get(),0);return pixels;
}
int wmain(int argc,wchar_t**argv){
    SetUnhandledExceptionFilter([](EXCEPTION_POINTERS* e)->LONG{
        HMODULE module=nullptr;wchar_t name[32768]{};const auto pc=e->ContextRecord->Rip;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,reinterpret_cast<LPCWSTR>(pc),&module);
        GetModuleFileNameW(module,name,32768);
        std::wcerr<<L"EXCEPTION "<<std::hex<<e->ExceptionRecord->ExceptionCode<<L" in "<<name<<L" + "<<(pc-reinterpret_cast<uintptr_t>(module))<<L'\n';
        return EXCEPTION_EXECUTE_HANDLER;
    });
    assert(argc>=3);SetEnvironmentVariableW(L"RESHADE_DISABLE_GRAPHICS_HOOK",L"1");
    ComPtr<ID3D11Device>d;ComPtr<ID3D11DeviceContext>c;
    assert(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&d,nullptr,&c)));
    // Keep ReShade's proxy owners alive for the whole test, just as the game
    // does. Releasing the last proxy unloads REST and invalidates this test.
    const auto game_device=d;const auto game_context=c;
    ComPtr<IUnknown> raw;
    if(SUCCEEDED(d->QueryInterface(xivrender::d3d12_identity::unwrapped_object,reinterpret_cast<void**>(raw.GetAddressOf())))){assert(SUCCEEDED(raw.As(&d)));raw.Reset();}
    if(SUCCEEDED(c->QueryInterface(xivrender::d3d12_identity::unwrapped_object,reinterpret_cast<void**>(raw.GetAddressOf())))){assert(SUCCEEDED(raw.As(&c)));raw.Reset();}
    HMODULE host=LoadLibraryW(argv[1]);assert(host);
    assert(GetModuleHandleW(L"ReshadeEffectShaderToggler.addon64"));
    auto phase=GetModuleHandleW(L"00_XIVRenderPhase.addon64");assert(phase);
    using Counter=uint64_t(*)();
    auto suppressed=reinterpret_cast<Counter>(GetProcAddress(phase,"XIVRenderPreviewSuppressed"));
    auto forwarded=reinterpret_cast<Counter>(GetProcAddress(phase,"XIVRenderPreviewForwarded"));
    assert(suppressed&&forwarded);
    // A real ReShade-managed game swapchain coexists with the private views.
    // Keep its REST device/runtime state alive and exercise it between views.
    HWND window=CreateWindowExW(0,L"STATIC",L"Preview lifecycle test",WS_POPUP,0,0,640,480,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);assert(window);
    ComPtr<IDXGIFactory> factory;assert(SUCCEEDED(CreateDXGIFactory(IID_PPV_ARGS(&factory))));
    DXGI_SWAP_CHAIN_DESC main_desc{};main_desc.BufferDesc.Width=640;main_desc.BufferDesc.Height=480;
    main_desc.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;main_desc.SampleDesc.Count=1;
    main_desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;main_desc.BufferCount=2;
    main_desc.OutputWindow=window;main_desc.Windowed=TRUE;main_desc.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;
    ComPtr<IDXGISwapChain> game_chain;assert(SUCCEEDED(factory->CreateSwapChain(game_device.Get(),&main_desc,&game_chain)));
    const auto main_before=forwarded();
    const auto directory=std::filesystem::absolute(argv[2]);std::filesystem::create_directories(directory);
    pe::initialize(host,directory);pe::configure(true);assert(pe::enabled());
    const bool real=argc>3;
    const bool depthCheck=argc>4;
    // The fixture is deliberately isolated from installed shader search paths.
    // Only standard ReShade.fxh and our owned provider are present: no Pro headers.
    const auto projectRoot = std::filesystem::path(__FILE__).parent_path().parent_path();
    std::filesystem::path gameRoot = "F:/GamesSSD/Steam/steamapps/common/FINAL FANTASY XIV Online/game";
    if (wchar_t envGame[32768]{}; GetEnvironmentVariableW(L"XIVRENDER_GAME_DIR", envGame, 32768))
        gameRoot = envGame;
    else if (std::filesystem::exists(std::filesystem::path(argv[1]).parent_path() / "reshade-shaders"))
        gameRoot = std::filesystem::path(argv[1]).parent_path();
    if(!real){
        const std::filesystem::path source = projectRoot / "shaders";
        for(const auto name:{"XIVRender_Guides.fx","XIVRender_Guides.fxh"})
            std::filesystem::copy_file(source/name,directory/name,std::filesystem::copy_options::overwrite_existing);
        std::filesystem::copy_file(gameRoot/"reshade-shaders/Shaders/ReShade.fxh",directory/"ReShade.fxh",std::filesystem::copy_options::overwrite_existing);
    }
    std::ofstream shader(directory/"GuideCheck.fx");shader<<R"(
#include "XIVRender_Guides.fxh"
#if XIVRENDER_IMMERSE_COMPAT
#error Fixture must compile without iMMERSE
#endif
sampler CommonMotion{Texture=texMotionVectors;};
texture D:DEPTH;texture M:XIVRENDER_MOTION;
sampler DS{Texture=D;};sampler MS{Texture=M;};
texture History{Width=BUFFER_WIDTH;Height=BUFFER_HEIGHT;Format=R32F;};sampler HS{Texture=History;};
uniform bool Ready<source="bufready_depth";>;
float4 VS(uint i:SV_VertexID,out float2 uv:TEXCOORD0):SV_Position{uv=float2((i<<1)&2,i&2);return float4(uv*float2(2,-2)+float2(-1,1),0,1);}
float4 PS(float4 p:SV_Position,float2 uv:TEXCOORD0):SV_Target{float2 common=tex2D(CommonMotion,uv).xy;
 bool valid=abs(common.x-XIVRender::Motion(uv).x)<.001 && abs(common.x-tex2D(MS,uv).x)<.001;
 valid=valid && XIVRender::GeometryNormal(uv).z<-.99 && XIVRender::DetailNormal(uv).z<-.99;
 valid=valid && XIVRender::LinearDepth(uv)>0 && all(XIVRender::AlbedoEstimate(uv)>0);
 return float4(valid?tex2D(DS,uv).r:0,common.x,Ready?tex2D(HS,uv).r:0,0);}
float Remember(float4 p:SV_Position,float2 uv:TEXCOORD0):SV_Target{return tex2D(DS,uv).r;}
technique Check{pass{VertexShader=VS;PixelShader=PS;}pass{VertexShader=VS;PixelShader=Remember;RenderTarget=History;}}
)";shader.close();
    pe::current.preset="Techniques=XIVRender_Guides@XIVRender_Guides.fx,Check@GuideCheck.fx\nTechniqueSorting=XIVRender_Guides@XIVRender_Guides.fx,Check@GuideCheck.fx\n";
    pe::current.config="[GENERAL]\nEffectSearchPaths="+pe::utf8(directory)+"\nPerformanceMode=1\nSkipLoadingDisabledEffects=1\n";
    if(real){
        auto preset=pe::read(argv[3]);
        pe::preview_definitions(preset);
        if(depthCheck&&GetEnvironmentVariableW(L"XIVRENDER_TEST_WORLD_DEPTH",nullptr,0)){
            for(auto&[section,values]:preset)for(auto&[key,value]:values)if(key=="PreprocessorDefinitions"){
                const std::string from="RESHADE_DEPTH_LINEARIZATION_FAR_PLANE=10.0";
                if(const auto at=value.find(from);at!=std::string::npos)value.replace(at,from.size(),"RESHADE_DEPTH_LINEARIZATION_FAR_PLANE=1000.0");
            }
        }
        std::stringstream source(preset[""]["Techniques"]);std::string item,techniques;
        while(std::getline(source,item,','))if(pe::allowed(item)){if(!techniques.empty())techniques+=',';techniques+=item;}
        preset[""]["Techniques"]=techniques;preset[""]["TechniqueSorting"]=techniques;
        pe::current.preset=pe::write(preset);
        // Test the candidate guides exactly once. Searching both the source and
        // installed trees compiled duplicate copies with identical cache keys.
        // Stage a private shader tree; never edit the user's installed shaders.
        const auto shaderRoot=directory/"Shaders";
        std::filesystem::copy(gameRoot/"reshade-shaders/Shaders",shaderRoot,
            std::filesystem::copy_options::recursive|std::filesystem::copy_options::overwrite_existing);
        std::filesystem::copy_file(projectRoot/"shaders/XIVRender_Guides.fx",shaderRoot/"XIVRender_Guides.fx",std::filesystem::copy_options::overwrite_existing);
        std::filesystem::copy_file(projectRoot/"shaders/XIVRender_Guides.fxh",shaderRoot/"XIVRender_Guides.fxh",std::filesystem::copy_options::overwrite_existing);
        pe::current.config="[GENERAL]\nEffectSearchPaths="+pe::utf8(shaderRoot)+"/**\nTextureSearchPaths="+pe::utf8(gameRoot/"reshade-shaders/Textures")+"/**\nPerformanceMode=1\nSkipLoadingDisabledEffects=1\n";
    }
    pe::current.active=true;pe::current.revision=1;
    xivrender::preview::set_ngx({allocate,destroy,create,evaluate,release});xivrender::preview::configure(true,2);
    xivrender::preview::set_main_hdr(true);
    auto&s=Get();assert(Initialize(s,d.Get()));
    const auto mh=MH_Initialize();assert(mh==MH_OK||mh==MH_ERROR_ALREADY_INITIALIZED);
    // Complete the main runtime's first Present before installing test hooks:
    // the D3D11 runtime can switch its dispatch table on that first transition.
    assert(SUCCEEDED(game_chain->Present(0,0)));
    std::string samplerError;assert(xivrender::mip::attach(c.Get(),samplerError));
    D3D11_SAMPLER_DESC samplerDesc{};samplerDesc.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samplerDesc.AddressU=samplerDesc.AddressV=samplerDesc.AddressW=D3D11_TEXTURE_ADDRESS_WRAP;
    samplerDesc.MipLODBias=-2;samplerDesc.MaxLOD=D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> worldSampler;assert(SUCCEEDED(d->CreateSamplerState(&samplerDesc,&worldSampler)));
    const D3D11_VIEWPORT worldViewport{7,9,77,99,0,1};
    const auto bindWorld=[&]{c->PSSetSamplers(0,1,worldSampler.GetAddressOf());c->CSSetSamplers(0,1,worldSampler.GetAddressOf());
        c->RSSetViewports(1,&worldViewport);xivrender::mip::update(true,2560,3840);};
    const auto checkWorld=[&]{
        ComPtr<ID3D11SamplerState> ps,cs;c->PSGetSamplers(0,1,&ps);c->CSGetSamplers(0,1,&cs);
        if(ps!=worldSampler||cs!=worldSampler){D3D11_SAMPLER_DESC pd{},cd{};if(ps)ps->GetDesc(&pd);if(cs)cs->GetDesc(&cd);std::cerr<<"World samplers expected="<<worldSampler.Get()<<" ps="<<ps.Get()<<" bias="<<pd.MipLODBias<<" cs="<<cs.Get()<<" bias="<<cd.MipLODBias<<'\n';}
        assert(ps==worldSampler&&cs==worldSampler);
        D3D11_VIEWPORT vp{};UINT n=1;c->RSGetViewports(&n,&vp);assert(!memcmp(&vp,&worldViewport,sizeof(vp)));
        xivrender::mip::update(false,0,0);ps.Reset();cs.Reset();c->PSGetSamplers(0,1,&ps);c->CSGetSamplers(0,1,&cs);assert(ps==worldSampler&&cs==worldSampler);
        xivrender::mip::update(true,2560,3840);
    };
    const UINT w=depthCheck?576:real?288:160,h=depthCheck?960:real?480:120;
    std::vector<float> capturedDepth;
    if(depthCheck){
        std::ifstream in(argv[4],std::ios::binary);unsigned header[3]{};in.read(reinterpret_cast<char*>(header),12);
        assert(header[0]==w&&header[1]==h&&header[2]==41);capturedDepth.resize(size_t(w)*h);
        in.read(reinterpret_cast<char*>(capturedDepth.data()),capturedDepth.size()*4);assert(in);
    }
    Texture native[2],depth,hud;
    for(auto& t:native){assert(Make(t,d.Get(),w,h,DXGI_FORMAT_R8G8B8A8_UNORM));const float colour[]{.2f,.3f,.4f,.25f};c->ClearRenderTargetView(t.target.Get(),colour);}
    assert(Make(depth,d.Get(),w,h,DXGI_FORMAT_R32_FLOAT));assert(Make(hud,d.Get(),w*4+64,h*2+64,DXGI_FORMAT_R8G8B8A8_UNORM));
    const float sentinel[]{.13f,.17f,.19f,.23f};c->ClearRenderTargetView(hud.target.Get(),sentinel);
    const auto before=readback(d.Get(),c.Get(),hud.texture.Get());
    assert(FfxivPreviewMotion::Ensure(FfxivPreviewMotion::Data(),c.Get(),w,h));
    ComPtr<ID3D11RenderTargetView> mv;assert(SUCCEEDED(d->CreateRenderTargetView(FfxivPreviewMotion::Data().texture.Get(),nullptr,&mv)));
    s.width=w;s.height=h;s.inverted=true;s.nativeDepth=depth.texture;s.depthView=depth.view;
    for(unsigned i=0;i<2;++i){auto&slot=s.slots[i];slot.native=native[i].texture;slot.lastUsed=GetTickCount64();assert(CreateFeature(s,slot,c.Get(),w,h,true));}
    unsigned ready=0;const auto deadline=GetTickCount64()+60000;
    while(GetTickCount64()<deadline && ready<12){
        assert(SUCCEEDED(game_chain->Present(0,0)));
        bool success=true;
        for(unsigned i=0;i<2;++i){
            auto&slot=s.slots[i];slot.lastUsed=GetTickCount64();++s.serial;s.motion=true;
            const float z[]{i?.2f:.8f,0,0,0},motion[]{i?.125f:.25f,0,0,0};c->ClearRenderTargetView(depth.target.Get(),z);c->ClearRenderTargetView(mv.Get(),motion);
            if(depthCheck)c->UpdateSubresource(depth.texture.Get(),0,nullptr,capturedDepth.data(),w*4,0);
            bindWorld();
            checkWorld();
            Finish(s,c.Get(),native[i].texture.Get(),w,h);assert(slot.valid&&slot.effects);
            checkWorld();
            const auto pixels=readback(d.Get(),c.Get(),slot.composed.texture.Get());assert(abs(int(pixels[3])-64)<=1);
            if(!real)success&=abs(int(pixels[0])-(i?51:204))<=1&&abs(int(pixels[1])-(i?32:64))<=1&&abs(int(pixels[2])-(i?51:204))<=1;
            else {unsigned techniques=0;slot.effects->runtime->enumerate_techniques(nullptr,[&](auto*r,auto t){if(r->get_technique_state(t))++techniques;});success&=techniques>=(depthCheck?1u:2u);}
            c->CopySubresourceRegion(hud.texture.Get(),0,16+i*(w*2+16),16,0,slot.composed.texture.Get(),0,nullptr);
        }
        assert(s.slots[0].effects->runtime!=s.slots[1].effects->runtime);
        if(success)++ready;else ready=0;Sleep(10);
    }
    assert(ready==12);
    {
        const auto creator=pe::create;static unsigned failedAttempts=0;
        pe::create=[](reshade::api::device_api,void*,void*,void*,const char*,reshade::api::effect_runtime**){++failedAttempts;return false;};
        pe::Owner failedOwner;auto&slot=s.slots[0];
        for(unsigned attempt=0;attempt<2;++attempt)pe::render(failedOwner,d.Get(),c.Get(),slot.effectColour.texture.Get(),slot.effectDepth.view.Get(),slot.effectMotion.view.Get());
        pe::create=creator;
        assert(failedAttempts==1&&failedOwner&&!failedOwner->runtime&&!failedOwner->scratch&&!failedOwner->chain&&!failedOwner->linear&&!failedOwner->srgb);
        std::cout<<"PASS: failed effect initialization releases GPU storage and does not retry each frame\n";
    }
    const auto unicode=std::filesystem::path(u8"\u30c6\u30b9\u30c8-\u00e9");
    assert(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(pe::utf8(unicode).c_str())))==unicode);
    if(depthCheck){
        auto pixels=readback(d.Get(),c.Get(),s.slots[0].composed.texture.Get());
        std::ofstream out(directory/"depth-result.rgba",std::ios::binary);out.write(reinterpret_cast<char*>(pixels.data()),pixels.size());out.close();
        std::cout<<"Captured preview depth shader pixels saved: "<<pe::utf8(directory/"depth-result.rgba")<<'\n';
    }
    assert(GetModuleHandleW(L"ReshadeEffectShaderToggler.addon64")&&suppressed()>0&&forwarded()>main_before);
    const auto after=readback(d.Get(),c.Get(),hud.texture.Get());const UINT hw=w*4+64;
    for(UINT y=0;y<h*2+64;++y)for(UINT x=0;x<hw;++x){const bool inside=y>=16&&y<16+h*2&&((x>=16&&x<16+w*2)||(x>=32+w*2&&x<32+w*4));
        if(!inside)assert(!memcmp(before.data()+(size_t(y)*hw+x)*4,after.data()+(size_t(y)*hw+x)*4,4));}
    // Exercise production preset mirroring, including source-uniform exclusion
    // and fixed preview guide scale. The private view stands in for the main
    // runtime here; no game process is involved.
    std::ofstream config(directory/"ReShade.ini");config<<pe::current.config;config.close();
    pe::observed=0;pe::observe(s.slots[0].effects->runtime);
    assert(pe::current.preset.find("_MARTYSMODS_TAAU_SCALE=1.0")!=std::string::npos);
    if(!real){
        assert(pe::current.preset.find("Techniques=XIVRender_Guides@XIVRender_Guides.fx,Check@GuideCheck.fx")!=std::string::npos);
        std::cout<<"PASS: free guide provider pixels, shared motion and public surface interface; retained in preview without iMMERSE\n";
    }
    // Mixed presets must not propagate the short standard depth scale into
    // iMMERSE's shared normal/albedo guides, even without pre-existing sections.
    pe::Ini mixed;mixed[""]["Techniques"]="G@Glamayre_Fast_Effects.fx,R@MartysMods_RTGI_DIFFUSE.fx,XIVRender_Guides@XIVRender_Guides.fx";
    mixed["Glamayre_Fast_Effects.fx"]["PreprocessorDefinitions"]="RESHADE_DEPTH_MULTIPLIER=2,RESHADE_DEPTH_INPUT_IS_MIRRORED=1";
    pe::preview_definitions(mixed);
    assert(mixed[""]["PreprocessorDefinitions"].find("RESHADE_DEPTH_LINEARIZATION_FAR_PLANE=10.0")!=std::string::npos);
    assert(mixed["Glamayre_Fast_Effects.fx"]["PreprocessorDefinitions"].find("RESHADE_DEPTH_MULTIPLIER=1")!=std::string::npos);
    for(const auto effect:{"MartysMods_RTGI_DIFFUSE.fx","XIVRender_Guides.fx"})assert(mixed[effect]["PreprocessorDefinitions"].find("RESHADE_DEPTH_LINEARIZATION_FAR_PLANE=1000.0")!=std::string::npos);
    assert(pe::current.preset.find("OptiScaler_Hudless")==std::string::npos);
    const auto revision=pe::current.revision;pe::observed=0;pe::observe(s.slots[0].effects->runtime);assert(pe::current.revision==revision);
    // Settings changes and disable retire each private history behind its query.
    c->Flush();
    for(unsigned j=0;j<1000 && (s.slots[0].effects||s.slots[1].effects);++j){for(auto&slot:s.slots)if(slot.native)slot.lastUsed=GetTickCount64();bindWorld();Collect(s,c.Get(),GetTickCount64());checkWorld();Sleep(1);}
    assert(!s.slots[0].effects&&!s.slots[1].effects&&pe::live==0);
    // Reopen the view after a preset epoch; it owns a fresh runtime/history.
    for(unsigned j=0;j<20;++j){
        auto& slot=s.slots[0];slot.lastUsed=GetTickCount64();s.motion=true;++s.serial;
        bindWorld();Finish(s,c.Get(),native[0].texture.Get(),w,h);checkWorld();assert(slot.valid&&slot.effects&&slot.effects->runtime);Sleep(10);
    }
    if(GetEnvironmentVariableW(L"XIVRENDER_PREVIEW_CHURN_TEST",nullptr,0)){
        // Reproduce rapid preview closing/reopening and the main effects hotkey.
        // This exercises real ReShade resources; NGX above remains a fixture.
        for(unsigned cycle=0;cycle<24;++cycle){
            pe::current.active=true;pe::configure(true);xivrender::preview::configure(true,2);
            assert(FfxivPreviewMotion::Ensure(FfxivPreviewMotion::Data(),c.Get(),w,h));
            mv.Reset();assert(SUCCEEDED(d->CreateRenderTargetView(FfxivPreviewMotion::Data().texture.Get(),nullptr,&mv)));
            s.nativeDepth=depth.texture;s.depthView=depth.view;
            const float zero[4]{};c->ClearRenderTargetView(mv.Get(),zero);
            for(unsigned frame=0;frame<8;++frame){
                assert(SUCCEEDED(game_chain->Present(0,0)));
                for(unsigned i=0;i<2;++i){auto&slot=s.slots[i];slot.native=native[i].texture;slot.lastUsed=GetTickCount64();s.motion=true;++s.serial;
                    bindWorld();Finish(s,c.Get(),native[i].texture.Get(),w,h);checkWorld();assert(slot.valid&&slot.effects);}
                Sleep(5);
            }
            // Alternate global effects-off with fully closing both views.
            const bool close=cycle%2==0;pe::current.active=close;
            if(close){xivrender::preview::configure(false,2);pe::configure(false);}
            if(close){
                xivrender::d3d11_work::Guard nativeWork;
                bindWorld();xivrender::preview::draw(c.Get(),[]{});checkWorld();
                assert(s.slots[0].handle&&s.slots[1].handle&&s.slots[0].effects&&s.slots[1].effects);
            }
            c->Flush();const auto retire_deadline=GetTickCount64()+5000;
            while(GetTickCount64()<retire_deadline){
                for(auto&slot:s.slots)if(slot.native)slot.lastUsed=GetTickCount64();
                bindWorld();if(close)xivrender::preview::draw(c.Get(),[]{});else Collect(s,c.Get(),GetTickCount64());checkWorld();
                if(!s.slots[0].effects&&!s.slots[1].effects&&(!close||(!s.slots[0].handle&&!s.slots[1].handle)))break;
                Sleep(1);
            }
            assert(!s.slots[0].effects&&!s.slots[1].effects&&pe::live==0);
            if(s.slots[0].effectColour.texture||s.slots[1].effectColour.texture){
                std::cerr<<"FAIL: disabled ReShade retains preview effect buffers\n";return 1;
            }
            assert(!close||(!s.slots[0].handle&&!s.slots[1].handle));
            assert(d->GetDeviceRemovedReason()==S_OK);
        }
        std::cout<<"PASS: 24 rapid two-view reopen/effects-toggle cycles, device healthy after retirement\n";
    }
    pe::configure(false);xivrender::preview::configure(false,2);c->Flush();
    for(unsigned j=0;j<1000&&s.slots[0].handle;++j){bindWorld();Service(c.Get());checkWorld();Sleep(1);}
    assert(!s.slots[0].handle&&!s.slots[1].handle&&!s.slots[0].effectDepth.texture);
    xivrender::preview::shutdown();
    if(std::filesystem::exists(directory/"XIVRender-preview"))for(const auto&entry:std::filesystem::directory_iterator(directory/"XIVRender-preview")){
        assert(!std::filesystem::exists(entry.path()/"Preset.ini")&&!std::filesystem::exists(entry.path()/"ReShade.ini")&&!std::filesystem::exists(entry.path()/"Cache"));
    }
    xivrender::mip::detach();
    assert(GetModuleHandleW(L"ReshadeEffectShaderToggler.addon64"));
    std::cout<<"PASS: REST remained loaded; private callbacks suppressed="<<suppressed()<<", main callbacks forwarded="<<forwarded()<<'\n';
    std::cout<<"PASS: "<<(real?"installed preset":"per-view guide pixels")<<", independent ReShade histories, alpha restored, surrounding HUD byte-identical, context restored, resources retired\n";
    // LoadLibrary reference is held until all D3D resources and effect owners retire.
    game_chain.Reset();DestroyWindow(window);FreeLibrary(host);return 0;
}
