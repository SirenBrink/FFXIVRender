#include "xivrender/nr_feedback.hpp"
#include <d3dcompiler.h>
#include <cstdint>
#include <limits>
#include <vector>
namespace xivrender::nr {
using Microsoft::WRL::ComPtr;
namespace {
void barrier(ID3D12GraphicsCommandList *c, ID3D12Resource *r, D3D12_RESOURCE_STATES from,
             D3D12_RESOURCE_STATES to) {
    if (from == to)
        return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    c->ResourceBarrier(1, &b);
}
constexpr char source[] = R"(
cbuffer Size:register(b0) { uint Width; uint Height; float Feedback; };
Texture2D<float4> Original:register(t0);
Texture2D<float4> Previous:register(t1);
RWTexture2D<float4> Input:register(u0);
[numthreads(8,8,1)] void main(uint3 id:SV_DispatchThreadID) {
 if (id.x>=Width || id.y>=Height) return;
 float3 a=Original[id.xy].rgb, b=Previous[id.xy].rgb;
 Input[id.xy]=float4(all(isfinite(b))?max(lerp(a,b,Feedback),0):a,1);
}
)";
// Keep Faces (adapted from GITC-Uplift's faces_cs.hlsl, MIT):
// Pass 1 (Mode == 0): L1 (t0) vs twin F1 (t1, UseAutoMask=1, SkinStructure=0).
// Recovers NVIDIA's character mask from |L1 - F1| and keeps only low-frequency
// lighting changes inside the mask, writing combined output to u0 and mask to u1.
// Later passes (Mode == 1): Pass output L_n (t0) vs pass input Ref (t1) and
// recovered mask M (t2), keeping only low-frequency lighting changes inside M.
constexpr char faces_source[] = R"(
cbuffer FaceParams:register(b0) { uint Width; uint Height; uint Mode; };
Texture2D<float4> Changed:register(t0);
Texture2D<float4> Reference:register(t1);
Texture2D<float> MaskIn:register(t2);
RWTexture2D<float4> ResultOut:register(u0);
RWTexture2D<float> MaskOut:register(u1);
static const float3 LUMA = float3(0.2126, 0.7152, 0.0722);
float first_weight(float3 d, float3 ref) {
 float rel = dot(abs(d), LUMA) / (max(dot(ref, LUMA), 0.0) + 0.15);
 return saturate((rel - 0.06) / 0.14);
}
[numthreads(8,8,1)] void main(uint3 id:SV_DispatchThreadID) {
 if (id.x>=Width || id.y>=Height) return;
 int2 sz = int2(Width, Height);
 int2 p = int2(id.xy);
 float4 chg4 = Changed.Load(int3(p, 0));
 float3 chg = chg4.rgb;
 float3 ref = Reference.Load(int3(p, 0)).rgb;
 if (!all(isfinite(chg)) || !all(isfinite(ref))) {
  ResultOut[id.xy] = float4(all(isfinite(chg)) ? chg : (all(isfinite(ref)) ? ref : 0), 1);
  if (Mode == 0) MaskOut[id.xy] = 0;
  return;
 }
 float3 dSum = 0; float wSum = 0; float mSum = 0; float count = 0;
 float lMin = 1e9, lMax = -1e9;
 [unroll] for (int dy = -2; dy <= 2; ++dy) {
  [unroll] for (int dx = -2; dx <= 2; ++dx) {
   int2 q = clamp(p + int2(dx, dy) * 2, 0, sz - 1);
   float3 c = Changed.Load(int3(q, 0)).rgb;
   float3 r = Reference.Load(int3(q, 0)).rgb;
   if (!all(isfinite(c)) || !all(isfinite(r))) continue;
   float rl = max(dot(r, LUMA), 0.0);
   lMin = min(lMin, rl); lMax = max(lMax, rl);
   float3 d = c - r;
   float w = (Mode == 0) ? first_weight(d, r) : saturate(MaskIn.Load(int3(q, 0)));
   dSum += w * d;
   wSum += w;
   mSum += w;
   count += 1.0;
  }
 }
 float mask = (Mode == 0) ? saturate(count > 0 ? mSum / count : 0)
                          : saturate(MaskIn.Load(int3(p, 0)));
 if (Mode == 0) MaskOut[id.xy] = mask;
 float contrast = (lMax > lMin) ? (lMax - lMin) : 0.0;
 float effMask = smoothstep(0.10, 0.55, mask) * (1.0 - 0.35 * smoothstep(0.10, 0.35, contrast));
 float3 lpD = (wSum > 0.01) ? (dSum / wSum) : 0;
 float3 dHere = chg - ref;
 float3 outRgb = chg - effMask * (dHere - lpD);
 ResultOut[id.xy] = float4(all(isfinite(outRgb)) ? max(outRgb, 0) : chg, 1);
}
)";
bool check(HRESULT hr, std::string &error) {
    if (SUCCEEDED(hr))
        return true;
    error = "NR feedback resource/shader initialization failed: " + std::to_string(hr);
    return false;
}
} // namespace
struct Feedback::Impl {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12Resource> scratch, face_twin, face_mask;
    ComPtr<ID3D12DescriptorHeap> clear_cpu;
    ComPtr<ID3D12RootSignature> root, faces_root;
    ComPtr<ID3D12PipelineState> pipeline, faces_pipeline;
    std::vector<ComPtr<ID3D12DescriptorHeap>> free_heaps;
    unsigned width = 0, height = 0, stride = 0, face_base = 0;
    bool used = false, keep_faces = false;
    D3D12_RESOURCE_STATES twin_state = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES mask_state = D3D12_RESOURCE_STATE_COMMON;
};
Feedback::Feedback() : impl_(std::make_unique<Impl>()) {}
Feedback::~Feedback() = default;
bool Feedback::Initialize(ID3D12Device *d, unsigned w, unsigned h, std::string &error, bool keep_faces) {
    auto &s = *impl_;
    s.device = d;
    s.width = w;
    s.height = h;
    s.keep_faces = keep_faces;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC image{};
    image.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    image.Width = w;
    image.Height = h;
    image.DepthOrArraySize = image.MipLevels = 1;
    image.SampleDesc.Count = 1;
    image.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    image.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (!check(d->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &image, D3D12_RESOURCE_STATE_COMMON,
                                          nullptr, IID_PPV_ARGS(&s.scratch)),
               error))
        return false;
    if (keep_faces) {
        if (!check(d->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &image, D3D12_RESOURCE_STATE_COMMON,
                                              nullptr, IID_PPV_ARGS(&s.face_twin)),
                   error))
            return false;
        auto mdesc = image;
        mdesc.Format = DXGI_FORMAT_R16_FLOAT;
        if (!check(d->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &mdesc, D3D12_RESOURCE_STATE_COMMON,
                                              nullptr, IID_PPV_ARGS(&s.face_mask)),
                   error))
            return false;
        D3D12_DESCRIPTOR_RANGE franges[2]{};
        franges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, 0};
        franges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 0, 0, 3};
        D3D12_ROOT_PARAMETER fparams[2]{};
        fparams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        fparams[0].DescriptorTable = {2, franges};
        fparams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        fparams[1].Constants = {0, 0, 3};
        D3D12_ROOT_SIGNATURE_DESC fdesc{2, fparams, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ComPtr<ID3DBlob> fser, fdiag, fcode;
        if (!check(D3D12SerializeRootSignature(&fdesc, D3D_ROOT_SIGNATURE_VERSION_1, &fser, &fdiag), error) ||
            !check(d->CreateRootSignature(0, fser->GetBufferPointer(), fser->GetBufferSize(),
                                          IID_PPV_ARGS(&s.faces_root)),
                   error) ||
            !check(D3DCompile(faces_source, sizeof(faces_source), "NR keep faces", nullptr, nullptr, "main",
                              "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &fcode, &fdiag),
                   error))
            return false;
        D3D12_COMPUTE_PIPELINE_STATE_DESC fstate{};
        fstate.pRootSignature = s.faces_root.Get();
        fstate.CS = {fcode->GetBufferPointer(), fcode->GetBufferSize()};
        if (!check(d->CreateComputePipelineState(&fstate, IID_PPV_ARGS(&s.faces_pipeline)), error))
            return false;
    }
    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 2};
    D3D12_ROOT_PARAMETER parameters[2]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[0].DescriptorTable = {2, ranges};
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[1].Constants = {0, 0, 3};
    D3D12_ROOT_SIGNATURE_DESC desc{2, parameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> serialized, diagnostics, code;
    if (!check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &diagnostics),
               error) ||
        !check(d->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                      IID_PPV_ARGS(&s.root)),
               error) ||
        !check(D3DCompile(source, sizeof(source), "NR feedback", nullptr, nullptr, "main", "cs_5_0",
                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &diagnostics),
               error))
        return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC state{};
    state.pRootSignature = s.root.Get();
    state.CS = {code->GetBufferPointer(), code->GetBufferSize()};
    if (!check(d->CreateComputePipelineState(&state, IID_PPV_ARGS(&s.pipeline)), error))
        return false;
    D3D12_DESCRIPTOR_HEAP_DESC cpu_heap{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1,
                                        D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (!check(d->CreateDescriptorHeap(&cpu_heap, IID_PPV_ARGS(&s.clear_cpu)), error))
        return false;
    s.stride = d->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return true;
}
bool Feedback::Begin(ID3D12Resource *a, ID3D12Resource *b, unsigned passes,
                     ComPtr<ID3D12DescriptorHeap> &heap, std::string &error) {
    auto &s = *impl_;
    const UINT mix_count = passes > 1 ? 4 * (passes - 1) : 0;
    const UINT face_count = s.keep_faces ? 10 : 0; // 5 descriptors for pass 0 + 5 for later passes
    const UINT needed = std::max(1u, mix_count + face_count);
    heap.Reset();
    for (auto it = s.free_heaps.begin(); it != s.free_heaps.end(); ++it) {
        if (*it && (*it)->GetDesc().NumDescriptors >= needed) {
            heap = std::move(*it);
            s.free_heaps.erase(it);
            break;
        }
    }
    if (!heap) {
        D3D12_DESCRIPTOR_HEAP_DESC d{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, needed,
                                     D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        if (!check(s.device->CreateDescriptorHeap(&d, IID_PPV_ARGS(&heap)), error))
            return false;
    }
    auto handle = heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.Format = srv.Format;
    uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    s.device->CreateUnorderedAccessView(b, nullptr, &uav, s.clear_cpu->GetCPUDescriptorHandleForHeapStart());
    for (unsigned i = 1; i < passes; ++i) {
        s.device->CreateShaderResourceView(a, &srv, handle);
        handle.ptr += s.stride;
        s.device->CreateShaderResourceView(b, &srv, handle);
        handle.ptr += s.stride;
        s.device->CreateUnorderedAccessView(s.scratch.Get(), nullptr, &uav, handle);
        handle.ptr += s.stride;
        s.device->CreateUnorderedAccessView(b, nullptr, &uav, handle);
        handle.ptr += s.stride;
    }
    if (s.keep_faces) {
        s.face_base = mix_count;
        auto msrv = srv;
        msrv.Format = DXGI_FORMAT_R16_FLOAT;
        auto muav = uav;
        muav.Format = DXGI_FORMAT_R16_FLOAT;
        // Table 0 (pass 0): t0=output(L1), t1=face_twin(F1), t2=face_mask(unused), u0=scratch, u1=face_mask
        s.device->CreateShaderResourceView(b, &srv, handle); handle.ptr += s.stride;
        s.device->CreateShaderResourceView(s.face_twin.Get(), &srv, handle); handle.ptr += s.stride;
        s.device->CreateShaderResourceView(s.face_mask.Get(), &msrv, handle); handle.ptr += s.stride;
        s.device->CreateUnorderedAccessView(s.scratch.Get(), nullptr, &uav, handle); handle.ptr += s.stride;
        s.device->CreateUnorderedAccessView(s.face_mask.Get(), nullptr, &muav, handle); handle.ptr += s.stride;
        // Table 1 (later passes): t0=output(Ln), t1=scratch(Ref), t2=face_mask(M), u0=face_twin, u1=face_mask(unused)
        s.device->CreateShaderResourceView(b, &srv, handle); handle.ptr += s.stride;
        s.device->CreateShaderResourceView(s.scratch.Get(), &srv, handle); handle.ptr += s.stride;
        s.device->CreateShaderResourceView(s.face_mask.Get(), &msrv, handle); handle.ptr += s.stride;
        s.device->CreateUnorderedAccessView(s.face_twin.Get(), nullptr, &uav, handle); handle.ptr += s.stride;
        s.device->CreateUnorderedAccessView(s.face_mask.Get(), nullptr, &muav, handle); handle.ptr += s.stride;
    }
    return true;
}
void Feedback::Reclaim(ComPtr<ID3D12DescriptorHeap> &&heap) noexcept {
    if (!heap)
        return;
    auto &s = *impl_;
    if (s.free_heaps.size() < 8)
        try {
            s.free_heaps.push_back(std::move(heap));
        } catch (...) {
        }
}
ID3D12Resource *Feedback::Mix(ID3D12GraphicsCommandList *c, ID3D12DescriptorHeap *heap, unsigned pass,
                              float feedback) {
    auto &s = *impl_;
    barrier(c, s.scratch.Get(),
            s.used ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COMMON,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    s.used = true;
    c->SetPipelineState(s.pipeline.Get());
    c->SetComputeRootSignature(s.root.Get());
    c->SetDescriptorHeaps(1, &heap);
    auto table = heap->GetGPUDescriptorHandleForHeapStart();
    table.ptr += std::uint64_t(4 * (pass - 1)) * s.stride;
    c->SetComputeRootDescriptorTable(0, table);
    struct {
        unsigned width, height;
        float feedback;
    } constants{s.width, s.height, feedback};
    c->SetComputeRoot32BitConstants(1, 3, &constants, 0);
    c->Dispatch((s.width + 7) / 8, (s.height + 7) / 8, 1);
    barrier(c, s.scratch.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    return s.scratch.Get();
}
void Feedback::ClearOutput(ID3D12GraphicsCommandList *c, ID3D12DescriptorHeap *heap, unsigned pass,
                           ID3D12Resource *output) {
    const auto &s = *impl_;
    const auto offset = std::uint64_t(4 * (pass - 1) + 3) * s.stride;
    const auto cpu = s.clear_cpu->GetCPUDescriptorHandleForHeapStart();
    auto gpu = heap->GetGPUDescriptorHandleForHeapStart();
    gpu.ptr += offset;
    const float invalid = std::numeric_limits<float>::quiet_NaN();
    const float unwritten[]{invalid, invalid, invalid, 0};
    c->ClearUnorderedAccessViewFloat(gpu, cpu, output, unwritten, 0, nullptr);
    D3D12_RESOURCE_BARRIER ordered{};
    ordered.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    ordered.UAV.pResource = output;
    c->ResourceBarrier(1, &ordered);
}
ID3D12Resource *Feedback::FaceTwin() const {
    return impl_->face_twin.Get();
}
void Feedback::PrepareFaceTwin(ID3D12GraphicsCommandList *c) {
    auto &s = *impl_;
    if (!s.face_twin) return;
    barrier(c, s.face_twin.Get(), s.twin_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    s.twin_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
}
void Feedback::CombineFaces(ID3D12GraphicsCommandList *c, ID3D12DescriptorHeap *heap, unsigned pass,
                            ID3D12Resource *output) {
    auto &s = *impl_;
    if (!s.keep_faces || !s.faces_pipeline || !s.face_twin || !s.face_mask) return;
    const UINT face_base = s.face_base;
    const bool first = (pass == 0);
    // Transition output (UAV -> SRV) and working targets for KeepFaces compute shader.
    barrier(c, output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (first) {
        barrier(c, s.face_twin.Get(), s.twin_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        s.twin_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        barrier(c, s.scratch.Get(),
                s.used ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COMMON,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        s.used = true;
        barrier(c, s.face_mask.Get(), s.mask_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        s.mask_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    } else {
        barrier(c, s.face_mask.Get(), s.mask_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        s.mask_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        barrier(c, s.face_twin.Get(), s.twin_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        s.twin_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }
    c->SetPipelineState(s.faces_pipeline.Get());
    c->SetComputeRootSignature(s.faces_root.Get());
    c->SetDescriptorHeaps(1, &heap);
    auto table = heap->GetGPUDescriptorHandleForHeapStart();
    table.ptr += std::uint64_t(face_base + (first ? 0u : 5u)) * s.stride;
    c->SetComputeRootDescriptorTable(0, table);
    struct { unsigned width, height, mode; } constants{s.width, s.height, first ? 0u : 1u};
    c->SetComputeRoot32BitConstants(1, 3, &constants, 0);
    c->Dispatch((s.width + 7) / 8, (s.height + 7) / 8, 1);
    // Copy combined result back into output and restore states cleanly.
    ID3D12Resource *src = first ? s.scratch.Get() : s.face_twin.Get();
    barrier(c, src, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    barrier(c, output, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    c->CopyResource(output, src);
    barrier(c, output, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (first) {
        barrier(c, s.scratch.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        barrier(c, s.face_mask.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        s.mask_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    } else {
        barrier(c, s.face_twin.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        s.twin_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }
}
void Feedback::Finish(ID3D12GraphicsCommandList *c) {
    auto &s = *impl_;
    if (s.used)
        barrier(c, s.scratch.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                D3D12_RESOURCE_STATE_COMMON);
    s.used = false;
    if (s.face_twin && s.twin_state != D3D12_RESOURCE_STATE_COMMON) {
        barrier(c, s.face_twin.Get(), s.twin_state, D3D12_RESOURCE_STATE_COMMON);
        s.twin_state = D3D12_RESOURCE_STATE_COMMON;
    }
    if (s.face_mask && s.mask_state != D3D12_RESOURCE_STATE_COMMON) {
        barrier(c, s.face_mask.Get(), s.mask_state, D3D12_RESOURCE_STATE_COMMON);
        s.mask_state = D3D12_RESOURCE_STATE_COMMON;
    }
}
} // namespace xivrender::nr
