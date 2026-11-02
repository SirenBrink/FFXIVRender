#pragma once
#include "nr_pipeline.hpp"
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cmath>

namespace xivrender::guides {
// Output-resolution current-to-previous UV displacement, captured while the
// native SR inputs still belong to this real frame. Never writes game inputs.
class MotionImage {
    template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;
    Ptr<ID3D11Device> device;
    Ptr<ID3D11DeviceContext1> context;
    Ptr<ID3DDeviceContextState> state;
    Ptr<ID3D11VertexShader> vs;
    Ptr<ID3D11PixelShader> ps;
    Ptr<ID3D11Buffer> constants;
    Ptr<ID3D11Texture2D> image;
    Ptr<ID3D11RenderTargetView> target;
    Ptr<ID3D11ShaderResourceView> view;
    unsigned width=0,height=0;
    std::uint64_t previous_frame=0;
    const void *feature=nullptr;
    float previous_jitter[2]{};
public:
    ID3D11ShaderResourceView *View() const {return view.Get();}
    unsigned Width() const {return width;}
    unsigned Height() const {return height;}
    void Reset(){*this=MotionImage{};}
    bool Capture(ID3D11Device *d,const nr::FrameInput &input) {
        const auto &f=input.images;
        if(!d || !f.motion || !f.output_width || !f.output_height || !f.guide_width || !f.guide_height ||
           !f.motion_width || !f.motion_height || !std::isfinite(f.motion_scale_x) || !std::isfinite(f.motion_scale_y) ||
           !std::isfinite(f.jitter_x) || !std::isfinite(f.jitter_y)) return false;
        D3D11_TEXTURE2D_DESC desc{};f.motion->GetDesc(&desc);
        if(desc.SampleDesc.Count!=1 || desc.ArraySize!=1 || f.motion_x>desc.Width || f.motion_y>desc.Height ||
           f.motion_width>desc.Width-f.motion_x || f.motion_height>desc.Height-f.motion_y) return false;
        if(device.Get()!=d){Reset();device=d;}
        if(!state) {
            Ptr<ID3D11Device1> d1;Ptr<ID3D11DeviceContext> c;
            if(FAILED(d->QueryInterface(IID_PPV_ARGS(&d1)))) return false;
            d->GetImmediateContext(&c);if(FAILED(c.As(&context))) return false;
            const auto level=d->GetFeatureLevel();D3D_FEATURE_LEVEL selected;
            if(FAILED(d1->CreateDeviceContextState(0,&level,1,D3D11_SDK_VERSION,__uuidof(ID3D11Device),&selected,&state)))return false;
            constexpr char shader[]=R"(
Texture2D<float2> Motion:register(t0);
cbuffer Params:register(b0){uint2 Origin;uint2 Size;float2 Output;float2 Scale;float2 Jitter;float2 RemoveJitter;uint Reset;float3 Pad;};
float4 VS(uint i:SV_VertexID):SV_Position {float2 uv=float2((i<<1)&2,i&2);return float4(uv*float2(2,-2)+float2(-1,1),0,1);}
float2 PS(float4 p:SV_Position):SV_Target {
 float2 uv=p.xy/Output+Jitter;
 uint2 at=uint2(clamp(floor(uv*Size),0,float2(Size)-1));
 float2 mv=Motion.Load(int3(Origin+at,0))*Scale-RemoveJitter;
 return Reset || !all(isfinite(mv))?float2(2,2):clamp(mv,-2,2);
})";
            Ptr<ID3DBlob> v,p;
            if(FAILED(D3DCompile(shader,sizeof(shader),"XIVRender motion",nullptr,nullptr,"VS","vs_5_0",0,0,&v,nullptr)) ||
               FAILED(D3DCompile(shader,sizeof(shader),"XIVRender motion",nullptr,nullptr,"PS","ps_5_0",0,0,&p,nullptr)) ||
               FAILED(d->CreateVertexShader(v->GetBufferPointer(),v->GetBufferSize(),nullptr,&vs)) ||
               FAILED(d->CreatePixelShader(p->GetBufferPointer(),p->GetBufferSize(),nullptr,&ps))) {Reset();return false;}
            D3D11_BUFFER_DESC bd{};bd.ByteWidth=64;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            if(FAILED(d->CreateBuffer(&bd,nullptr,&constants))){Reset();return false;}
        }
        Ptr<ID3D11ShaderResourceView> source;
        if(FAILED(d->CreateShaderResourceView(f.motion,nullptr,&source))) return false;
        if(!image || width!=f.output_width || height!=f.output_height) {
            image.Reset();target.Reset();view.Reset();
            D3D11_TEXTURE2D_DESC td{};td.Width=f.output_width;td.Height=f.output_height;
            td.MipLevels=td.ArraySize=td.SampleDesc.Count=1;td.Format=DXGI_FORMAT_R16G16_FLOAT;
            td.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
            if(FAILED(d->CreateTexture2D(&td,nullptr,&image)) || FAILED(d->CreateRenderTargetView(image.Get(),nullptr,&target)) ||
               FAILED(d->CreateShaderResourceView(image.Get(),nullptr,&view))){Reset();return false;}
            width=td.Width;height=td.Height;previous_frame=0;
        }
        struct Params {unsigned origin[2],size[2];float output[2],scale[2],jitter[2],remove[2];unsigned reset;float pad[3];} b{};
        static_assert(sizeof(b)==64);
        b.origin[0]=f.motion_x;b.origin[1]=f.motion_y;b.size[0]=f.motion_width;b.size[1]=f.motion_height;
        b.output[0]=float(width);b.output[1]=float(height);
        b.scale[0]=f.motion_scale_x/width;b.scale[1]=f.motion_scale_y/height;
        b.jitter[0]=f.jitter_x/f.guide_width;b.jitter[1]=f.jitter_y/f.guide_height;
        b.reset=input.reset || previous_frame+1!=input.frame_id || feature!=input.sr_feature;
        if(input.motion_jittered) for(unsigned i=0;i<2;++i)b.remove[i]=previous_jitter[i]-b.jitter[i];
        Ptr<ID3DDeviceContextState> saved;context->SwapDeviceContextState(state.Get(),&saved);
        context->ClearState();context->UpdateSubresource(constants.Get(),0,nullptr,&b,0,0);
        D3D11_VIEWPORT vp{0,0,float(width),float(height),0,1};context->RSSetViewports(1,&vp);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs.Get(),nullptr,0);context->PSSetShader(ps.Get(),nullptr,0);
        context->PSSetConstantBuffers(0,1,constants.GetAddressOf());context->PSSetShaderResources(0,1,source.GetAddressOf());
        context->OMSetRenderTargets(1,target.GetAddressOf(),nullptr);context->Draw(3,0);
        context->ClearState();context->SwapDeviceContextState(saved.Get(),nullptr);
        previous_frame=input.frame_id;feature=input.sr_feature;
        previous_jitter[0]=b.jitter[0];previous_jitter[1]=b.jitter[1];return true;
    }
};
}
