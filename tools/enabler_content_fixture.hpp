#pragma once
#include <DirectXPackedVector.h>
#include "xivrender/hdr_ui.hpp"
// Exercise the real HDR reconstruction and REST capture, not matching constant
// input/output images. A scene-wide post offset must not become a UI mask.
class EnablerContentFixture {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> linear, native, before, after, final, object_depth, object_motion;
    xivrender::hdr::DlssInput hdr_input;
    unsigned width=0,height=0;
    bool hdr=false;
    bool object_test=false, ui_test=false;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> ui_vertex;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ui_pixel,ui_fade;
    static void checked(HRESULT hr){if(FAILED(hr))throw std::runtime_error("Content fixture D3D11 failure");}
    Microsoft::WRL::ComPtr<ID3D11Texture2D> image(DXGI_FORMAT format){
        D3D11_TEXTURE2D_DESC d{};d.Width=width;d.Height=height;d.Format=format;
        d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> out;checked(device->CreateTexture2D(&d,nullptr,&out));return out;
    }
public:
    EnablerContentFixture(ID3D11Device* d,ID3D11DeviceContext* c):device(d),context(c){}
    void capture(xivrender::nr::FrameInput& input,unsigned frame,bool use_hdr,bool moving_object=false,bool ui_coverage_test=false){
        ui_test=ui_coverage_test;
        object_test=moving_object;
        const auto w=input.images.output_width,h=input.images.output_height;
        if(w!=width||h!=height||hdr!=use_hdr){
            width=w;height=h;hdr=use_hdr;hdr_input={};
            object_depth=image(DXGI_FORMAT_R32_FLOAT);object_motion=image(DXGI_FORMAT_R32G32_FLOAT);
            linear=image(DXGI_FORMAT_R16G16B16A16_FLOAT);native=image(DXGI_FORMAT_R16G16B16A16_FLOAT);
            before=image(DXGI_FORMAT_R8G8B8A8_UNORM);after=image(DXGI_FORMAT_R8G8B8A8_UNORM);final=image(DXGI_FORMAT_R8G8B8A8_UNORM);
        }
        std::vector<std::uint16_t> scene(std::size_t(width)*height*4);
        std::vector<unsigned> pre(std::size_t(width)*height),post(pre.size()),displayed(pre.size());
        const auto encode=[](float v){return v<=.0031308f?12.92f*v:1.055f*std::pow(v,1.f/2.4f)-.055f;};
        const auto pack=[](float r,float g,float b){return unsigned(std::clamp(r,0.f,1.f)*255+.5f)|(unsigned(std::clamp(g,0.f,1.f)*255+.5f)<<8)|(unsigned(std::clamp(b,0.f,1.f)*255+.5f)<<16)|0xff000000u;};
        for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x){
            const bool bar=x>=width/4+(frame%60)*12&&x<width/4+(frame%60)*12+90;
            const float r=bar?.65f:.05f,g=.07f,b=.09f;
            const auto n=std::size_t(y)*width+x;
            scene[n*4]=DirectX::PackedVector::XMConvertFloatToHalf(hdr?r:encode(r));
            scene[n*4+1]=DirectX::PackedVector::XMConvertFloatToHalf(hdr?g:encode(g));
            scene[n*4+2]=DirectX::PackedVector::XMConvertFloatToHalf(hdr?b:encode(b));scene[n*4+3]=0x3c00;
            // In-engine colour/post processing after the DLSS SDR reference.
            pre[n]=pack(encode(r)+.05f,encode(g)+.05f,encode(b)+.05f);
            // ReShade's scene-only effects, captured before REST restores UI.
            post[n]=pack((encode(r)+.05f)*.9f,(encode(g)+.05f)*.9f,(encode(b)+.05f)*.9f);
            displayed[n]=(x<120&&y<80)?pack(.8f,.1f,.6f):
                object_test&&bar?pack((encode(r)+.05f)*.9f+.02f,(encode(g)+.05f)*.9f,(encode(b)+.05f)*.9f):post[n];
        }
        context->UpdateSubresource(linear.Get(),0,nullptr,scene.data(),width*8,0);
        context->UpdateSubresource(before.Get(),0,nullptr,pre.data(),width*4,0);
        context->UpdateSubresource(after.Get(),0,nullptr,post.data(),width*4,0);
        context->UpdateSubresource(final.Get(),0,nullptr,displayed.data(),width*4,0);
        if(hdr){
            if(!xivrender::hdr::prepare_dlss(context.Get(),linear.Get(),width,height,0,0,width,height,hdr_input))throw std::runtime_error("Content HDR prepare");
            context->CopyResource(hdr_input.output.Get(),linear.Get());
            if(!xivrender::hdr::begin_nr(context.Get())||!xivrender::hdr::finish_dlss(context.Get(),native.Get(),width,height,0,0))throw std::runtime_error("Content HDR reference");
        }
        input.images.color=linear.Get();input.images.linear_hdr=hdr;
        if(object_test){
            std::vector<float> depth(std::size_t(width)*height,.2f);
            std::vector<std::array<float,2>> motion(depth.size(),{0,0});
            auto &i=input.images;
            for(unsigned y=0;y<i.guide_height;++y)for(unsigned x=0;x<i.guide_width;++x){
                const float ox=(x+.5f)*width/i.guide_width;
                const bool bar=ox>=width/4+(frame%60)*12&&ox<width/4+(frame%60)*12+90;
                depth[std::size_t(y)*width+x]=bar?.8f:.2f;
                if(bar)motion[std::size_t(y)*width+x]={-12,0};
            }
            context->UpdateSubresource(object_depth.Get(),0,nullptr,depth.data(),width*4,0);
            context->UpdateSubresource(object_motion.Get(),0,nullptr,motion.data(),width*8,0);
            i.depth=object_depth.Get();i.motion=object_motion.Get();i.depth_x=i.depth_y=i.motion_x=i.motion_y=0;
            i.motion_scale_x=i.motion_scale_y=1;
        }
        xivrender::fg::capture(input);
    }
    void compose(xivrender::fg::Presenter& output,unsigned frame,bool isolated){
        // Exercise the same native UI transmittance used by real HDR output,
        // also when REST is absent. It must protect the stationary rectangle.
        if(hdr){
            if(!ui_vertex){
                constexpr char code[]="float4 VS(uint i:SV_VertexID):SV_Position{return float4(i==2?3:-1,i==1?3:-1,0,1);}float4 PS():SV_Target{return float4(.8,.1,.6,1);}float4 Fade():SV_Target{return float4(.15,.15,.15,.5);}";
                Microsoft::WRL::ComPtr<ID3DBlob> blob;
                checked(D3DCompile(code,sizeof(code),nullptr,nullptr,nullptr,"VS","vs_5_0",0,0,&blob,nullptr));
                checked(device->CreateVertexShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,&ui_vertex));blob.Reset();
                checked(D3DCompile(code,sizeof(code),nullptr,nullptr,nullptr,"PS","ps_5_0",0,0,&blob,nullptr));
                checked(device->CreatePixelShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,&ui_pixel));
                xivrender::hdr::ui::Tag(ui_pixel.Get(),3865947726u);
                blob.Reset();checked(D3DCompile(code,sizeof(code),nullptr,nullptr,nullptr,"Fade","ps_5_0",0,0,&blob,nullptr));
                checked(device->CreatePixelShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,&ui_fade));
                xivrender::hdr::ui::Tag(ui_fade.Get(),3865947726u);
            }
            Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
            Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ui_source;
            checked(device->CreateRenderTargetView(final.Get(),nullptr,&rtv));
            checked(device->CreateShaderResourceView(before.Get(),nullptr,&ui_source));
            context->ClearState();context->OMSetRenderTargets(1,rtv.GetAddressOf(),nullptr);
            context->PSSetShaderResources(0,1,ui_source.GetAddressOf());
            context->VSSetShader(ui_vertex.Get(),nullptr,0);context->PSSetShader(ui_pixel.Get(),nullptr,0);
            context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            D3D11_VIEWPORT viewport{0,0,120,80,0,1};context->RSSetViewports(1,&viewport);
            const auto draw=[&]{context->Draw(3,0);};xivrender::hdr::ui::BeforeDraw(context.Get(),draw);draw();
            if(ui_test){
                viewport={500,320,500,80,0,1};context->RSSetViewports(1,&viewport);
                xivrender::hdr::ui::BeforeDraw(context.Get(),draw);draw();
                D3D11_BLEND_DESC blend{};auto &b=blend.RenderTarget[0];b.BlendEnable=true;b.SrcBlend=D3D11_BLEND_SRC_ALPHA;b.DestBlend=D3D11_BLEND_INV_SRC_ALPHA;b.BlendOp=D3D11_BLEND_OP_ADD;b.SrcBlendAlpha=D3D11_BLEND_ONE;b.DestBlendAlpha=D3D11_BLEND_ZERO;b.BlendOpAlpha=D3D11_BLEND_OP_ADD;b.RenderTargetWriteMask=15;
                Microsoft::WRL::ComPtr<ID3D11BlendState> state;checked(device->CreateBlendState(&blend,&state));
                context->OMSetBlendState(state.Get(),nullptr,~0u);context->PSSetShader(ui_fade.Get(),nullptr,0);
                viewport={500,200,500,80,0,1};context->RSSetViewports(1,&viewport);
                xivrender::hdr::ui::BeforeDraw(context.Get(),draw);draw();
            }
            context->ClearState();
            if(!xivrender::hdr::ui::Mask(device.Get(),width,height))throw std::runtime_error("Content fixture did not produce native UI coverage");
        }
        if(hdr)xivrender::hdr::begin_effects(before.Get());
        xivrender::fg::before_effects(before.Get());
        if(isolated)xivrender::fg::rest_capture(after.Get(),frame);
        std::string error;
        if(!output.prepare_colour(final.Get(),error))throw std::runtime_error(error);
        if(hdr&&!xivrender::hdr::present(context.Get(),final.Get(),output.target(),width,height,true))throw std::runtime_error("Content HDR presentation");
    }
};
