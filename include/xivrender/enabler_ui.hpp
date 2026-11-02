#pragma once
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <string>

namespace xivrender::fg {
// Descriptors belong to fenced output groups; they are never overwritten while
// a preceding group can still use them. Composition happens on the producer.
class EnablerUi {
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
    unsigned stride=0;
public:
    bool initialize(ID3D12Device *device,std::string &error){
        if(pipeline)return true;
        constexpr char shader[]=R"(
Texture2D<float4> Real:register(t0),Scene:register(t1);
Texture2D<float> Transmittance:register(t2);
RWTexture2D<float4> Generated:register(u0);
cbuffer Params:register(b0){uint Width,Height,PQ;};
float3 decode(float3 x){
 if(PQ){float3 p=pow(saturate(x),32.0/2523);return pow(max(p-3424.0/4096,0)/max(2413.0/128-(2392.0/128)*p,1e-6),16384.0/2610);}
 return float3(x.r<=.04045?x.r/12.92:pow((x.r+.055)/1.055,2.4),x.g<=.04045?x.g/12.92:pow((x.g+.055)/1.055,2.4),x.b<=.04045?x.b/12.92:pow((x.b+.055)/1.055,2.4));
}
float3 encode(float3 x){
 x=max(x,0);if(PQ){float3 p=pow(x,2610.0/16384);return pow((3424.0/4096+(2413.0/128)*p)/(1+(2392.0/128)*p),2523.0/32);}
 return float3(x.r<=.0031308?12.92*x.r:1.055*pow(x.r,1/2.4)-.055,x.g<=.0031308?12.92*x.g:1.055*pow(x.g,1/2.4)-.055,x.b<=.0031308?12.92*x.b:1.055*pow(x.b,1/2.4)-.055);
}
[numthreads(8,8,1)]void Main(uint3 p:SV_DispatchThreadID){
 if(p.x>=Width||p.y>=Height)return;
 float t=saturate(Transmittance[p.xy]);if(t>=1)return;
 float4 real=Real[p.xy];if(t<=0){Generated[p.xy]=real;return;}
 float3 ui=decode(real.rgb)-t*decode(Scene[p.xy].rgb);
 Generated[p.xy]=float4(encode(t*decode(Generated[p.xy].rgb)+ui),real.a);
})";
        Microsoft::WRL::ComPtr<ID3DBlob> code,signature,detail;
        auto hr=D3DCompile(shader,sizeof(shader),nullptr,nullptr,nullptr,"Main","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&detail);
        if(FAILED(hr)){error="Enabler UI shader compilation failed";return false;}
        D3D12_DESCRIPTOR_RANGE ranges[2]{};
        ranges[0]={D3D12_DESCRIPTOR_RANGE_TYPE_SRV,3,0,0,0};
        ranges[1]={D3D12_DESCRIPTOR_RANGE_TYPE_UAV,1,0,0,3};
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[0].DescriptorTable={2,ranges};
        params[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;params[1].Constants={0,0,3};
        D3D12_ROOT_SIGNATURE_DESC desc{};desc.NumParameters=2;desc.pParameters=params;
        hr=D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,&signature,&detail);
        if(SUCCEEDED(hr))hr=device->CreateRootSignature(0,signature->GetBufferPointer(),signature->GetBufferSize(),IID_PPV_ARGS(&root));
        D3D12_COMPUTE_PIPELINE_STATE_DESC ps{};ps.pRootSignature=root.Get();ps.CS={code->GetBufferPointer(),code->GetBufferSize()};
        if(SUCCEEDED(hr))hr=device->CreateComputePipelineState(&ps,IID_PPV_ARGS(&pipeline));
        D3D12_DESCRIPTOR_HEAP_DESC hd{};hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;hd.NumDescriptors=2*5*4;hd.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if(SUCCEEDED(hr))hr=device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&heap));
        if(FAILED(hr)){pipeline.Reset();error="Enabler UI pipeline creation failed: "+std::to_string(unsigned(hr));return false;}
        stride=device->GetDescriptorHandleIncrementSize(hd.Type);return true;
    }
    void dispatch(ID3D12Device *device,ID3D12GraphicsCommandList *cmd,unsigned group,unsigned phase,
                  ID3D12Resource *real,ID3D12Resource *scene,ID3D12Resource *coverage,ID3D12Resource *generated){
        auto cpu=heap->GetCPUDescriptorHandleForHeapStart();auto gpu=heap->GetGPUDescriptorHandleForHeapStart();
        const auto offset=(group*5+phase)*4*stride;cpu.ptr+=offset;gpu.ptr+=offset;
        for(auto *image:{real,scene,coverage}){
            D3D12_SHADER_RESOURCE_VIEW_DESC v{};v.Format=image->GetDesc().Format;
            v.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;v.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;v.Texture2D.MipLevels=1;
            device->CreateShaderResourceView(image,&v,cpu);cpu.ptr+=stride;
        }
        D3D12_UNORDERED_ACCESS_VIEW_DESC v{};v.Format=generated->GetDesc().Format;v.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
        device->CreateUnorderedAccessView(generated,nullptr,&v,cpu);
        D3D12_RESOURCE_BARRIER barrier{};barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_UAV;barrier.UAV.pResource=generated;cmd->ResourceBarrier(1,&barrier);
        ID3D12DescriptorHeap *heaps[]{heap.Get()};cmd->SetDescriptorHeaps(1,heaps);
        cmd->SetComputeRootSignature(root.Get());cmd->SetPipelineState(pipeline.Get());cmd->SetComputeRootDescriptorTable(0,gpu);
        const auto d=generated->GetDesc();const unsigned args[]{unsigned(d.Width),d.Height,d.Format==DXGI_FORMAT_R10G10B10A2_UNORM?1u:0u};
        cmd->SetComputeRoot32BitConstants(1,3,args,0);cmd->Dispatch((args[0]+7)/8,(args[1]+7)/8,1);
    }
    void reset(){heap.Reset();pipeline.Reset();root.Reset();}
    void abandon(){heap.Detach();pipeline.Detach();root.Detach();}
};
}
