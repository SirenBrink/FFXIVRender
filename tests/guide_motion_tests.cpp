#include "xivrender/guide_motion.hpp"
#include <DirectXPackedVector.h>
#include <array>
#include <cassert>
#include <iostream>
using Microsoft::WRL::ComPtr;
int main() {
    ComPtr<ID3D11Device> d;ComPtr<ID3D11DeviceContext> c;
    assert(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&d,nullptr,&c)));
    std::array<std::array<float,2>,64> pixels;pixels.fill({99,99});
    for(unsigned y=2;y<6;++y)for(unsigned x=2;x<6;++x)pixels[y*8+x]={2,-4};
    D3D11_TEXTURE2D_DESC td{};td.Width=td.Height=8;td.MipLevels=td.ArraySize=td.SampleDesc.Count=1;
    td.Format=DXGI_FORMAT_R32G32_FLOAT;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA initial{pixels.data(),64,0};ComPtr<ID3D11Texture2D> source;
    assert(SUCCEEDED(d->CreateTexture2D(&td,&initial,&source)));
    xivrender::nr::FrameInput input;auto &f=input.images;
    f.motion=source.Get();f.motion_x=f.motion_y=2;f.motion_width=f.motion_height=4;
    f.guide_width=f.guide_height=4;f.output_width=f.output_height=8;
    input.sr_feature=source.Get();input.frame_id=1;
    xivrender::guides::MotionImage image;
    D3D11_VIEWPORT expected{1,2,7,6,.1f,.9f};c->RSSetViewports(1,&expected);
    const auto check=[&](float ex,float ey) {
        assert(image.Capture(d.Get(),input));
        D3D11_VIEWPORT actual{};UINT count=1;c->RSGetViewports(&count,&actual);
        assert(count==1 && !memcmp(&actual,&expected,sizeof(actual)));
        ComPtr<ID3D11Resource> resource;image.View()->GetResource(&resource);
        ComPtr<ID3D11Texture2D> texture;assert(SUCCEEDED(resource.As(&texture)));texture->GetDesc(&td);
        td.BindFlags=0;td.Usage=D3D11_USAGE_STAGING;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> read;assert(SUCCEEDED(d->CreateTexture2D(&td,nullptr,&read)));
        c->CopyResource(read.Get(),texture.Get());D3D11_MAPPED_SUBRESOURCE mapped{};
        assert(SUCCEEDED(c->Map(read.Get(),0,D3D11_MAP_READ,0,&mapped)));
        for(unsigned y=0;y<8;++y)for(unsigned x=0;x<8;++x){
            const auto *v=reinterpret_cast<const DirectX::PackedVector::HALF*>(static_cast<const char*>(mapped.pData)+y*mapped.RowPitch)+x*2;
            assert(std::abs(DirectX::PackedVector::XMConvertHalfToFloat(v[0])-ex)<.001f);
            assert(std::abs(DirectX::PackedVector::XMConvertHalfToFloat(v[1])-ey)<.001f);
        }
        c->Unmap(read.Get(),0);
    };
    check(2,2);++input.frame_id;check(.25f,-.5f);
    ++input.frame_id;input.motion_jittered=true;f.jitter_x=.25f;check(.3125f,-.5f);
    ++input.frame_id;f.jitter_x=-.25f;check(.125f,-.5f);
    input.frame_id+=2;check(2,2);++input.frame_id;input.reset=true;check(2,2);
    image.Reset();assert(!image.View());
    std::cout<<"PASS: native motion crop, UV scale, jitter removal, camera cuts, frame gaps, state restoration and release\n";
}
