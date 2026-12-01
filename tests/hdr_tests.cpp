#include "xivrender/hdr.hpp"
#include "xivrender/hdr_scene.hpp"
#include "xivrender/hdr_composition.hpp"
#include <d3dcompiler.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <cassert>
#include <array>
#include <cstring>
#include <cmath>
#include <iostream>
#include <stdexcept>
using Microsoft::WRL::ComPtr;
namespace {
void check(HRESULT hr) {
    if (FAILED(hr))
        throw std::runtime_error("HDR test D3D11 failure " + std::to_string(hr));
}
ComPtr<ID3D11Texture2D> image(ID3D11Device *d, unsigned w, unsigned h, DXGI_FORMAT fmt, unsigned flags,
                              const void *data = nullptr, unsigned pitch = 0) {
    D3D11_TEXTURE2D_DESC t{};
    t.Width = w;
    t.Height = h;
    t.Format = fmt;
    t.MipLevels = t.ArraySize = t.SampleDesc.Count = 1;
    t.BindFlags = flags;
    D3D11_SUBRESOURCE_DATA init{data, pitch, 0};
    ComPtr<ID3D11Texture2D> out;
    check(d->CreateTexture2D(&t, data ? &init : nullptr, &out));
    return out;
}
std::vector<unsigned char> read(ID3D11Device *d, ID3D11DeviceContext *c, ID3D11Texture2D *t, unsigned bpp) {
    D3D11_TEXTURE2D_DESC desc{};
    t->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> s;
    check(d->CreateTexture2D(&desc, nullptr, &s));
    c->CopyResource(s.Get(), t);
    D3D11_MAPPED_SUBRESOURCE map{};
    check(c->Map(s.Get(), 0, D3D11_MAP_READ, 0, &map));
    std::vector<unsigned char> bytes(desc.Width * desc.Height * bpp);
    for (unsigned y = 0; y < desc.Height; ++y)
        std::memcpy(bytes.data() + y * desc.Width * bpp,
                    static_cast<unsigned char *>(map.pData) + y * map.RowPitch, desc.Width * bpp);
    c->Unmap(s.Get(), 0);
    return bytes;
}
float half(std::uint16_t h) {
    int e = (h >> 10) & 31;
    float f = float(h & 1023) / 1024;
    return std::copysign(e ? std::ldexp(1 + f, e - 15) : std::ldexp(f, -14), h & 0x8000 ? -1.f : 1.f);
}
void preview_coverage(ID3D11Device *d, ID3D11DeviceContext *c) {
    using namespace xivrender;
    constexpr char fixture[] =
        "Texture2D<float4> Source:register(t0);"
        "float4 VS(uint i:SV_VertexID):SV_Position{float2 uv=float2((i<<1)&2,i&2);return float4(uv*float2(2,-2)+float2(-1,1),0,1);}"
        "float4 PS(float4 p:SV_Position):SV_Target{return Source.Load(int3(0,0,0));}";
    ComPtr<ID3DBlob> code;
    ComPtr<ID3D11VertexShader> vs;ComPtr<ID3D11PixelShader> panel,preview,portrait;
    check(D3DCompile(fixture,sizeof(fixture),nullptr,nullptr,nullptr,"VS","vs_5_0",0,0,&code,nullptr));
    check(d->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&vs));code.Reset();
    check(D3DCompile(fixture,sizeof(fixture),nullptr,nullptr,nullptr,"PS","ps_5_0",0,0,&code,nullptr));
    for(auto shader:{panel.GetAddressOf(),preview.GetAddressOf(),portrait.GetAddressOf()})check(d->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,shader));
    hdr::ui::Tag(panel.Get(),3865947726u);
    // Confirmed engine CharaView display shader, previously absent from UI coverage.
    hdr::ui::Tag(preview.Get(),2067850010u);
    hdr::ui::Tag(portrait.Get(),1823062889u);
    std::array<float,4> colour{.3f,.3f,.3f,.5f};
    auto source=image(d,1,1,DXGI_FORMAT_R32G32B32A32_FLOAT,D3D11_BIND_SHADER_RESOURCE,colour.data(),16);
    auto target=image(d,640,360,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_RENDER_TARGET);
    ComPtr<ID3D11ShaderResourceView> srv;ComPtr<ID3D11RenderTargetView> rtv;
    check(d->CreateShaderResourceView(source.Get(),nullptr,&srv));check(d->CreateRenderTargetView(target.Get(),nullptr,&rtv));
    D3D11_BLEND_DESC blend{};auto&b=blend.RenderTarget[0];b.BlendEnable=TRUE;b.SrcBlend=D3D11_BLEND_SRC_ALPHA;
    b.DestBlend=D3D11_BLEND_INV_SRC_ALPHA;b.BlendOp=b.BlendOpAlpha=D3D11_BLEND_OP_ADD;
    b.SrcBlendAlpha=D3D11_BLEND_ONE;b.DestBlendAlpha=D3D11_BLEND_ZERO;b.RenderTargetWriteMask=15;
    ComPtr<ID3D11BlendState> transparent;check(d->CreateBlendState(&blend,&transparent));
    D3D11_RASTERIZER_DESC rd{};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.ScissorEnable=TRUE;
    ComPtr<ID3D11RasterizerState> raster;check(d->CreateRasterizerState(&rd,&raster));
    c->ClearState();hdr::ui::Reset();
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);c->VSSetShader(vs.Get(),nullptr,0);
    c->PSSetShaderResources(0,1,srv.GetAddressOf());c->OMSetRenderTargets(1,rtv.GetAddressOf(),nullptr);
    c->RSSetState(raster.Get());
    D3D11_VIEWPORT vp{0,0,640,360,0,1};D3D11_RECT rect{0,0,640,360};
    c->RSSetViewports(1,&vp);c->RSSetScissorRects(1,&rect);
    c->PSSetShader(panel.Get(),nullptr,0);c->OMSetBlendState(transparent.Get(),nullptr,~0u);
    const auto draw=[&]{c->Draw(3,0);};hdr::ui::BeforeDraw(c,draw);draw();
    // Opaque CharaView draw must erase background transmission despite the
    // texture's alpha, while respecting native viewport and clipping.
    vp={100,40,200,200,0,1};rect={120,60,280,220};c->RSSetViewports(1,&vp);c->RSSetScissorRects(1,&rect);
    c->PSSetShader(preview.Get(),nullptr,0);c->OMSetBlendState(nullptr,nullptr,~0u);
    hdr::ui::BeforeDraw(c,draw);draw();
    // Portraits use the normal UI path: opaque interiors and antialiased edge
    // alpha must both survive. No global force-opaque shader is appropriate.
    vp={320,40,200,200,0,1};rect={320,40,520,240};c->RSSetViewports(1,&vp);c->RSSetScissorRects(1,&rect);
    colour[3]=1;c->UpdateSubresource(source.Get(),0,nullptr,colour.data(),16,0);
    c->PSSetShader(portrait.Get(),nullptr,0);c->OMSetBlendState(transparent.Get(),nullptr,~0u);
    hdr::ui::BeforeDraw(c,draw);draw();
    auto bytes=read(d,c,hdr::ui::State().current->texture.Get(),1);
    const auto at=[&](unsigned x,unsigned y){return unsigned(bytes[y*640+x]);};
    if(at(150,100)!=0)throw std::runtime_error("CharaView HDR mask leaks world through opaque preview");
    assert(at(350,100)==0&&at(110,100)>=127&&at(110,100)<=128&&at(550,100)==at(110,100));
    // The mask replay must not replace the native target or blend state.
    ComPtr<ID3D11RenderTargetView> restored;ComPtr<ID3D11BlendState> restoredBlend;
    c->OMGetRenderTargets(1,&restored,nullptr);c->OMGetBlendState(&restoredBlend,nullptr,nullptr);
    assert(restored==rtv&&restoredBlend==transparent);
    // Run the production HDR composition against the captured mask. A sharp
    // background lighting boundary must disappear inside the preview while
    // remaining visible through the deliberately transparent panel.
    constexpr char compose[]=XIVRENDER_HDR_COMPOSITION_HLSL
        "Texture2D<float> M:register(t0);RWTexture2D<float4> Out:register(u0);"
        "[numthreads(4,1,1)]void Main(uint3 p:SV_DispatchThreadID){"
        "float t=p.x<2?1.0/255.0:M.Load(int3(550,100,0)),v=(p.x&1)?8:2;"
        "Out[p.xy]=float4(hdr_compose(float3(.3,.3,.3),v.xxx,float3(.2,.2,.2),t,float3(.3,.3,.3),0,203,1000),1);}";
    code.Reset();check(D3DCompile(compose,sizeof(compose),nullptr,nullptr,nullptr,"Main","cs_5_0",0,0,&code,nullptr));
    ComPtr<ID3D11ComputeShader> cs;check(d->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&cs));
    auto output=image(d,4,1,DXGI_FORMAT_R32G32B32A32_FLOAT,D3D11_BIND_UNORDERED_ACCESS);
    ComPtr<ID3D11UnorderedAccessView> uav;check(d->CreateUnorderedAccessView(output.Get(),nullptr,&uav));
    auto mask=hdr::ui::Mask(d,640,360);assert(mask);
    c->CSSetShader(cs.Get(),nullptr,0);c->CSSetShaderResources(0,1,mask.GetAddressOf());c->CSSetUnorderedAccessViews(0,1,uav.GetAddressOf(),nullptr);c->Dispatch(1,1,1);
    c->CSSetUnorderedAccessViews(0,0,nullptr,nullptr);c->ClearState();
    const auto composed=read(d,c,output.Get(),16);std::array<float,16> values{};memcpy(values.data(),composed.data(),composed.size());
    assert(std::abs(values[0]-values[4])<.0001f&&values[12]>values[8]+10);
    c->ClearState();hdr::ui::Reset();
    std::cout<<"PASS: CharaView and portrait HDR coverage opaque, transparent panels and clipping preserved\n";
}
} // namespace
// Exercise the production capture -> SR boundary -> SDR compatibility image ->
// final output. Extended Rec.709 needs negative components for wide-gamut colour.
static double dice_reference(double nits, double peak) {
    const auto pq = [](double n) {
        const double p = std::pow(n / 10000., 2610./16384.);
        return std::pow((3424./4096. + (2413./128.)*p)/(1 + (2392./128.)*p), 2523./32.);
    };
    if (nits <= .33*peak) return nits;
    const auto start = pq(.33*peak), span = pq(peak) - start;
    const auto mapped = start - span * std::expm1(-(pq(nits) - start)/span);
    const auto p = std::pow(mapped, 32./2523.);
    return 10000*std::pow((p-3424./4096.)/(2413./128.-(2392./128.)*p), 16384./2610.);
}

static void wide_gamut(ID3D11Device *d, ID3D11DeviceContext *c) {
    using namespace xivrender;
    hdr::shutdown();
    Settings cfg;cfg.hdr.enabled=true;cfg.hdr.renodx_grade=false;cfg.hdr.output=HdrOutput::ScRgb16Float;
    hdr::configure(cfg,true);
    constexpr unsigned width=8;
    const std::array<std::array<float,4>,width> linear{{
        {-.10f,.30f,-.02f,1},{.40f,-.02f,-.005f,1},{.25f,.25f,.25f,1},{2,2,2,1},
        {.10f,.20f,.05f,1},{0,0,0,1},{-.10f,.30f,-.02f,1},{.40f,-.02f,-.005f,1}}};
    std::array<std::array<float,4>,width> encoded{},native_pixels{};
    for(unsigned x=0;x<width;++x) {
        encoded[x][3]=native_pixels[x][3]=1;
        for(unsigned k=0;k<3;++k) {
            const float v=linear[x][k];encoded[x][k]=std::copysign(std::pow(std::abs(v),1/2.2f),v);
            const float positive=std::clamp(v,0.f,1.f);
            native_pixels[x][k]=positive<=.0031308f?positive*12.92f:1.055f*std::pow(positive,1/2.4f)-.055f;
        }
    }
    auto native=image(d,width,1,DXGI_FORMAT_R32G32B32A32_FLOAT,D3D11_BIND_SHADER_RESOURCE,native_pixels.data(),width*16);
    auto slot=std::make_shared<hdr::scene::Slot>();slot->width=width;slot->height=1;slot->crop={0,0,float(width),1};
    slot->reference=native;
    slot->hdr=image(d,width,1,DXGI_FORMAT_R32G32B32A32_FLOAT,D3D11_BIND_SHADER_RESOURCE,encoded.data(),width*16);
    check(d->CreateShaderResourceView(slot->hdr.Get(),nullptr,&slot->srv));
    hdr::scene::State().aliases[native.Get()]={native,slot};
    hdr::DlssInput input;assert(hdr::prepare_dlss(c,native.Get(),width,1,0,0,width,1,input));
    assert(hdr::encode_dlss(c));
    c->CopyResource(input.output.Get(),input.color.Get());assert(hdr::begin_nr(c));
    auto sdr=image(d,width,1,DXGI_FORMAT_R16G16B16A16_FLOAT,D3D11_BIND_SHADER_RESOURCE);
    assert(hdr::finish_dlss(c,sdr.Get(),width,1,0,0));
    auto fp16=image(d,width,1,DXGI_FORMAT_R16G16B16A16_FLOAT,D3D11_BIND_RENDER_TARGET);
    auto pq=image(d,width,1,DXGI_FORMAT_R10G10B10A2_UNORM,D3D11_BIND_RENDER_TARGET);
    ComPtr<ID3D11RenderTargetView> float_rtv,pq_rtv;
    check(d->CreateRenderTargetView(fp16.Get(),nullptr,&float_rtv));check(d->CreateRenderTargetView(pq.Get(),nullptr,&pq_rtv));
    const auto decode_pq=[](double value){const double p=std::pow(value,32./2523);return 10000*std::pow(std::max(p-3424./4096,0.)/(2413./128-2392./128*p),16384./2610);};
    std::vector<unsigned char> clean;
    for(bool grading:{false,true}) {
    cfg.hdr.saturation=grading?1.4f:1.f;cfg.hdr.vibrance=grading?.2f:0.f;hdr::configure(cfg);
    // Reset the before-effects snapshot for each independent comparison.
    hdr::finish_frame();assert(hdr::finish_dlss(c,sdr.Get(),width,1,0,0));
    for(bool identity_effect:{false,true}) {
        if(identity_effect)hdr::begin_effects(sdr.Get());
        assert(hdr::present(c,sdr.Get(),float_rtv.Get(),width,1,false));
        auto bytes=read(d,c,fp16.Get(),8);
        if(!identity_effect)clean=bytes;
        else if(bytes!=clean)throw std::runtime_error("Identity ReShade loses extended HDR colour channels");
        assert(hdr::present(c,sdr.Get(),pq_rtv.Get(),width,1,true));auto pq_bytes=read(d,c,pq.Get(),4);
        for(unsigned x=0;x<width;++x) {
            std::array<std::uint16_t,4> bits{};std::memcpy(bits.data(),bytes.data()+8*x,8);
            std::array<float,3> rgb{};for(unsigned k=0;k<3;++k)rgb[k]=half(bits[k])*80;
            if(x<3) {
                const auto &v=linear[x];
                std::array<double,3> expected{203*(.627404*v[0]+.329282*v[1]+.043314*v[2]),
                    203*(.069097*v[0]+.919540*v[1]+.011362*v[2]),203*(.016391*v[0]+.088013*v[1]+.895595*v[2])};
                // Independent reference for the OptiScaler BT.2020 grading rule.
                const double y=.2627*expected[0]+.6780*expected[1]+.0593*expected[2];
                const double high=*std::max_element(expected.begin(),expected.end()),low=*std::min_element(expected.begin(),expected.end());
                double amount=cfg.hdr.saturation*(1+cfg.hdr.vibrance*(1-std::clamp((high-low)/std::max(high,1e-6),0.,1.)));
                for(auto value:expected) {
                    const double chroma=value-y;
                    if(chroma>1e-6)amount=std::min(amount,(1000-y)/chroma);
                    if(chroma<-1e-6)amount=std::min(amount,-y/chroma);
                }
                for(auto &value:expected)value=y+(value-y)*amount;
                const double actual[]{.627404*rgb[0]+.329282*rgb[1]+.043314*rgb[2],.069097*rgb[0]+.919540*rgb[1]+.011362*rgb[2],.016391*rgb[0]+.088013*rgb[1]+.895595*rgb[2]};
                for(unsigned k=0;k<3;++k)
                    // Capture, SR colour-space round trip and presentation each
                    // quantize to FP16. Keep the accumulated bound below .25 nit.
                    if(std::abs(actual[k]-expected[k])>.25)throw std::runtime_error("HDR output differs from BT.2020 reference: patch="+std::to_string(x)+" channel="+std::to_string(k)+" actual="+std::to_string(actual[k])+" expected="+std::to_string(expected[k]));
                if(!grading && x==0 && rgb[0]>=0)throw std::runtime_error("scRGB output lost negative wide-gamut channel");
            }
            const double wide[]{.627404*rgb[0]+.329282*rgb[1]+.043314*rgb[2],.069097*rgb[0]+.919540*rgb[1]+.011362*rgb[2],.016391*rgb[0]+.088013*rgb[1]+.895595*rgb[2]};
            std::uint32_t packed=0;std::memcpy(&packed,pq_bytes.data()+4*x,4);
            for(unsigned k=0;k<3;++k) {
                const double nits=decode_pq(double((packed>>(10*k))&1023)/1023);
                if(std::abs(nits-wide[k])>std::max(.15,wide[k]*.015))throw std::runtime_error("PQ/scRGB colour mismatch beyond output quantization");
            }
        }
    }
    }
    // Sweep the overlay's peak setting on a fixed 2x scene highlight. Read
    // the actual output formats, including PQ quantization and FP16 rounding.
    cfg.hdr.saturation = 1;
    cfg.hdr.vibrance = 0;
    bool peak_response = true;
    for (const float peak : {203.f, 400.f, 1000.f, 2000.f, 4000.f}) {
        cfg.hdr.peak_nits = peak;
        hdr::configure(cfg);
        assert(hdr::present(c, sdr.Get(), float_rtv.Get(), width, 1, false));
        assert(hdr::present(c, sdr.Get(), pq_rtv.Get(), width, 1, true));
        const auto fp = read(d, c, fp16.Get(), 8);
        const auto packed = read(d, c, pq.Get(), 4);
        for (unsigned x : {2u, 3u}) {
            std::uint16_t bits;
            std::uint32_t pixel;
            std::memcpy(&bits, fp.data() + x * 8, sizeof(bits));
            std::memcpy(&pixel, packed.data() + x * 4, sizeof(pixel));
            const double sc = half(bits) * 80;
            const double pq_nits = decode_pq((pixel & 1023) / 1023.);
            const double expected = x == 2 ? 50.75 : dice_reference(406, peak);
            if (x == 3)
                std::cout << "Peak " << peak << ": scRGB " << sc << ", PQ " << pq_nits << " nits\n";
            peak_response &= std::abs(sc - expected) < 1 && std::abs(pq_nits - expected) < expected * .012;
        }
    }
    if (!peak_response) throw std::runtime_error("Live peak response differs from calibrated highlight range");
    cfg.hdr.renodx_grade = true;
    cfg.hdr.peak_nits = 1000;
    hdr::configure(cfg);
    assert(hdr::present(c, sdr.Get(), float_rtv.Get(), width, 1, false));
    auto graded = read(d,c,fp16.Get(),8);
    for (unsigned x : {2u,3u}) {
        double contrast=.18*std::pow(linear[x][0]/.18,1.1);
        double t=std::clamp(std::log(contrast/.18)/std::log(1/.18),0.,1.);
        t=t*t*t*(t*(t*6-15)+10);
        const auto expected=dice_reference(203*std::lerp(contrast,.18*std::pow(contrast/.18,1.1),t),1000);
        std::uint16_t sample;
        std::memcpy(&sample,graded.data()+x*8,2);
        if(std::abs(half(sample)*80-expected)>1)
            throw std::runtime_error("RenoDX reference grade diffuse/highlight mismatch");
    }
    hdr::shutdown();
    std::cout<<"PASS: signed scene colour, identity ReShade, real PQ10/scRGB16 textures and colour equivalence\n";
}
static void scene_gamut(ID3D11Device *d, ID3D11DeviceContext *c) {
    using namespace xivrender::hdr::scene;
    constexpr char vertex[]="void Main(uint i:SV_VertexID,out float4 p:SV_Position,out float2 uv:TEXCOORD0){p=float4(i==2?3:-1,i==1?3:-1,0,1);uv=.5;}";
    ComPtr<ID3DBlob> code;check(D3DCompile(vertex,sizeof(vertex),nullptr,nullptr,nullptr,"Main","vs_5_0",0,0,&code,nullptr));
    ComPtr<ID3D11VertexShader> vs;check(d->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&vs));
    const std::array<float,4> colour{-.125f,.375f,-.0625f,.5f};
    auto input=image(d,1,1,DXGI_FORMAT_R32G32B32A32_FLOAT,D3D11_BIND_SHADER_RESOURCE,colour.data(),16);
    auto output=image(d,1,1,DXGI_FORMAT_R32G32B32A32_FLOAT,D3D11_BIND_RENDER_TARGET);
    const float lut_values[]{0,0,0,0,1,1,1,1};
    auto lut=image(d,2,1,DXGI_FORMAT_R32G32B32A32_FLOAT,D3D11_BIND_SHADER_RESOURCE,lut_values,32);
    ComPtr<ID3D11ShaderResourceView> input_srv,lut_srv;ComPtr<ID3D11RenderTargetView> rtv;
    check(d->CreateShaderResourceView(input.Get(),nullptr,&input_srv));check(d->CreateShaderResourceView(lut.Get(),nullptr,&lut_srv));
    check(d->CreateRenderTargetView(output.Get(),nullptr,&rtv));
    D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sd.MaxLOD=D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> sampler;check(d->CreateSamplerState(&sd,&sampler));
    const std::array<float,12> identity{1,0,0,0,0,1,0,0,0,0,1,0};
    const std::array<float,4> lut_params{.5f,.25f,0,0},dark_params{};
    const auto buffer=[&](const void *data,UINT size){D3D11_BUFFER_DESC desc{};desc.ByteWidth=size;desc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;D3D11_SUBRESOURCE_DATA init{data,0,0};ComPtr<ID3D11Buffer> b;check(d->CreateBuffer(&desc,&init,&b));return b;};
    auto filter=buffer(identity.data(),48),params=buffer(lut_params.data(),16),dark=buffer(dark_params.data(),16);
    const void *shaders[]{PostTonemapPreLUT_0xF8F57F0A,LUT_0x27EBC404,LUT_0x1F264D17};
    const size_t lengths[]{sizeof(PostTonemapPreLUT_0xF8F57F0A),sizeof(LUT_0x27EBC404),sizeof(LUT_0x1F264D17)};
    for(unsigned i=0;i<3;++i) {
        c->ClearState();ComPtr<ID3D11PixelShader> ps;check(d->CreatePixelShader(shaders[i],lengths[i],nullptr,&ps));
        ID3D11ShaderResourceView *views[]{input_srv.Get(),lut_srv.Get()};ID3D11SamplerState *samplers[]{sampler.Get(),sampler.Get()};
        ID3D11Buffer *constants[]{filter.Get(),filter.Get(),params.Get(),dark.Get()};
        c->VSSetShader(vs.Get(),nullptr,0);c->PSSetShader(ps.Get(),nullptr,0);c->PSSetShaderResources(0,2,views);c->PSSetSamplers(0,2,samplers);c->PSSetConstantBuffers(0,4,constants);
        c->OMSetRenderTargets(1,rtv.GetAddressOf(),nullptr);D3D11_VIEWPORT vp{0,0,1,1,0,1};c->RSSetViewports(1,&vp);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);c->Draw(3,0);c->ClearState();
        auto bytes=read(d,c,output.Get(),16);std::array<float,4> result{};std::memcpy(result.data(),bytes.data(),16);
        for(unsigned k=0;k<4;++k)if(std::abs(result[k]-colour[k])>.0001f){std::cerr<<"Scene stage "<<i<<" channel "<<k<<" actual="<<result[k]<<" expected="<<colour[k]<<"\n";throw std::runtime_error("Embedded scene shader clips signed colour or alters alpha");}
    }
    std::cout<<"PASS: three embedded post-tonemap/LUT shaders retain signed gamut and alpha\n";
}
// Native F8F57F0A is a texture sample followed by mov_sat. Run the original
// draw and the production capture with no preceding stage 1 in the graph.
void native_clamp_input(ID3D11Device *d, ID3D11DeviceContext *c) {
    using namespace xivrender;
    Settings cfg;
    cfg.hdr.enabled = true;
    hdr::configure(cfg, true);
    constexpr char shader[] =
        "Texture2D t:register(t0); SamplerState s:register(s0);"
        "void VS(uint i:SV_VertexID,out float4 p:SV_Position,out float2 uv:TEXCOORD0){"
        "p=float4(i==2?3:-1,i==1?3:-1,0,1);uv=.5;}"
        "float4 PS(float4 p:SV_Position,float2 uv:TEXCOORD0):SV_Target{return saturate(t.Sample(s,uv));}";
    ComPtr<ID3DBlob> code;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    check(D3DCompile(shader,sizeof(shader),nullptr,nullptr,nullptr,"VS","vs_5_0",0,0,&code,nullptr));
    check(d->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&vs));
    code.Reset();
    check(D3DCompile(shader,sizeof(shader),nullptr,nullptr,nullptr,"PS","ps_5_0",0,0,&code,nullptr));
    check(d->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&ps));
    hdr::scene::Tag(ps.Get(),0xf8f57f0a);
    D3D11_SAMPLER_DESC sd{};
    sd.Filter=D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
    ComPtr<ID3D11SamplerState> sampler;
    check(d->CreateSamplerState(&sd,&sampler));
    auto target=image(d,640,360,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE);
    ComPtr<ID3D11RenderTargetView> rtv;
    check(d->CreateRenderTargetView(target.Get(),nullptr,&rtv));
    for (bool recorded : {false,true}) {
        for (bool floating : {true,false}) {
            const std::array<std::uint16_t,4> bright{0x4000,0x4000,0x4000,0x3c00};
            auto input=image(d,1,1,floating?DXGI_FORMAT_R16G16B16A16_FLOAT:DXGI_FORMAT_R8G8B8A8_UNORM,
                             D3D11_BIND_SHADER_RESOURCE,bright.data(),floating?8:4);
            ComPtr<ID3D11ShaderResourceView> srv;
            check(d->CreateShaderResourceView(input.Get(),nullptr,&srv));
            c->ClearState();
            c->VSSetShader(vs.Get(),nullptr,0);
            c->PSSetShader(ps.Get(),nullptr,0);
            c->PSSetSamplers(0,1,sampler.GetAddressOf());
            c->PSSetShaderResources(0,1,srv.GetAddressOf());
            c->OMSetRenderTargets(1,rtv.GetAddressOf(),nullptr);
            D3D11_VIEWPORT vp{0,0,640,360,0,1};
            c->RSSetViewports(1,&vp);
            c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            const auto draw=[&]{c->Draw(3,0);};
            draw();
            hdr::scene::Graph graph;
            hdr::scene::AfterDraw(c,draw,recorded?&graph:nullptr);
            if (recorded) hdr::scene::Publish(graph);
            c->ClearState();
            const auto captured=hdr::scene::Find(target.Get());
            assert(bool(captured)==floating);
            if (captured) {
                const auto bytes=read(d,c,captured->hdr.Get(),8);
                std::uint16_t red;
                std::memcpy(&red,bytes.data(),2);
                assert(half(red)==2 && read(d,c,captured->reference.Get(),4)[0]==255);
            }
            hdr::finish_frame();
        }
    }
    hdr::shutdown();
}
int main() {
    try {
        using namespace xivrender;
        {
            Settings manual;
            manual.hdr.enabled = true;
            manual.hdr.peak_nits = 1200;
            auto automatic = manual;
            automatic.hdr.automatic_display = true;
            hdr::configure(automatic, true);
            assert(!hdr::options().enabled);
            hdr::set_display({true, true, 12, 655});
            for (auto fg : {FrameGeneration::Off, FrameGeneration::FsrFG, FrameGeneration::DlssG, FrameGeneration::XeFG}) {
                automatic.fg.enabled = fg != FrameGeneration::Off;
                automatic.fg.backend = fg;
                hdr::configure(automatic);
                const auto selected = hdr::options();
                assert(selected == hdr::display_settings(automatic));
                assert(selected.enabled && selected.peak_nits == 655);
                assert((selected.output == HdrOutput::ScRgb16Float) ==
                    (fg == FrameGeneration::Off || fg == FrameGeneration::FsrFG));
            }
            automatic.fg.enabled = false;
            hdr::configure(automatic);
            hdr::set_display({true, true, 10, 150});
            assert(hdr::options().output == HdrOutput::Pq10 && hdr::options().paper_white_nits == 150);
            hdr::set_display({true, true, 10, NAN});
            assert(hdr::options().peak_nits == 1200 && hdr::options().paper_white_nits == 203);
            hdr::set_display({true, false, 8, 80});
            assert(!hdr::options().enabled);
            hdr::configure(manual);
            assert(hdr::options() == manual.hdr);
        }
        ComPtr<ID3D11Device> d;
        ComPtr<ID3D11DeviceContext> c;
        check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d,
                                nullptr, &c));
        native_clamp_input(d.Get(),c.Get());
        preview_coverage(d.Get(),c.Get());
        scene_gamut(d.Get(),c.Get());
        wide_gamut(d.Get(),c.Get());
        {
            constexpr char source[] =
                XIVRENDER_HDR_COMPOSITION_HLSL "RWTexture2D<float4> Out:register(u0);[numthreads(3,1,1)]void "
                                               "Main(uint3 p:SV_DispatchThreadID){"
                                               "float before=p.x==2?.25:.5,after=p.x==2?.5:.25;"
                                               "Out[p.xy]=float4(hdr_compose(after.xxx,float3(8,8,8),before."
                                               "xxx,1,before.xxx,p.x!=1,200,1000),1);}";
            ComPtr<ID3DBlob> code;
            check(D3DCompile(source, sizeof(source), nullptr, nullptr, nullptr, "Main", "cs_5_0", 0, 0, &code,
                             nullptr));
            ComPtr<ID3D11ComputeShader> cs;
            check(d->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &cs));
            auto output = image(d.Get(), 3, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_BIND_UNORDERED_ACCESS);
            ComPtr<ID3D11UnorderedAccessView> uav;
            check(d->CreateUnorderedAccessView(output.Get(), nullptr, &uav));
            ID3D11UnorderedAccessView *views[]{uav.Get()};
            c->CSSetShader(cs.Get(), nullptr, 0);
            c->CSSetUnorderedAccessViews(0, 1, views, nullptr);
            c->Dispatch(1, 1, 1);
            c->ClearState();
            auto bytes = read(d.Get(), c.Get(), output.Get(), 16);
            std::array<float, 12> samples{};
            std::memcpy(samples.data(), bytes.data(), bytes.size());
            const auto mapped = dice_reference(1600, 1000);
            assert(std::abs(samples[0] - mapped * .5) < .2);
            assert(std::abs(samples[4] - (mapped - 50)) < .2);
            assert(std::abs(samples[8] - mapped * 2) < .4);
        }
        // Graded hdr_dice must compress in BT.2020 and convert back to Rec.709
        // rather than multiplying Rec.709 channels by BT.2020 compression ratios.
        {
            constexpr char source[] =
                XIVRENDER_HDR_COMPOSITION_HLSL XIVRENDER_HDR_OUTPUT_HLSL
                "RWTexture2D<float4> Out:register(u0);[numthreads(2,1,1)]void Main(uint3 p:SV_DispatchThreadID){"
                "float3 c=hdr_dice(float3(2000,1000,0),1000,p.x);"
                "Out[p.xy]=float4(c,max(hdr_to2020(c).r,max(hdr_to2020(c).g,hdr_to2020(c).b)));}";
            ComPtr<ID3DBlob> code;
            check(D3DCompile(source, sizeof(source), nullptr, nullptr, nullptr, "Main", "cs_5_0", 0, 0, &code,
                             nullptr));
            ComPtr<ID3D11ComputeShader> cs;
            check(d->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &cs));
            auto output = image(d.Get(), 2, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_BIND_UNORDERED_ACCESS);
            ComPtr<ID3D11UnorderedAccessView> uav;
            check(d->CreateUnorderedAccessView(output.Get(), nullptr, &uav));
            ID3D11UnorderedAccessView *views[]{uav.Get()};
            c->CSSetShader(cs.Get(), nullptr, 0);
            c->CSSetUnorderedAccessViews(0, 1, views, nullptr);
            c->Dispatch(1, 1, 1);
            c->ClearState();
            auto bytes = read(d.Get(), c.Get(), output.Get(), 16);
            std::array<float, 8> s{};
            std::memcpy(s.data(), bytes.data(), bytes.size());
            assert(std::abs(s[0] - s[4]) < 1e-4f && std::abs(s[1] - s[5]) < 1e-4f &&
                   std::abs(s[2] - s[6]) < 1e-4f && s[7] <= 1000.5f);
        }
        Settings cfg;
        cfg.hdr.enabled = true;
        cfg.hdr.output = HdrOutput::ScRgb16Float;
        hdr::configure(cfg, true);
        std::array<std::array<float, 4>, 64> source{};
        for (auto &p : source)
            p = {1, 1, 1, 1};
        auto native = image(d.Get(), 8, 8, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_BIND_SHADER_RESOURCE,
                            source.data(), 8 * 16);
        // Both samples have identical clipped SDR (white). The real scene still
        // contains distinct 2x/8x lighting. A finished-SDR expansion cannot recover it.
        auto slot = std::make_shared<hdr::scene::Slot>();
        slot->width = slot->height = 8;
        slot->crop = {0, 0, 8, 8};
        slot->reference = native;
        for (unsigned y = 0; y < 8; ++y)
            for (unsigned x = 0; x < 8; ++x) {
                const float h = x < 4 ? 2.f : 8.f;
                source[y * 8 + x] = {std::pow(h, 1.f / 2.2f), std::pow(h, 1.f / 2.2f),
                                     std::pow(h, 1.f / 2.2f), 1};
            }
        slot->hdr = image(d.Get(), 8, 8, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_BIND_SHADER_RESOURCE,
                          source.data(), 8 * 16);
        check(d->CreateShaderResourceView(slot->hdr.Get(), nullptr, &slot->srv));
        hdr::scene::State().aliases[native.Get()] = {native, slot};
        hdr::DlssInput input;
        if (!hdr::prepare_dlss(c.Get(), native.Get(), 8, 8, 0, 0, 8, 8, input))
            throw std::runtime_error(hdr::status());
        auto data = read(d.Get(), c.Get(), input.color.Get(), 8);
        std::uint16_t left = 0, right = 0;
        std::memcpy(&left, data.data(), 2);
        std::memcpy(&right, data.data() + 7 * 8, 2);
        assert(std::abs(half(left) - 2) < .01f && std::abs(half(right) - 8) < .03f);
        assert(input.output.Get() != input.working.Get() && input.output.Get() != native.Get());
        // Model the native DLSS result, retaining its immutable output for history.
        assert(hdr::encode_dlss(c.Get()));
        c->CopyResource(input.output.Get(), input.color.Get());
        const auto original = read(d.Get(), c.Get(), input.output.Get(), 8);
        assert(hdr::begin_nr(c.Get()));
        auto sdr = image(d.Get(), 8, 8, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_SHADER_RESOURCE);
        assert(hdr::finish_dlss(c.Get(), sdr.Get(), 8, 8, 0, 0));
        assert(read(d.Get(), c.Get(), input.output.Get(), 8) == original);
        auto target = image(d.Get(), 8, 8, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_BIND_RENDER_TARGET);
        ComPtr<ID3D11RenderTargetView> rtv;
        check(d->CreateRenderTargetView(target.Get(), nullptr, &rtv));
        assert(hdr::present(c.Get(), sdr.Get(), rtv.Get(), 8, 8, false));
        auto answer = read(d.Get(), c.Get(), target.Get(), 16);
        std::array<float, 4> a{}, b{};
        std::memcpy(a.data(), answer.data(), 16);
        std::memcpy(b.data(), answer.data() + 7 * 16, 16);
        assert(std::isfinite(a[0]) && a[0] > cfg.hdr.paper_white_nits / 80 && b[0] > a[0] &&
               b[0] < cfg.hdr.peak_nits / 80);
        // Exercise a live peak change through the actual output pixel shader.
        // Test the same bright scene in both encodings without recreating it.
        const float saved_peak = cfg.hdr.peak_nits;
        for (bool pq : {false, true}) {
            float measured[2]{};
            for (int i = 0; i < 2; ++i) {
                cfg.hdr.peak_nits = i ? 2000.f : 400.f;
                hdr::configure(cfg);
                assert(hdr::present(c.Get(), sdr.Get(), rtv.Get(), 8, 8, pq));
                const auto pixels = read(d.Get(), c.Get(), target.Get(), 16);
                std::memcpy(&measured[i], pixels.data() + 7 * 16, sizeof(float));
            }
            assert(measured[1] > measured[0] + .01f);
        }
        cfg.hdr.peak_nits = saved_peak;
        hdr::configure(cfg);
        // An opaque UI pixel must entirely reject world highlights. Native UI stays
        // at its own paper-white range, even over a very bright background.
        std::array<std::uint8_t, 64> mask{};
        auto ui_slot = std::make_shared<hdr::ui::Slot>();
        ui_slot->width = ui_slot->height = 8;
        ui_slot->texture =
            image(d.Get(), 8, 8, DXGI_FORMAT_R8_UNORM, D3D11_BIND_SHADER_RESOURCE, mask.data(), 8);
        hdr::ui::State().current = ui_slot;
        const std::array<std::uint16_t, 4> gray{0x3800, 0x3800, 0x3800, 0x3c00};
        std::array<std::array<std::uint16_t, 4>, 64> ui_pixels;
        ui_pixels.fill(gray);
        c->UpdateSubresource(sdr.Get(), 0, nullptr, ui_pixels.data(), 8 * 8, 0);
        assert(hdr::present(c.Get(), sdr.Get(), rtv.Get(), 8, 8, false));
        answer = read(d.Get(), c.Get(), target.Get(), 16);
        std::memcpy(a.data(), answer.data(), 16);
        std::memcpy(b.data(), answer.data() + 7 * 16, 16);
        const float gray_nits = std::pow(.5f, 2.2f) * cfg.hdr.paper_white_nits;
        assert(std::abs(a[0] - gray_nits / 80) < .001f && std::abs(b[0] - a[0]) < .000001f);
        cfg.hdr.peak_nits = 4000;
        hdr::configure(cfg);
        assert(hdr::present(c.Get(), sdr.Get(), rtv.Get(), 8, 8, false));
        assert(read(d.Get(), c.Get(), target.Get(), 16) == answer);
        cfg.hdr.peak_nits = saved_peak;
        // Live controls must affect actual GPU output without startup/recreation.
        const float original_gray = a[0];
        cfg.hdr.paper_white_nits = 300;
        cfg.hdr.ui_white_nits = 120;
        hdr::configure(cfg);
        assert(hdr::present(c.Get(), sdr.Get(), rtv.Get(), 8, 8, false));
        answer = read(d.Get(), c.Get(), target.Get(), 16);
        std::memcpy(a.data(), answer.data(), 16);
        // Opaque UI must follow independent UI brightness (120 nits), not scene Paper white (300 nits).
        assert(std::abs(a[0] / original_gray - 120.f / 203.f) < .002f);
        cfg.hdr.ui_white_nits = 300;
        hdr::configure(cfg);
        assert(hdr::present(c.Get(), sdr.Get(), rtv.Get(), 8, 8, false));
        answer = read(d.Get(), c.Get(), target.Get(), 16);
        std::memcpy(a.data(), answer.data(), 16);
        assert(std::abs(a[0] / original_gray - 300.f / 203.f) < .002f);
        ui_pixels.fill({0x3a00, 0x3400, 0x3000, 0x3c00});
        c->UpdateSubresource(sdr.Get(), 0, nullptr, ui_pixels.data(), 8 * 8, 0);
        cfg.hdr.saturation = 0;
        hdr::configure(cfg);
        assert(hdr::present(c.Get(), sdr.Get(), rtv.Get(), 8, 8, false));
        answer = read(d.Get(), c.Get(), target.Get(), 16);
        std::memcpy(a.data(), answer.data(), 16);
        assert(std::abs(a[0] - a[1]) < 1e-5f && std::abs(a[1] - a[2]) < 1e-5f);
        cfg.hdr.paper_white_nits = 203;
        cfg.hdr.ui_white_nits = 203;
        cfg.hdr.saturation = 1;
        hdr::configure(cfg);
        // Unmasked opaque dark HUD panel without ReShade effects must not bleed
        // bright world HDR highlights through.
        hdr::ui::State().current.reset();
        hdr::finish_dlss(c.Get(), sdr.Get(), 8, 8, 0, 0);
        {
            std::array<std::array<std::uint16_t, 4>, 64> screen{};
            screen.fill(gray);
            c->UpdateSubresource(sdr.Get(), 0, nullptr, screen.data(), 8 * 8, 0);
            assert(hdr::present(c.Get(), sdr.Get(), rtv.Get(), 8, 8, false));
            answer = read(d.Get(), c.Get(), target.Get(), 16);
            std::memcpy(a.data(), answer.data(), 16);
            std::memcpy(b.data(), answer.data() + 7 * 16, 16);
            assert(std::abs(a[0] - gray_nits / 80) < .002f && std::abs(b[0] - a[0]) < .002f);
        }
        // Effects see that bounded proxy. An identity effect must preserve HDR.
        hdr::finish_dlss(c.Get(), sdr.Get(), 8, 8, 0, 0);
        hdr::begin_effects(sdr.Get());
        assert(hdr::present(c.Get(), sdr.Get(), rtv.Get(), 8, 8, false));
        answer = read(d.Get(), c.Get(), target.Get(), 16);
        std::memcpy(a.data(), answer.data(), 16);
        std::memcpy(b.data(), answer.data() + 7 * 16, 16);
        assert(b[0] > a[0] && a[0] > 2);
        // Unmasked black loading screen / fade curtain with ReShade effects must
        // not bleed bright world HDR highlights through.
        {
            const std::array<std::uint16_t, 4> black_px{0, 0, 0, 0x3c00};
            std::array<std::array<std::uint16_t, 4>, 64> screen{};
            screen.fill(black_px);
            c->UpdateSubresource(sdr.Get(), 0, nullptr, screen.data(), 8 * 8, 0);
            hdr::begin_effects(sdr.Get());
            assert(hdr::present(c.Get(), sdr.Get(), rtv.Get(), 8, 8, false));
            answer = read(d.Get(), c.Get(), target.Get(), 16);
            std::memcpy(b.data(), answer.data() + 7 * 16, 16);
            assert(b[0] < 1e-4f && b[1] < 1e-4f && b[2] < 1e-4f);
            assert(hdr::finish_dlss(c.Get(), sdr.Get(), 8, 8, 0, 0));
        }
        // Simultaneously live native DLSS handles never share output history.
        hdr::DlssInput second;
        assert(hdr::prepare_dlss(c.Get(), native.Get(), 8, 8, 0, 0, 8, 8, second));
        assert(second.output.Get() != input.output.Get());
        auto *retained_output = input.output.Get();
        assert(hdr::prepare_dlss(c.Get(), native.Get(), 8, 8, 0, 0, 8, 8, input));
        assert(input.output.Get() == retained_output);
        assert(read(d.Get(), c.Get(), input.output.Get(), 8) == original);
        // Canonicalizing wrappers must still reject a genuinely different
        // device, even when both devices use the same WARP adapter.
        ComPtr<ID3D11Device> other_device;
        ComPtr<ID3D11DeviceContext> other_context;
        check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                &other_device, nullptr, &other_context));
        hdr::DlssInput wrong_device;
        assert(!hdr::prepare_dlss(other_context.Get(), native.Get(), 8, 8, 0, 0, 8, 8, wrong_device));
        assert(hdr::prepare_dlss(c.Get(), native.Get(), 8, 8, 0, 0, 8, 8, input));
        hdr::finish_frame();
        // A valid SR output alone cannot prove the frame had native HDR highlights.
        assert(hdr::prepare_dlss(c.Get(), native.Get(), 8, 8, 0, 0, 8, 8, input));
        assert(hdr::encode_dlss(c.Get()));
        c->CopyResource(input.output.Get(), input.color.Get());
        assert(hdr::begin_nr(c.Get()) && hdr::finish_dlss(c.Get(), sdr.Get(), 8, 8, 0, 0));
        assert(hdr::present(c.Get(), sdr.Get(), rtv.Get(), 8, 8, false));
        assert(hdr::status().find("waiting for native scene highlights") != std::string::npos);
        // Old mask sizes are released, but deferred command-list owners must
        // remain valid even when their mask has not executed recently.
        auto retained_mask=std::make_shared<hdr::ui::Slot>();
        auto idle_mask=std::make_shared<hdr::ui::Slot>();
        auto &mask_state=hdr::ui::State();
        mask_state.current.reset(); mask_state.slots.clear();
        mask_state.slots={retained_mask,idle_mask};
        std::weak_ptr<hdr::ui::Slot> idle_weak=idle_mask;
        idle_mask.reset();
        mask_state.frame=200;
        hdr::ui::EndFrame();
        assert(idle_weak.expired() && mask_state.slots.size()==1);
        retained_mask.reset(); hdr::ui::EndFrame();
        assert(mask_state.slots.empty());
        hdr::shutdown();
        std::cout << "PASS: distinct unclipped scene values survive identical SDR references; native DLSS "
                     "history isolation, SDR proxy, HDR output, opaque UI and identity ReShade effects\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
