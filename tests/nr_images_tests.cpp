#include "xivrender/nr_images.hpp"
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>
using Microsoft::WRL::ComPtr;
namespace {
void check(HRESULT hr) {
    if (FAILED(hr))
        throw std::runtime_error("D3D11 test failed: " + std::to_string(hr));
}
struct Image {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
};
Image image(ID3D11Device *device, unsigned w, unsigned h, DXGI_FORMAT format, unsigned pitch,
            const void *data, bool writable) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
    d.Format = format;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (writable ? D3D11_BIND_UNORDERED_ACCESS : 0);
    const D3D11_SUBRESOURCE_DATA initial{data, pitch, 0};
    Image result;
    check(device->CreateTexture2D(&d, data ? &initial : nullptr, &result.texture));
    check(device->CreateShaderResourceView(result.texture.Get(), nullptr, &result.srv));
    if (writable)
        check(device->CreateUnorderedAccessView(result.texture.Get(), nullptr, &result.uav));
    return result;
}
std::vector<unsigned char> read(ID3D11Device *d, ID3D11DeviceContext *c, ID3D11Texture2D *image,
                                unsigned bytes_per_pixel) {
    D3D11_TEXTURE2D_DESC desc{};
    image->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    check(d->CreateTexture2D(&desc, nullptr, &staging));
    c->CopyResource(staging.Get(), image);
    D3D11_MAPPED_SUBRESOURCE map{};
    check(c->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
    const auto row = desc.Width * bytes_per_pixel;
    std::vector<unsigned char> result(size_t(row) * desc.Height);
    for (unsigned y = 0; y < desc.Height; ++y)
        std::memcpy(result.data() + size_t(y) * row,
                    static_cast<unsigned char *>(map.pData) + size_t(y) * map.RowPitch, row);
    c->Unmap(staging.Get(), 0);
    return result;
}
float half_value(std::uint16_t h) {
    const float mantissa = float(h & 1023) / 1024;
    const int exponent = (h >> 10) & 31;
    const float value = exponent ? std::ldexp(1 + mantissa, exponent - 15) : std::ldexp(mantissa, -14);
    return h & 32768 ? -value : value;
}
void compressed_guides_and_strength() {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device,
                            nullptr, &context));
    std::vector<std::array<float, 4>> pixels(16 * 16);
    std::vector<float> depth(16 * 16);
    std::vector<std::array<float, 2>> mv(16 * 16, {.03125f, -.015625f});
    for (unsigned y = 0; y < 16; ++y)
        for (unsigned x = 0; x < 16; ++x) {
            pixels[y * 16 + x] = {float(x) / 16, float(y) / 16, .4f, .37f};
            depth[y * 16 + x] = float(x + 16 * y) / 256;
        }
    auto source = image(device.Get(), 16, 16, DXGI_FORMAT_R32G32B32A32_FLOAT, 16 * 16, pixels.data(), false);
    auto z = image(device.Get(), 16, 16, DXGI_FORMAT_R32_FLOAT, 16 * 4, depth.data(), false);
    auto motion = image(device.Get(), 16, 16, DXGI_FORMAT_R32G32_FLOAT, 16 * 8, mv.data(), false);
    auto color = image(device.Get(), 12, 12, DXGI_FORMAT_R16G16B16A16_FLOAT, 0, nullptr, true);
    auto pd = image(device.Get(), 12, 12, DXGI_FORMAT_R32_FLOAT, 0, nullptr, true);
    auto pm = image(device.Get(), 12, 12, DXGI_FORMAT_R16G16_FLOAT, 0, nullptr, true);
    xivrender::nr::SourceFrame f;
    f.color = source.texture.Get();
    f.depth = z.texture.Get();
    f.motion = motion.texture.Get();
    f.output_width = f.output_height = f.guide_width = f.guide_height = f.motion_width = f.motion_height = 16;
    f.motion_scale_x = f.motion_scale_y = 16;
    xivrender::NeuralRenderingSettings cfg;
    cfg.foveated = true;
    cfg.central_fraction = .5f;
    cfg.work_fraction = .75f;
    xivrender::nr::Images images;
    std::string error;
    if (!images.Prepare(device.Get(), f, 12, 12, color.uav.Get(), pd.uav.Get(), pm.uav.Get(), error, &cfg))
        throw std::runtime_error(error);
    const auto c = read(device.Get(), context.Get(), color.texture.Get(), 8);
    const auto d = read(device.Get(), context.Get(), pd.texture.Get(), 4);
    const auto m = read(device.Get(), context.Get(), pm.texture.Get(), 4);
    // Reference inverse is obtained by bisection rather than reproducing the
    // shader's analytic inverse. Check centre, periphery and MV endpoints.
    const auto pack = [](double uv) {
        const double delta = 2 * uv - 1, r = std::abs(delta);
        double p = r;
        if (r > 1)
            p = .75 + (r - 1) * .25;
        else if (r > .5) {
            const double t = 2 * r - 1;
            p = .5 + .25 * t / (.5 + .5 * t);
        }
        return .5 + std::copysign(p, delta) / 1.5;
    };
    const auto inverse = [&](double packed) {
        double lo = 0, hi = 1;
        for (unsigned i = 0; i < 60; ++i) {
            const double mid = (lo + hi) * .5;
            if (pack(mid) < packed)
                lo = mid;
            else
                hi = mid;
        }
        return (lo + hi) * .5;
    };
    for (unsigned y : {0u, 5u, 11u})
        for (unsigned x : {0u, 5u, 11u}) {
            const auto at = y * 12 + x;
            const double u = inverse((x + .5) / 12), v = inverse((y + .5) / 12);
            std::uint16_t red = 0, green = 0, vx = 0, vy = 0;
            float actual_depth = 0;
            std::memcpy(&red, c.data() + at * 8, 2);
            std::memcpy(&green, c.data() + at * 8 + 2, 2);
            std::memcpy(&vx, m.data() + at * 4, 2);
            std::memcpy(&vy, m.data() + at * 4 + 2, 2);
            std::memcpy(&actual_depth, d.data() + at * 4, 4);
            assert(std::abs(half_value(red) - std::clamp(u - .03125, 0., .9375)) < .001);
            assert(std::abs(half_value(green) - std::clamp(v - .03125, 0., .9375)) < .001);
            const auto ix = std::min(15u, unsigned(u * 16)), iy = std::min(15u, unsigned(v * 16));
            assert(std::abs(actual_depth - depth[iy * 16 + ix]) < .00001);
            assert(std::abs(half_value(vx) - (pack(u + .03125) - pack(u)) * 12.0) < .002);
            assert(std::abs(half_value(vy) - (pack(v - .015625) - pack(v)) * 12.0) < .002);
        }
    // An identity correction must retain all native detail and alpha despite
    // compression. Turning the effect strength off must also preserve bytes.
    const auto original = read(device.Get(), context.Get(), source.texture.Get(), 16);
    if (!images.Composite(device.Get(), f, 12, 12, color.srv.Get(), color.srv.Get(), error, &cfg))
        throw std::runtime_error(error);
    assert(read(device.Get(), context.Get(), source.texture.Get(), 16) == original);
    auto edited = image(device.Get(), 12, 12, DXGI_FORMAT_R16G16B16A16_FLOAT, 0, nullptr, true);
    const float clear[]{.8f, .7f, .6f, 0};
    context->ClearUnorderedAccessViewFloat(edited.uav.Get(), clear);
    cfg.detail_strength = 0;
    if (!images.Composite(device.Get(), f, 12, 12, color.srv.Get(), edited.srv.Get(), error, &cfg))
        throw std::runtime_error(error);
    assert(read(device.Get(), context.Get(), source.texture.Get(), 16) == original);
    cfg.detail_strength = 1;
    cfg.colour_strength = 0;
    if (!images.Composite(device.Get(), f, 12, 12, color.srv.Get(), edited.srv.Get(), error, &cfg))
        throw std::runtime_error(error);
    const auto result = read(device.Get(), context.Get(), source.texture.Get(), 16);
    for (unsigned i = 0; i < 256; ++i) {
        std::array<float, 4> out{};
        std::memcpy(out.data(), result.data() + i * 16, 16);
        assert(out[3] == pixels[i][3]);
        // OkLab chroma-preserving rebuild (colour_strength == 0) keeps channel ordering / hue without RGB washout.
        for (unsigned ch = 0; ch < 3; ++ch)
            assert(std::isfinite(out[ch]) && out[ch] >= 0.0f && out[ch] <= 1.0f);
    }
}

void presr_residual() {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                           D3D11_SDK_VERSION, &device, nullptr, &context));
    using Pixel = std::array<float, 4>;
    std::array<Pixel, 24> pixels;
    for (auto &p : pixels) p = {2.f, 4.f, -.125f, .375f};
    const std::array<Pixel, 4> reference{{{1, 1, 1, 1}, {1, 1, 1, 1},
                                         {1, 1, 1, 1}, {1, 1, 1, 1}}};
    const std::array<Pixel, 4> edit{{{1, 1, 1, 0}, {2, 2, 2, 0},
                                    {1, 1, 1, 0}, {2, 2, 2, 0}}};
    auto output = image(device.Get(), 6, 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 6 * 16, pixels.data(), false);
    auto clean = image(device.Get(), 2, 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 2 * 16, reference.data(), false);
    auto edited = image(device.Get(), 2, 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 2 * 16, edit.data(), false);
    xivrender::nr::SourceFrame f;
    f.color = output.texture.Get();
    f.output_x = f.output_y = 1;
    f.output_width = 4; f.output_height = 2;
    f.guide_width = f.guide_height = 2;
    f.jitter_x = .5f;
    f.presr_residual = true;
    xivrender::nr::Images images;
    std::string error;
    for (bool hdr : {false, true}) {
        f.linear_hdr = hdr;
        context->UpdateSubresource(output.texture.Get(), 0, nullptr, pixels.data(), 6 * 16, 0);
        if (!images.Composite(device.Get(), f, 2, 2, clean.srv.Get(), clean.srv.Get(), error))
            throw std::runtime_error(error);
        auto bytes = read(device.Get(), context.Get(), output.texture.Get(), 16);
        assert(bytes.size() == sizeof(pixels) && !std::memcmp(bytes.data(), pixels.data(), bytes.size()));
        if (!images.Composite(device.Get(), f, 2, 2, clean.srv.Get(), edited.srv.Get(), error))
            throw std::runtime_error(error);
        bytes = read(device.Get(), context.Get(), output.texture.Get(), 16);
        for (unsigned y = 0; y < 4; ++y) for (unsigned x = 0; x < 6; ++x) {
            Pixel actual;
            std::memcpy(actual.data(), bytes.data() + (y * 6 + x) * 16, 16);
            auto expected = pixels[y * 6 + x];
            if (y >= 1 && y < 3 && x >= 1 && x < 5) {
                // Half a low-resolution pixel shifts the ramp a full output pixel.
                const float delta = std::min(1.f, .25f + .5f * float(x - 1));
                for (unsigned c = 0; c < 3; ++c)
                    expected[c] = hdr ? expected[c] * (1 + delta) : expected[c] + delta;
            }
            for (unsigned c = 0; c < 4; ++c) assert(std::abs(actual[c] - expected[c]) < .00001f);
        }
    }
    f.guide_width = 0;
    assert(!images.Composite(device.Get(), f, 2, 2, clean.srv.Get(), edited.srv.Get(), error));
}

void temporal_residual() {
    ComPtr<ID3D11Device> d; ComPtr<ID3D11DeviceContext> c;
    check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&d,nullptr,&c));
    using Pixel=std::array<float,4>;
    constexpr unsigned n=16;
    std::vector<Pixel> base(n*n,{2,4,.5f,.375f}), ref(n*n,{1,1,1,1}), edit(n*n);
    std::vector<float> depth(n*n,.5f);
    std::vector<std::array<float,2>> mv(n*n,{0,0});
    auto out=image(d.Get(),n,n,DXGI_FORMAT_R32G32B32A32_FLOAT,n*16,base.data(),false);
    auto a=image(d.Get(),n,n,DXGI_FORMAT_R32G32B32A32_FLOAT,n*16,ref.data(),false);
    auto b=image(d.Get(),n,n,DXGI_FORMAT_R32G32B32A32_FLOAT,n*16,ref.data(),false);
    auto z=image(d.Get(),n,n,DXGI_FORMAT_R32_FLOAT,n*4,depth.data(),false);
    auto m=image(d.Get(),n,n,DXGI_FORMAT_R32G32_FLOAT,n*8,mv.data(),false);
    xivrender::nr::SourceFrame f;
    f.color=out.texture.Get(); f.depth=z.texture.Get(); f.motion=m.texture.Get();
    f.output_width=f.output_height=f.guide_width=f.guide_height=f.motion_width=f.motion_height=n;
    f.motion_scale_x=f.motion_scale_y=n;
    f.presr_residual=f.temporal_residual=true;
    std::string error;
    xivrender::nr::Images images;
    const D3D11_VIEWPORT expectedViewport{3,5,127,93,.1f,.9f};
    const D3D11_RECT expectedScissor{7,9,111,87};
    c->RSSetViewports(1,&expectedViewport); c->RSSetScissorRects(1,&expectedScissor);
    auto apply=[&](bool reset) {
        f.reset_residual=reset;
        c->UpdateSubresource(out.texture.Get(),0,nullptr,base.data(),n*16,0);
        c->UpdateSubresource(b.texture.Get(),0,nullptr,edit.data(),n*16,0);
        c->UpdateSubresource(z.texture.Get(),0,nullptr,depth.data(),n*4,0);
        c->UpdateSubresource(m.texture.Get(),0,nullptr,mv.data(),n*8,0);
        if(!images.Composite(d.Get(),f,n,n,a.srv.Get(),b.srv.Get(),error)) throw std::runtime_error(error);
        D3D11_VIEWPORT viewport{};D3D11_RECT scissor{};UINT count=1;
        c->RSGetViewports(&count,&viewport);assert(count==1 && !memcmp(&viewport,&expectedViewport,sizeof(viewport)));
        count=1;c->RSGetScissorRects(&count,&scissor);assert(count==1 && !memcmp(&scissor,&expectedScissor,sizeof(scissor)));
        const auto bytes=read(d.Get(),c.Get(),out.texture.Get(),16);
        std::vector<Pixel> result(n*n); std::memcpy(result.data(),bytes.data(),bytes.size());
        for(const auto &p:result) { assert(p[3]==.375f); for(float v:p) assert(std::isfinite(v)); }
        return result;
    };
    for(bool hdr:{false,true}) {
        f.linear_hdr=hdr; images.Reset();
        std::fill(depth.begin(),depth.end(),.5f);
        std::fill(mv.begin(),mv.end(),std::array<float,2>{0,0});
        double temporal_change=0, spatial_change=0; float last=0,last_spatial=0;
        // Alternating raster phases of fine, static detail. Compare temporal
        // history to the same spatial footprint with a reset every frame.
        xivrender::nr::Images spatial;
        for(unsigned frame=0;frame<40;++frame) {
            f.jitter_x=(frame&1)?.25f:-.25f;
            for(unsigned y=0;y<n;++y) for(unsigned x=0;x<n;++x) {
                float delta=.15f+.1f*std::sin(float(x)*1.7f+((frame&1)?.6f:-.6f));
                edit[y*n+x]={1+delta,1+delta,1+delta,1};
            }
            const auto result=apply(frame==0);
            const float current=result[8*n+8][0];
            c->UpdateSubresource(out.texture.Get(),0,nullptr,base.data(),n*16,0);
            f.reset_residual=true;
            if(!spatial.Composite(d.Get(),f,n,n,a.srv.Get(),b.srv.Get(),error)) throw std::runtime_error(error);
            D3D11_VIEWPORT viewport{};D3D11_RECT scissor{};UINT count=1;
        c->RSGetViewports(&count,&viewport);assert(count==1 && !memcmp(&viewport,&expectedViewport,sizeof(viewport)));
        count=1;c->RSGetScissorRects(&count,&scissor);assert(count==1 && !memcmp(&scissor,&expectedScissor,sizeof(scissor)));
        const auto bytes=read(d.Get(),c.Get(),out.texture.Get(),16);
            float current_spatial; std::memcpy(&current_spatial,bytes.data()+(8*n+8)*16,4);
            if(frame>10) { temporal_change+=std::abs(current-last); spatial_change+=std::abs(current_spatial-last_spatial); }
            last=current; last_spatial=current_spatial;
        }
        std::cerr<<"PreSR HDR="<<hdr<<" temporal variation="<<temporal_change<<" spatial variation="<<spatial_change<<'\n';
        assert(spatial_change>.01 && temporal_change<spatial_change*.4);
        f.jitter_x=0;
        // High-contrast rasterized edges: the reference changes coverage,
        // while native DLSS has already reconstructed a stable bright pixel.
        // Subpixel detail can change an entire low-resolution neural footprint
        // together even with a stationary camera. A zero-width spatial clamp
        // must not turn off temporal filtering in these flat neighborhoods.
        images.Reset(); spatial.Reset(); temporal_change=spatial_change=0;
        for(unsigned frame=0;frame<40;++frame) {
            f.jitter_x=(frame&1)?.25f:-.25f;
            const float delta=(frame&1)?.3f:.1f;
            std::fill(edit.begin(),edit.end(),Pixel{1+delta,1+delta,1+delta,1});
            const float current=apply(frame==0)[8*n+8][0];
            c->UpdateSubresource(out.texture.Get(),0,nullptr,base.data(),n*16,0);
            f.reset_residual=true;
            if(!spatial.Composite(d.Get(),f,n,n,a.srv.Get(),b.srv.Get(),error)) throw std::runtime_error(error);
            const auto pixels=read(d.Get(),c.Get(),out.texture.Get(),16);
            float current_spatial;std::memcpy(&current_spatial,pixels.data()+(8*n+8)*16,4);
            if(frame>10){temporal_change+=std::abs(current-last);spatial_change+=std::abs(current_spatial-last_spatial);}
            last=current;last_spatial=current_spatial;
        }
        std::cerr<<"PreSR flat-footprint variation="<<temporal_change<<" spatial="<<spatial_change<<'\n';
        assert(spatial_change>.01 && temporal_change<spatial_change*.4);
        f.jitter_x=0;
        if(hdr) {
            // HDR neural gain can vary across an entire stationary footprint
            // by more than the old fixed .1 clamp margin. Scene and guides are
            // stable: the edit history must still attenuate the raster phase.
            images.Reset(); spatial.Reset(); temporal_change=spatial_change=0;
            for(unsigned frame=0;frame<50;++frame) {
                const float gain=(frame&1)?.8f:.1f;
                std::fill(edit.begin(),edit.end(),Pixel{1+gain,1+gain,1+gain,1});
                const float current=apply(frame==0)[8*n+8][0];
                c->UpdateSubresource(out.texture.Get(),0,nullptr,base.data(),n*16,0);
                f.reset_residual=true;
                if(!spatial.Composite(d.Get(),f,n,n,a.srv.Get(),b.srv.Get(),error)) throw std::runtime_error(error);
                const auto pixels=read(d.Get(),c.Get(),out.texture.Get(),16);
                float raw;std::memcpy(&raw,pixels.data()+(8*n+8)*16,4);
                if(frame>20){temporal_change+=std::abs(current-last);spatial_change+=std::abs(raw-last_spatial);}
                last=current;last_spatial=raw;
            }
            std::cerr<<"PreSR coherent HDR gain variation="<<temporal_change<<" spatial="<<spatial_change<<'\n';
            assert(temporal_change<spatial_change*.2);
            images.Reset(); spatial.Reset(); temporal_change=spatial_change=0;
            for(unsigned frame=0;frame<40;++frame) {
                f.jitter_x=(frame&1)?.25f:-.25f;
                for(unsigned y=0;y<n;++y) for(unsigned x=0;x<n;++x) {
                    const float clean=x<8?.01f:x==8?((frame&1)?.05f:1.f):1.f;
                    ref[y*n+x]={clean,clean,clean,1};
                    edit[y*n+x]={clean*1.2f,clean*1.2f,clean*1.2f,1};
                    base[y*n+x]={x<8?.01f:32.f,x<8?.01f:32.f,x<8?.01f:32.f,.375f};
                    depth[y*n+x]=x<8?.001f:x==8?((frame&1)?.001f:.8f):.8f;
                }
                c->UpdateSubresource(a.texture.Get(),0,nullptr,ref.data(),n*16,0);
                const float current=apply(frame==0)[8*n+8][0];
                c->UpdateSubresource(out.texture.Get(),0,nullptr,base.data(),n*16,0);
                f.reset_residual=true;
                if(!spatial.Composite(d.Get(),f,n,n,a.srv.Get(),b.srv.Get(),error)) throw std::runtime_error(error);
                const auto pixels=read(d.Get(),c.Get(),out.texture.Get(),16);
                float current_spatial;std::memcpy(&current_spatial,pixels.data()+(8*n+8)*16,4);
                if(frame>10){temporal_change+=std::abs(current-last);spatial_change+=std::abs(current_spatial-last_spatial);}
                last=current;last_spatial=current_spatial;
            }
            std::cerr<<"PreSR high-contrast variation="<<temporal_change<<" spatial="<<spatial_change<<'\n';
            assert(temporal_change<spatial_change*.4);
            std::fill(base.begin(),base.end(),Pixel{2,4,.5f,.375f});
            std::fill(ref.begin(),ref.end(),Pixel{1,1,1,1});
            std::fill(depth.begin(),depth.end(),.5f);
            c->UpdateSubresource(a.texture.Get(),0,nullptr,ref.data(),n*16,0);
            f.jitter_x=0;
        }
        for(unsigned i=0;i<n*n;++i) edit[i]={1.1f+float(i%n)*.02f,1.2f,1.3f,1};
        apply(true);
        for(unsigned i=0;i<n*n;++i) edit[i]={1.1f+float(int(i%n)-4)*.02f,1.2f,1.3f,1};
        std::fill(mv.begin(),mv.end(),std::array<float,2>{-4.f/n,0});
        auto moved=apply(false), moved_fresh=apply(true);
        for(unsigned y=1;y<n-1;++y) for(unsigned x=6;x<n-1;++x)
            assert(std::abs(moved[y*n+x][0]-moved_fresh[y*n+x][0])<.001f);
        std::fill(mv.begin(),mv.end(),std::array<float,2>{0,0});
        // A new surface, cut, or offscreen reprojection must match a fresh
        // resolve, rather than dragging the previous edit onto that surface.
        f.jitter_x=0;
        for(unsigned x=0;x<n*n;++x) edit[x]={1.1f+float(x%n)*.02f,1.2f,1.3f,1};
        for(unsigned mode=0;mode<3;++mode) {
            if(mode==0) std::fill(depth.begin(),depth.end(),.1f);
            if(mode==1) std::fill(mv.begin(),mv.end(),std::array<float,2>{2,0});
            auto actual=apply(mode==2);
            auto fresh=apply(true);
            for(unsigned i=0;i<n*n;++i) for(unsigned channel=0;channel<4;++channel)
                assert(std::abs(actual[i][channel]-fresh[i][channel])<.0001f);
        }
        // A lighting change on an unchanged surface must discard the old edit.
        std::fill(mv.begin(),mv.end(),std::array<float,2>{0,0});
        for(unsigned i=0;i<n*n;++i) edit[i]={1.2f+float(i%n)*.02f,1.2f,1.3f,1};
        apply(true);
        for(auto &pixel:base) {pixel[0]*=3;pixel[1]*=3;pixel[2]*=3;}
        for(auto &pixel:edit) pixel[0]-=.05f;
        auto lit=apply(false), lit_fresh=apply(true);
        for(unsigned i=0;i<n*n;++i) assert(std::abs(lit[i][0]-lit_fresh[i][0])<.0001f);
        for(auto &pixel:base) {pixel[0]/=3;pixel[1]/=3;pixel[2]/=3;}
        apply(true); for(auto &pixel:edit) pixel[0]-=.05f;
        f.history_weight=0;
        auto off=apply(false), off_fresh=apply(true); assert(off==off_fresh);
        f.history_weight=.85f;
        // A sharp native highlight should keep its native edge, attenuating
        // the correction rather than amplifying a model's coarse edge.
        for(unsigned y=0;y<n;++y) for(unsigned x=0;x<n;++x)
            base[y*n+x]={x<n/2?.01f:32.f,x<n/2?.01f:32.f,x<n/2?.01f:32.f,.375f};
        std::fill(edit.begin(),edit.end(),Pixel{1.5f,1.5f,1.5f,1});
        auto edge=apply(true);
        const unsigned at=8*n+n/2;
        const float raw=hdr?16.f:.5f;
        if(hdr) assert(std::abs(edge[at][0]-base[at][0])<raw*.4f);
        else assert(std::abs(edge[at][0]-base[at][0]-.5f)<.0001f);
        std::fill(base.begin(),base.end(),Pixel{2,4,.5f,.375f});
        // Identity must immediately remove any previous correction.
        edit=ref; auto identity=apply(false); assert(identity==base);
    }
    // A tiny edit in a dark low-resolution sample must not be multiplied
    // into a bright native DLSS edge. The previous per-texel gain transfer
    // turned .001 -> .02 into a 4x bright highlight here.
    f.presr_residual=true; f.linear_hdr=true; f.jitter_x=.25f;
    std::fill(base.begin(),base.end(),Pixel{32,32,32,.375f});
    for(unsigned i=0;i<n*n;++i){
        const bool dark=(i%n)<n/2;
        ref[i]=dark?Pixel{.001f,.001f,.001f,1}:Pixel{32,32,32,1};
        edit[i]=dark?Pixel{.02f,.02f,.02f,1}:ref[i];
    }
    c->UpdateSubresource(a.texture.Get(),0,nullptr,ref.data(),n*16,0);
    auto halo=apply(true);
    for(const auto &pixel:halo) assert(pixel[0]>=32 && pixel[0]<32.1f);
    std::fill(base.begin(),base.end(),Pixel{2,4,.5f,.375f});
    std::fill(ref.begin(),ref.end(),Pixel{1,1,1,1});
    c->UpdateSubresource(a.texture.Get(),0,nullptr,ref.data(),n*16,0);
    // Ordinary post-SR NR uses the same history with an unjittered model.
    f.presr_residual=false;f.linear_hdr=false;f.jitter_x=0;images.Reset();
    for(unsigned i=0;i<n*n;++i) edit[i]={1.2f+float(i%n)*.02f,1.2f,1.3f,1};
    apply(true); for(auto &pixel:edit) pixel[0]+=.01f;
    const auto remembered=apply(false), fresh=apply(true);
    assert(remembered[8*n+8][0]<fresh[8*n+8][0]);
    edit=ref;assert(apply(false)==base);
    assert(images.StorageBytes()==std::uint64_t(n)*n*36); // RGBA32 resolve + two 10-byte history pairs.
    f.temporal_residual=false; apply(false);
    assert(images.StorageBytes()==std::uint64_t(n)*n*16);
    images.Reset();assert(images.StorageBytes()==0);
    std::cout<<"PASS: PreSR temporal shimmer attenuation, disocclusion/offscreen/cut rejection, HDR identity and alpha\n";
}

void run() {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device,
                            nullptr, &context));
    std::vector<std::uint16_t> color(6 * 6 * 4, 0x3b80);
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x) {
            const auto at = ((y + 1) * 6 + x + 1) * 4;
            color[at] = x % 2 ? 0x3800 : 0x3400;
            color[at + 1] = 0x3800;
            color[at + 2] = 0x3a00;
            color[at + 3] = 0x3800;
        }
    std::vector<float> depth(8 * 8);
    for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 8; ++x)
            depth[y * 8 + x] = float(x + 10 * y) / 100;
    std::vector<std::uint16_t> motion(8 * 8 * 2);
    for (unsigned p = 0; p < 64; ++p) {
        motion[p * 2] = 0x3400;
        motion[p * 2 + 1] = 0xb000;
    }
    auto original = image(device.Get(), 6, 6, DXGI_FORMAT_R16G16B16A16_FLOAT, 6 * 8, color.data(), false);
    auto z = image(device.Get(), 8, 8, DXGI_FORMAT_R32_FLOAT, 8 * 4, depth.data(), false);
    auto mv = image(device.Get(), 8, 8, DXGI_FORMAT_R16G16_FLOAT, 8 * 4, motion.data(), false);
    auto prepared = image(device.Get(), 2, 2, DXGI_FORMAT_R16G16B16A16_FLOAT, 0, nullptr, true);
    auto pdepth = image(device.Get(), 2, 2, DXGI_FORMAT_R32_FLOAT, 0, nullptr, true);
    auto pmotion = image(device.Get(), 2, 2, DXGI_FORMAT_R16G16_FLOAT, 0, nullptr, true);
    xivrender::nr::SourceFrame f;
    f.color = original.texture.Get();
    f.depth = z.texture.Get();
    f.motion = mv.texture.Get();
    f.output_width = f.output_height = f.guide_width = f.guide_height = f.motion_width = f.motion_height = 4;
    f.output_x = f.output_y = 1;
    f.depth_x = f.motion_x = 2;
    f.depth_y = f.motion_y = 1;
    f.jitter_x = .5f;
    f.jitter_y = -.5f;
    f.motion_scale_x = f.motion_scale_y = 4;
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> sampler;
    check(device->CreateSamplerState(&sd, &sampler));
    auto *binding = sampler.Get();
    context->PSSetSamplers(3, 1, &binding);
    ID3D11ShaderResourceView *source_binding = original.srv.Get();
    context->PSSetShaderResources(6, 1, &source_binding);
    xivrender::nr::Images images;
    std::string error;
    if (!images.Prepare(device.Get(), f, 2, 2, prepared.uav.Get(), pdepth.uav.Get(), pmotion.uav.Get(),
                        error))
        throw std::runtime_error(error);
    const auto rgb_bytes = read(device.Get(), context.Get(), prepared.texture.Get(), 8);
    std::vector<std::uint16_t> rgb(rgb_bytes.size() / 2);
    std::memcpy(rgb.data(), rgb_bytes.data(), rgb_bytes.size());
    const auto srgb_to_lin = [](float v) {
        return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    };
    const auto lin_to_srgb = [](float v) {
        return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
    };
    const float expected_r = lin_to_srgb(0.5f * (srgb_to_lin(0.25f) + srgb_to_lin(0.5f)));
    for (unsigned p = 0; p < 4; ++p) {
        assert(std::abs(half_value(rgb[p * 4]) - expected_r) < 0.002f);
        assert(std::abs(half_value(rgb[p * 4 + 1]) - 0.5f) < 0.002f);
        assert(std::abs(half_value(rgb[p * 4 + 2]) - 0.75f) < 0.002f);
        assert(rgb[p * 4 + 3] == 0x3c00);
    }
    const auto z_bytes = read(device.Get(), context.Get(), pdepth.texture.Get(), 4);
    float first_depth = 0;
    std::memcpy(&first_depth, z_bytes.data(), sizeof(first_depth));
    assert(std::abs(first_depth - .13f) < .00001f);
    const auto mv_bytes = read(device.Get(), context.Get(), pmotion.texture.Get(), 4);
    std::uint16_t vx = 0, vy = 0;
    std::memcpy(&vx, mv_bytes.data(), 2);
    std::memcpy(&vy, mv_bytes.data() + 2, 2);
    // PreparedMotion is stored in model pixels (ModelSize = 2x2): 0.25*2 = 0.5 (0x3800), -0.125*2 = -0.25 (0xb400).
    assert(vx == 0x3800 && vy == 0xb400);
    f.color_jittered = true;
    f.motion_jitter_uv_x = -.125f;
    if (!images.Prepare(device.Get(), f, 2, 2, prepared.uav.Get(), pdepth.uav.Get(), pmotion.uav.Get(), error))
        throw std::runtime_error(error);
    const auto jitter_depth = read(device.Get(), context.Get(), pdepth.texture.Get(), 4);
    std::memcpy(&first_depth, jitter_depth.data(), sizeof(first_depth));
    assert(std::abs(first_depth - .23f) < .00001f);
    const auto jitter_motion = read(device.Get(), context.Get(), pmotion.texture.Get(), 4);
    std::memcpy(&vx, jitter_motion.data(), 2);
    assert(vx == 0x3400); // Raster-jitter delta is part of the pre-SR motion field (0.125*2 = 0.25 px).
    f.color_jittered = false;
    f.motion_jitter_uv_x = 0;
    std::vector<std::uint16_t> edited(2 * 2 * 4);
    for (unsigned p = 0; p < 4; ++p) {
        edited[p * 4] = 0x3900;
        edited[p * 4 + 1] = 0x3a00;
        edited[p * 4 + 2] = 0x3c00;
        edited[p * 4 + 3] = 0;
    }
    auto model = image(device.Get(), 2, 2, DXGI_FORMAT_R16G16B16A16_FLOAT, 2 * 8, edited.data(), false);
    if (!images.Composite(device.Get(), f, 2, 2, prepared.srv.Get(), model.srv.Get(), error))
        throw std::runtime_error(error);
    const auto composed_bytes = read(device.Get(), context.Get(), original.texture.Get(), 8);
    std::vector<std::uint16_t> composed(composed_bytes.size() / 2);
    std::memcpy(composed.data(), composed_bytes.data(), composed_bytes.size());
    for (unsigned y = 0; y < 6; ++y)
        for (unsigned x = 0; x < 6; ++x) {
            const auto at = (y * 6 + x) * 4;
            if (x >= 1 && x <= 4 && y >= 1 && y <= 4) {
                const float base_r = ((x - 1) % 2) ? 0.5f : 0.25f;
                const float expect_r = base_r + (0.625f - expected_r);
                assert(std::abs(half_value(composed[at]) - expect_r) < 0.004f);
                assert(std::abs(half_value(composed[at + 1]) - 0.75f) < 0.004f);
                assert(std::abs(half_value(composed[at + 2]) - 1.0f) < 0.004f);
                assert(composed[at + 3] == 0x3800);
            } else
                for (unsigned channel = 0; channel < 4; ++channel)
                    assert(composed[at + channel] == color[at + channel]);
        }
    ComPtr<ID3D11SamplerState> retained_sampler;
    ComPtr<ID3D11ShaderResourceView> retained_source;
    context->PSGetSamplers(3, 1, &retained_sampler);
    context->PSGetShaderResources(6, 1, &retained_source);
    assert(retained_sampler.Get() == sampler.Get() && retained_source.Get() == original.srv.Get());
    for (unsigned p = 0; p < 4; ++p)
        edited[p * 4] = edited[p * 4 + 1] = edited[p * 4 + 2] = 0x7e00;
    context->UpdateSubresource(model.texture.Get(), 0, nullptr, edited.data(), 2 * 8, 0);
    if (!images.Composite(device.Get(), f, 2, 2, prepared.srv.Get(), model.srv.Get(), error))
        throw std::runtime_error(error);
    assert(read(device.Get(), context.Get(), original.texture.Get(), 8) == composed_bytes);
    f.depth_x = 99;
    assert(!images.Prepare(device.Get(), f, 2, 2, prepared.uav.Get(), pdepth.uav.Get(), pmotion.uav.Get(),
                           error));
    assert(!error.empty());
    // Identity NR must preserve the full original floating-point range,
    // including negative reconstruction overshoot and values above SDR white.
    const std::array<std::array<float, 4>, 4> floating_pixels{{{-.125f, 1.25f, .5f, .25f},
                                                               {-.125f, 1.25f, .5f, .25f},
                                                               {-.125f, 1.25f, .5f, .25f},
                                                               {-.125f, 1.25f, .5f, .25f}}};
    auto floating =
        image(device.Get(), 2, 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 2 * 16, floating_pixels.data(), false);
    f.color = floating.texture.Get();
    f.output_width = f.output_height = 2;
    f.output_x = f.output_y = 0;
    f.depth_x = 2;
    if (!images.Prepare(device.Get(), f, 2, 2, prepared.uav.Get(), pdepth.uav.Get(), pmotion.uav.Get(),
                        error))
        throw std::runtime_error(error);
    if (!images.Composite(device.Get(), f, 2, 2, prepared.srv.Get(), prepared.srv.Get(), error))
        throw std::runtime_error(error);
    const auto identity = read(device.Get(), context.Get(), floating.texture.Get(), 16);
    assert(identity.size() == sizeof(floating_pixels) &&
           std::memcmp(identity.data(), floating_pixels.data(), identity.size()) == 0);
    // Both NR input-domain choices must preserve exact HDR identity, including
    // negative overshoot and unclipped highlights, with independent alpha.
    f.linear_hdr = true;
    for (const bool hdr_input : {false, true}) {
        xivrender::NeuralRenderingSettings cfg;
        cfg.hdr_input = hdr_input;
        if (!images.Prepare(device.Get(), f, 2, 2, prepared.uav.Get(), pdepth.uav.Get(), pmotion.uav.Get(),
                            error, &cfg))
            throw std::runtime_error(error);
        if (!images.Composite(device.Get(), f, 2, 2, prepared.srv.Get(), prepared.srv.Get(), error, &cfg))
            throw std::runtime_error(error);
        const auto hdr_identity = read(device.Get(), context.Get(), floating.texture.Get(), 16);
        assert(hdr_identity == identity);
    }
    // Small neural edits on bright HDR highlights must stay proportional (never
    // crushed by an asymptotic 1/(1-peak) expansion), and out-of-gamut negative
    // Rec.709 channels must scale by luminance gain rather than exploding 4x.
    {
        const std::array<std::array<float, 4>, 4> hdr_pixels{{{6.0f, 6.0f, 6.0f, 1.0f},
                                                              {-0.15f, 0.8f, -0.05f, 1.0f},
                                                              {6.0f, 6.0f, 6.0f, 1.0f},
                                                              {-0.15f, 0.8f, -0.05f, 1.0f}}};
        auto hdr_tex =
            image(device.Get(), 2, 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 2 * 16, hdr_pixels.data(), false);
        f.color = hdr_tex.texture.Get();
        f.linear_hdr = true;
        xivrender::NeuralRenderingSettings cfg;
        cfg.hdr_input = true;
        if (!images.Prepare(device.Get(), f, 2, 2, prepared.uav.Get(), pdepth.uav.Get(), pmotion.uav.Get(),
                            error, &cfg))
            throw std::runtime_error(error);
        const auto prep_bytes = read(device.Get(), context.Get(), prepared.texture.Get(), 8);
        std::vector<std::uint16_t> prep_h(prep_bytes.size() / 2);
        std::memcpy(prep_h.data(), prep_bytes.data(), prep_bytes.size());
        // Slightly darken the bright highlight (-0.015 in packed SDR) and nudge
        // the clipped red channel of the wide-gamut pixel (+0.01 in packed SDR).
        auto to_half = [](float v) -> std::uint16_t {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &v, 4);
            const std::uint32_t sign = (bits >> 16) & 0x8000u;
            int exp = int((bits >> 23) & 0xffu) - 127 + 15;
            std::uint32_t mant = (bits >> 13) & 0x3ffu;
            if (exp <= 0) return std::uint16_t(sign);
            if (exp >= 31) return std::uint16_t(sign | 0x7c00u);
            return std::uint16_t(sign | (std::uint32_t(exp) << 10) | mant);
        };
        auto from_half = [](std::uint16_t h) -> float {
            const std::uint32_t sign = std::uint32_t(h & 0x8000u) << 16;
            const int exp = (h >> 10) & 0x1f;
            const std::uint32_t mant = h & 0x3ffu;
            std::uint32_t bits = exp == 0 ? sign : (sign | (std::uint32_t(exp - 15 + 127) << 23) | (mant << 13));
            float out = 0;
            std::memcpy(&out, &bits, 4);
            return out;
        };
        std::vector<std::uint16_t> perturbed = prep_h;
        for (unsigned p : {0u, 2u})
            for (unsigned ch = 0; ch < 3; ++ch)
                perturbed[p * 4 + ch] = to_half(std::max(0.0f, from_half(prep_h[p * 4 + ch]) - 0.015f));
        for (unsigned p : {1u, 3u})
            perturbed[p * 4 + 0] = to_half(0.01f);
        auto perturbed_tex =
            image(device.Get(), 2, 2, DXGI_FORMAT_R16G16B16A16_FLOAT, 2 * 8, perturbed.data(), false);
        if (!images.Composite(device.Get(), f, 2, 2, prepared.srv.Get(), perturbed_tex.srv.Get(), error, &cfg))
            throw std::runtime_error(error);
        const auto res_bytes = read(device.Get(), context.Get(), hdr_tex.texture.Get(), 16);
        std::array<std::array<float, 4>, 4> res{};
        std::memcpy(res.data(), res_bytes.data(), res_bytes.size());
        assert(res[0][0] > 5.0f && res[0][0] < 6.0f);
        assert(res[1][0] > -0.20f && res[1][0] < -0.10f);
    }
    // Depth-aware joint-bilateral upsampling prevents background NR edits from
    // bleeding halos across a sharp foreground silhouette, and Edit Cache
    // reprojection reuses the cached residual with motion + depth rejection.
    {
        const unsigned n = 16, half_n = 8;
        using Px = std::array<float, 4>;
        std::vector<Px> out_px(n * n, Px{0.5f, 0.5f, 0.5f, 1.0f});
        std::vector<Px> low_ref(half_n * half_n, Px{0.5f, 0.5f, 0.5f, 1.0f});
        std::vector<Px> low_edit(half_n * half_n, Px{0.5f, 0.5f, 0.5f, 1.0f});
        std::vector<float> z_px(n * n, 0.8f);
        std::vector<std::array<float, 2>> mv_px(n * n, {0.0f, 0.0f});
        for (unsigned y = 0; y < n; ++y)
            for (unsigned x = 0; x < n; ++x)
                z_px[y * n + x] = x < n / 2 ? 0.8f : 0.001f;
        for (unsigned y = 0; y < half_n; ++y)
            for (unsigned x = 0; x < half_n; ++x)
                if (x >= half_n / 2)
                    low_edit[y * half_n + x] = Px{1.0f, 1.0f, 1.0f, 1.0f};
        auto out_tex = image(device.Get(), n, n, DXGI_FORMAT_R32G32B32A32_FLOAT, n * 16, out_px.data(), false);
        auto ref_tex = image(device.Get(), half_n, half_n, DXGI_FORMAT_R32G32B32A32_FLOAT, half_n * 16,
                             low_ref.data(), false);
        auto edit_tex = image(device.Get(), half_n, half_n, DXGI_FORMAT_R32G32B32A32_FLOAT, half_n * 16,
                              low_edit.data(), false);
        auto z_tex = image(device.Get(), n, n, DXGI_FORMAT_R32_FLOAT, n * 4, z_px.data(), false);
        auto mv_tex = image(device.Get(), n, n, DXGI_FORMAT_R32G32_FLOAT, n * 8, mv_px.data(), false);

        xivrender::nr::SourceFrame sf;
        sf.color = out_tex.texture.Get();
        sf.depth = z_tex.texture.Get();
        sf.motion = mv_tex.texture.Get();
        sf.output_width = sf.output_height = sf.guide_width = sf.guide_height = sf.motion_width = sf.motion_height = n;
        sf.motion_scale_x = sf.motion_scale_y = float(n);
        sf.temporal_residual = true;
        sf.reset_residual = true;
        sf.history_weight = 0.0f;
        xivrender::nr::Images cache_images;
        if (!cache_images.Composite(device.Get(), sf, half_n, half_n, ref_tex.srv.Get(), edit_tex.srv.Get(), error))
            throw std::runtime_error(error);
        assert(cache_images.HasHistory());
        const auto bi_bytes = read(device.Get(), context.Get(), out_tex.texture.Get(), 16);
        std::vector<Px> bi(n * n);
        std::memcpy(bi.data(), bi_bytes.data(), bi_bytes.size());
        // Foreground pixel right next to the silhouette must NOT bleed the +0.5 background edit.
        assert(std::abs(bi[8 * n + (n / 2 - 1)][0] - 0.5f) < 0.05f);
        // Background pixel interior keeps the full +0.5 edit (0.5 -> 1.0).
        assert(std::abs(bi[8 * n + (n - 2)][0] - 1.0f) < 0.05f);

        // Now reproject cached edit WITHOUT model inputs (Edit Cache skipped frame).
        context->UpdateSubresource(out_tex.texture.Get(), 0, nullptr, out_px.data(), n * 16, 0);
        // Flip depth on row 2 to simulate a disocclusion: must reject history cleanly.
        for (unsigned x = 0; x < n; ++x)
            z_px[2 * n + x] = 0.25f;
        context->UpdateSubresource(z_tex.texture.Get(), 0, nullptr, z_px.data(), n * 4, 0);
        sf.reset_residual = false;
        sf.reproject_only = true;
        if (!cache_images.Composite(device.Get(), sf, half_n, half_n, nullptr, nullptr, error))
            throw std::runtime_error(error);
        const auto rep_bytes = read(device.Get(), context.Get(), out_tex.texture.Get(), 16);
        std::vector<Px> rep(n * n);
        std::memcpy(rep.data(), rep_bytes.data(), rep_bytes.size());
        // Valid background pixel retains the cached +0.5 edit without running NR.
        assert(std::abs(rep[8 * n + (n - 2)][0] - 1.0f) < 0.05f);
        // Disoccluded pixel cleanly falls back to native clean color (0.5, zero ghosting).
        assert(std::abs(rep[2 * n + (n - 2)][0] - 0.5f) < 0.01f);
    }
    // 100%-scale Post-SR Linear HDR must ignore unwritten NaN sentinels in Aux2
    // instead of converting NaN -> 0 via saturate() and crushing pixels to black.
    {
        constexpr unsigned n = 4;
        using Px = std::array<float, 4>;
        const std::vector<Px> base(n * n, Px{1.0f, 1.0f, 1.0f, 1.0f});
        const float qnan = std::numeric_limits<float>::quiet_NaN();
        const std::vector<Px> nan_edit(n * n, Px{qnan, qnan, qnan, 0.0f});
        auto out_tex = image(device.Get(), n, n, DXGI_FORMAT_R32G32B32A32_FLOAT, n * 16, base.data(), false);
        auto ref_tex = image(device.Get(), n, n, DXGI_FORMAT_R32G32B32A32_FLOAT, n * 16, base.data(), false);
        auto edit_tex = image(device.Get(), n, n, DXGI_FORMAT_R32G32B32A32_FLOAT, n * 16, nan_edit.data(), false);
        xivrender::nr::SourceFrame sf;
        sf.color = out_tex.texture.Get();
        sf.output_width = sf.output_height = n;
        sf.linear_hdr = true;
        xivrender::nr::Images img;
        if (!img.Composite(device.Get(), sf, n, n, ref_tex.srv.Get(), edit_tex.srv.Get(), error))
            throw std::runtime_error(error);
        const auto bytes = read(device.Get(), context.Get(), out_tex.texture.Get(), 16);
        assert(bytes.size() == n * n * 16);
        std::vector<Px> actual(n * n);
        std::memcpy(actual.data(), bytes.data(), bytes.size());
        for (const auto &px : actual)
            assert(std::abs(px[0] - 1.0f) < 1e-4f && std::abs(px[1] - 1.0f) < 1e-4f &&
                   std::abs(px[2] - 1.0f) < 1e-4f);
    }
    // RCAS must actually sharpen step edges/peaks (not cancel them via [nbMin, nbMax] clamp).
    {
        constexpr unsigned n = 8;
        using Px = std::array<float, 4>;
        std::vector<Px> base(n * n, Px{0.25f, 0.25f, 0.25f, 1.0f});
        for (unsigned y = 0; y < n; ++y)
            for (unsigned x = n / 2; x < n; ++x)
                base[y * n + x] = Px{0.75f, 0.75f, 0.75f, 1.0f};
        auto out_tex = image(device.Get(), n, n, DXGI_FORMAT_R32G32B32A32_FLOAT, n * 16, base.data(), false);
        auto ref_tex = image(device.Get(), n, n, DXGI_FORMAT_R32G32B32A32_FLOAT, n * 16, base.data(), false);
        xivrender::nr::SourceFrame sf;
        sf.color = out_tex.texture.Get();
        sf.output_width = sf.output_height = n;
        xivrender::NeuralRenderingSettings cfg;
        cfg.rcas_sharpening = 1.0f;
        xivrender::nr::Images img;
        if (!img.Composite(device.Get(), sf, n, n, ref_tex.srv.Get(), ref_tex.srv.Get(), error, &cfg))
            throw std::runtime_error(error);
        const auto bytes = read(device.Get(), context.Get(), out_tex.texture.Get(), 16);
        std::vector<Px> actual(n * n);
        std::memcpy(actual.data(), bytes.data(), bytes.size());
        // Bright side of step edge must sharpen above 0.75; dark side below 0.25.
        assert(actual[4 * n + (n / 2)][0] > 0.755f);
        assert(actual[4 * n + (n / 2 - 1)][0] < 0.245f);
    }
    {
        // SceneCut must fire on large luminance jumps even when MatchTones == Off (default),
        // resetting stale Post-SR temporal residual history instead of carrying it across cuts.
        constexpr unsigned n = 16;
        using Px = std::array<float, 4>;
        std::vector<Px> base(n * n, Px{0.05f, 0.05f, 0.05f, 1.0f});
        std::vector<Px> ref(n * n, Px{0.05f, 0.05f, 0.05f, 1.0f});
        std::vector<Px> edit(n * n, Px{0.20f, 0.20f, 0.20f, 1.0f});
        std::vector<float> z_data(n * n, 0.5f);
        std::vector<std::array<float, 2>> mv_data(n * n, {0.0f, 0.0f});
        auto out_tex = image(device.Get(), n, n, DXGI_FORMAT_R32G32B32A32_FLOAT, n * 16, base.data(), false);
        auto ref_tex = image(device.Get(), n, n, DXGI_FORMAT_R32G32B32A32_FLOAT, n * 16, ref.data(), false);
        auto edit_tex = image(device.Get(), n, n, DXGI_FORMAT_R32G32B32A32_FLOAT, n * 16, edit.data(), false);
        auto z_tex = image(device.Get(), n, n, DXGI_FORMAT_R32_FLOAT, n * 4, z_data.data(), false);
        auto mv_tex = image(device.Get(), n, n, DXGI_FORMAT_R32G32_FLOAT, n * 8, mv_data.data(), false);
        xivrender::nr::SourceFrame sf;
        sf.color = out_tex.texture.Get();
        sf.depth = z_tex.texture.Get();
        sf.motion = mv_tex.texture.Get();
        sf.output_width = sf.output_height = sf.guide_width = sf.guide_height = sf.motion_width = sf.motion_height = n;
        sf.temporal_residual = true;
        sf.history_weight = 0.85f;
        xivrender::NeuralRenderingSettings cfg;
        cfg.match_game_tones = xivrender::NrMatchTones::Off;
        xivrender::nr::Images img_cut, img_fresh;
        auto run_one = [&](xivrender::nr::Images &img, bool reset) {
            sf.reset_residual = reset;
            context->UpdateSubresource(out_tex.texture.Get(), 0, nullptr, base.data(), n * 16, 0);
            context->UpdateSubresource(ref_tex.texture.Get(), 0, nullptr, ref.data(), n * 16, 0);
            context->UpdateSubresource(edit_tex.texture.Get(), 0, nullptr, edit.data(), n * 16, 0);
            if (!img.Composite(device.Get(), sf, n, n, ref_tex.srv.Get(), edit_tex.srv.Get(), error, &cfg))
                throw std::runtime_error(error);
            const auto bytes = read(device.Get(), context.Get(), out_tex.texture.Get(), 16);
            std::vector<Px> px(n * n);
            std::memcpy(px.data(), bytes.data(), bytes.size());
            return px;
        };
        // Seed dark frame history with strong positive residual (+0.15).
        run_one(img_cut, true);
        // Jump to bright frame (>1.5 stops) with small negative residual (-0.02).
        std::fill(base.begin(), base.end(), Px{0.80f, 0.80f, 0.80f, 1.0f});
        std::fill(ref.begin(), ref.end(), Px{0.80f, 0.80f, 0.80f, 1.0f});
        std::fill(edit.begin(), edit.end(), Px{0.78f, 0.78f, 0.78f, 1.0f});
        const auto after_cut = run_one(img_cut, false);
        const auto fresh = run_one(img_fresh, true);
        assert(std::abs(after_cut[8 * n + 8][0] - fresh[8 * n + 8][0]) < 1e-4f);
    }
    // Post-SR upscaled (GuideSize < OutputSize) foreground silhouette motion
    // selection and reduced lag under camera movement.
    {
        constexpr unsigned gw = 8, gh = 8, ow = 16, oh = 16;
        using Px = std::array<float, 4>;
        using Mv = std::array<float, 2>;
        std::vector<Px> color_in(ow * oh, Px{0.5f, 0.5f, 0.5f, 1.0f});
        // Reverse-Z: foreground = 0.8 (closer), background = 0.1 (farther).
        std::vector<float> z_in(gw * gh, 0.1f);
        std::vector<Mv> mv_in(gw * gh, Mv{0.0f, 0.0f});
        // Put a foreground column at x=4 with strong motion (+4 output px/frame).
        for (unsigned y = 0; y < gh; ++y) {
            z_in[y * gw + 4] = 0.8f;
            mv_in[y * gw + 4] = Mv{4.0f / float(ow), 0.0f};
        }
        auto col_tex = image(device.Get(), ow, oh, DXGI_FORMAT_R32G32B32A32_FLOAT, ow * 16, color_in.data(), false);
        auto z_tex = image(device.Get(), gw, gh, DXGI_FORMAT_R32_FLOAT, gw * 4, z_in.data(), false);
        auto mv_tex = image(device.Get(), gw, gh, DXGI_FORMAT_R32G32_FLOAT, gw * 8, mv_in.data(), false);
        auto pcol = image(device.Get(), ow, oh, DXGI_FORMAT_R16G16B16A16_FLOAT, 0, nullptr, true);
        auto pdep = image(device.Get(), ow, oh, DXGI_FORMAT_R32_FLOAT, 0, nullptr, true);
        auto pmv = image(device.Get(), ow, oh, DXGI_FORMAT_R16G16_FLOAT, 0, nullptr, true);
        xivrender::nr::SourceFrame sf;
        sf.color = col_tex.texture.Get();
        sf.depth = z_tex.texture.Get();
        sf.motion = mv_tex.texture.Get();
        sf.output_width = ow;
        sf.output_height = oh;
        sf.guide_width = sf.motion_width = gw;
        sf.guide_height = sf.motion_height = gh;
        sf.depth_inverted = true;
        sf.motion_scale_x = float(ow);
        sf.motion_scale_y = float(oh);
        xivrender::nr::Images img;
        if (!img.Prepare(device.Get(), sf, ow, oh, pcol.uav.Get(), pdep.uav.Get(), pmv.uav.Get(), error))
            throw std::runtime_error(error);
        const auto dbytes = read(device.Get(), context.Get(), pdep.texture.Get(), 4);
        const auto mbytes = read(device.Get(), context.Get(), pmv.texture.Get(), 4);
        // Output pixels x=7..10 overlap guide x=4 within the 2x2 neighborhood
        // and must pick foreground depth 0.8 and its matching +4 px motion.
        for (unsigned x = 7; x <= 10; ++x) {
            const unsigned at = 8 * ow + x;
            float zval = 0.0f;
            std::uint16_t mx = 0;
            std::memcpy(&zval, dbytes.data() + at * 4, 4);
            std::memcpy(&mx, mbytes.data() + at * 4, 2);
            assert(std::abs(zval - 0.8f) < 1e-4f);
            assert(std::abs(half_value(mx) - 4.0f) < 0.05f);
        }
        // Post-SR fast motion (>= 6 px) must not drag stale history over the new edit.
        std::vector<Px> ref_px(ow * oh, Px{0.5f, 0.5f, 0.5f, 1.0f});
        std::vector<Px> edit_px(ow * oh, Px{0.7f, 0.7f, 0.7f, 1.0f});
        auto ref_tex = image(device.Get(), ow, oh, DXGI_FORMAT_R32G32B32A32_FLOAT, ow * 16, ref_px.data(), false);
        auto edit_tex = image(device.Get(), ow, oh, DXGI_FORMAT_R32G32B32A32_FLOAT, ow * 16, edit_px.data(), false);
        std::fill(z_in.begin(), z_in.end(), 0.5f);
        std::fill(mv_in.begin(), mv_in.end(), Mv{8.0f / float(ow), 0.0f});
        context->UpdateSubresource(z_tex.texture.Get(), 0, nullptr, z_in.data(), gw * 4, 0);
        context->UpdateSubresource(mv_tex.texture.Get(), 0, nullptr, mv_in.data(), gw * 8, 0);
        sf.temporal_residual = true;
        sf.history_weight = 0.85f;
        sf.reset_residual = true;
        if (!img.Composite(device.Get(), sf, ow, oh, ref_tex.srv.Get(), edit_tex.srv.Get(), error))
            throw std::runtime_error(error);
        std::fill(edit_px.begin(), edit_px.end(), Px{0.3f, 0.3f, 0.3f, 1.0f});
        context->UpdateSubresource(col_tex.texture.Get(), 0, nullptr, color_in.data(), ow * 16, 0);
        context->UpdateSubresource(edit_tex.texture.Get(), 0, nullptr, edit_px.data(), ow * 16, 0);
        sf.reset_residual = false;
        if (!img.Composite(device.Get(), sf, ow, oh, ref_tex.srv.Get(), edit_tex.srv.Get(), error))
            throw std::runtime_error(error);
        const auto res_bytes = read(device.Get(), context.Get(), col_tex.texture.Get(), 16);
        float out_r = 0.0f;
        std::memcpy(&out_r, res_bytes.data() + (8 * ow + 4) * 16, 4);
        // Should closely follow the new -0.2 edit (~0.3) instead of lagging toward 0.7.
        assert(out_r < 0.38f);
    }
}
} // namespace
int main() {
    try {
        run();
        compressed_guides_and_strength();
        presr_residual();
        temporal_residual();
        std::cout << "PASS: NR active subrects, guide unjittering/motion units, residual detail, alpha, NaN "
                     "fallback and caller state\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
