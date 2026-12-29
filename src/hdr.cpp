#include "xivrender/hdr.hpp"
#include "xivrender/gpu_telemetry.hpp"
#include "xivrender/preview.hpp"
#include "xivrender/hdr_composition.hpp"
#include "xivrender/fg_policy.hpp"
#include "xivrender/d3d11_identity.hpp"
#include "xivrender/hdr_scene.hpp"
#include "xivrender/video_hdr.hpp"
#include "xivrender/app.hpp"
#include <MinHook.h>
#include <d3dcompiler.h>
#include <d3d11_1.h>
#include <atomic>
#include <array>
#include <mutex>
#include <sstream>
#include <map>
namespace xivrender::hdr {
using Microsoft::WRL::ComPtr;
namespace {
std::atomic<bool> enabled{false};
std::atomic<bool> external_passthrough_active{false};
std::atomic<bool> fg_ui{false};
std::atomic<bool> presented_scene{false};
std::atomic<bool> retry_requested{false};
std::atomic<float> vignette_strength_live{1.0f};
std::atomic<float> bloom_radius_live{1.0f};
std::mutex options_mutex;
HdrSettings requested;
FrameGeneration requested_provider = FrameGeneration::Off;
bool requested_fsr_mfg = false;
DisplayInfo display;
FailureDiagnosis current_failure;
bool valid_peak() {
    return std::isfinite(display.peak) && display.peak >= 80 && display.peak <= 10000;
}
HdrSettings resolve_display(HdrSettings hdr, FrameGeneration provider, bool fsr_mfg = false) {
    if (!hdr.automatic_display) {
        if (hdr.enabled && hdr.output == HdrOutput::ScRgb16Float &&
            !fg::supported_format(provider, DXGI_FORMAT_R16G16B16A16_FLOAT, true, fsr_mfg))
            hdr.output = HdrOutput::Pq10;
        return hdr;
    }
    hdr.enabled = hdr.enabled && display.known && display.hdr;
    hdr.output = display.bits > 10 &&
                         fg::supported_format(provider, DXGI_FORMAT_R16G16B16A16_FLOAT, true, fsr_mfg)
        ? HdrOutput::ScRgb16Float : HdrOutput::Pq10;
    if (display.hdr && valid_peak()) hdr.peak_nits = display.peak;
    hdr.paper_white_nits = std::min(hdr.paper_white_nits, hdr.peak_nits);
    hdr.ui_white_nits = std::min(hdr.ui_white_nits, hdr.peak_nits);
    return hdr;
}
std::string message = "HDR is disabled";
thread_local bool inside = false;
struct Entry {
    bool prior = inside;
    Entry() {
        inside = true;
    }
    ~Entry() {
        inside = prior;
    }
};
using Draw = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, UINT, UINT);
using DrawIndexed = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, UINT, UINT, INT);
using DrawInstanced = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, UINT, UINT, UINT, UINT);
using DrawIndexedInstanced = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, UINT, UINT, UINT, INT, UINT);
using Copy = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, ID3D11Resource *, ID3D11Resource *);
using CopyRegion = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, ID3D11Resource *, UINT, UINT, UINT, UINT,
                                             ID3D11Resource *, UINT, const D3D11_BOX *);
using Finish = HRESULT(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, BOOL, ID3D11CommandList **);
using Execute = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, ID3D11CommandList *, BOOL);
using Clear = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, ID3D11RenderTargetView *, const FLOAT *);
using Indirect = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, ID3D11Buffer *, UINT);
using Auto = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *);
using ClearDepth = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *,ID3D11DepthStencilView *,UINT,FLOAT,UINT8);
using QueryEvent = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *,ID3D11Asynchronous *);
struct Functions {
    Draw draw = nullptr;
    DrawIndexed indexed = nullptr;
    DrawInstanced instanced = nullptr;
    DrawIndexedInstanced indexed_instanced = nullptr;
    Copy copy = nullptr;
    CopyRegion region = nullptr;
    Finish finish = nullptr;
    Execute execute = nullptr;
    Clear clear = nullptr;
    Auto automatic = nullptr;
    ClearDepth clear_depth=nullptr;
    QueryEvent begin_query=nullptr,end_query=nullptr;
    Indirect indirect = nullptr, indexed_indirect = nullptr;
};
Functions functions[2];
std::atomic<bool> kinds_ready[2]{};
ComPtr<ID3D11DeviceContext> hooked;
ComPtr<ID3D11Device> hook_device;
std::mutex hook_mutex;
std::vector<void *> native_hook_targets;
std::map<void *, void *> trampolines;
std::atomic<unsigned> calls{0};
struct Call {
    Call() {
        ++calls;
    }
    ~Call() {
        --calls;
    }
};
inline constexpr GUID record_id = {
    0x79e9bc48, 0x2330, 0x4139, {0xb8, 0x1c, 0x82, 0xc8, 0xb3, 0x43, 0x2a, 0xb6}};
struct Recording final : IUnknown {
    std::atomic<ULONG> references{1};
    scene::Graph graph;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (id != __uuidof(IUnknown))
            return E_NOINTERFACE;
        *out = static_cast<IUnknown *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++references;
    }
    ULONG STDMETHODCALLTYPE Release() override {
        auto n = --references;
        if (!n)
            delete this;
        return n;
    }
};
ComPtr<Recording> recording(ID3D11DeviceChild *object) {
    IUnknown *data = nullptr;
    UINT size = sizeof(data);
    ComPtr<Recording> result;
    if (object && SUCCEEDED(object->GetPrivateData(record_id, &size, &data)) && data)
        result.Attach(static_cast<Recording *>(data));
    return result;
}
unsigned kind(ID3D11DeviceContext *c) {
    return c != hooked.Get() && c->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED ? 1u : 0u;
}
Functions &originals(ID3D11DeviceContext *c) {
    const auto k = kind(c);
    if (kinds_ready[k].load(std::memory_order_acquire))
        return functions[k];
    return functions[kinds_ready[0].load(std::memory_order_acquire) ? 0u : 1u];
}
bool tracked(ID3D11DeviceContext *c, const ComPtr<Recording> &record) {
    return c == hooked.Get() || bool(record);
}
// Adapted from RenoDX FFXIV (MIT, Ersh/Pumbo/ShortFuse): optional live vignette
// strength (PS 0xCDC56365) and bloom blur radius (VS 0xFE5B6B3E / 0x9B242D09).
inline constexpr GUID post_effect_tag = {
    0xa53c48e1, 0x9b72, 0x4d1e, {0x82, 0x41, 0x6f, 0x19, 0x3b, 0x5c, 0x77, 0x04}};
constexpr char vignette_ps_hlsl[] = R"(
cbuffer cVignettingParam : register(b0) { float4 cVignettingParam[2] : packoffset(c0); }
cbuffer cb13 : register(b13) { float4 PostParams : packoffset(c0); }
void main(float4 v0 : SV_POSITION0, float2 v1 : TEXCOORD0, out float4 o0 : SV_TARGET0) {
  float2 p = cVignettingParam[0].xy * v1.xy;
  float r = (dot(p, p) - cVignettingParam[0].z) * PostParams.x;
  o0.w = saturate(cVignettingParam[0].w * r);
  o0.xyz = cVignettingParam[1].xyz;
})";
constexpr char bloom1_vs_hlsl[] = R"(
cbuffer cParam : register(b0) { float4 cParam[3] : packoffset(c0); }
cbuffer cSamplingOffset : register(b1) { float4 cSamplingOffset[8] : packoffset(c0); }
cbuffer cb13 : register(b13) { float4 PostParams : packoffset(c0); }
void main(float4 v0 : POSITION0, out float4 o0 : SV_POSITION0, out float4 o1 : TEXCOORD0,
          out float4 o2 : TEXCOORD1, out float4 o3 : TEXCOORD2, out float4 o4 : TEXCOORD3,
          out float4 o5 : TEXCOORD4) {
  float radiusMult = PostParams.y;
  float2 pos = v0.xy * cParam[0].xy + cParam[0].zw;
  o0 = float4(pos * float2(2, -2) + float2(-1, 1), cParam[2].x, 1);
  o1 = float4((cSamplingOffset[4].xy * radiusMult + v0.zw) * cParam[1].xy + cParam[1].zw, 0, 0);
  o2 = (cSamplingOffset[0].xyzw * radiusMult + v0.zwzw) * cParam[1].xyxy + cParam[1].zwzw;
  o3 = (cSamplingOffset[1].xyzw * radiusMult + v0.zwzw) * cParam[1].xyxy + cParam[1].zwzw;
  o4 = (cSamplingOffset[2].xyzw * radiusMult + v0.zwzw) * cParam[1].xyxy + cParam[1].zwzw;
  o5 = (cSamplingOffset[3].xyzw * radiusMult + v0.zwzw) * cParam[1].xyxy + cParam[1].zwzw;
})";
constexpr char bloom2_vs_hlsl[] = R"(
cbuffer cParam : register(b0) { float4 cParam[3] : packoffset(c0); }
cbuffer cSamplingOffset : register(b1) { float4 cSamplingOffset[8] : packoffset(c0); }
cbuffer cb13 : register(b13) { float4 PostParams : packoffset(c0); }
void main(float4 v0 : POSITION0, out float4 o0 : SV_POSITION0, out float4 o1 : TEXCOORD0,
          out float4 o2 : TEXCOORD1, out float4 o3 : TEXCOORD2, out float4 o4 : TEXCOORD3) {
  float radiusMult = PostParams.y;
  float2 pos = v0.xy * cParam[0].xy + cParam[0].zw;
  o0 = float4(pos * float2(2, -2) + float2(-1, 1), cParam[2].x, 1);
  o1 = float4((cSamplingOffset[3].xy * radiusMult + v0.zw) * cParam[1].xy + cParam[1].zw, 0, 0);
  o2 = (cSamplingOffset[0].xyzw * radiusMult + v0.zwzw) * cParam[1].xyxy + cParam[1].zwzw;
  o3 = (cSamplingOffset[1].xyzw * radiusMult + v0.zwzw) * cParam[1].xyxy + cParam[1].zwzw;
  o4 = (cSamplingOffset[2].xyzw * radiusMult + v0.zwzw) * cParam[1].xyxy + cParam[1].zwzw;
})";
struct PostEffects {
    std::mutex mutex;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11PixelShader> vignette_ps;
    ComPtr<ID3D11VertexShader> bloom1_vs, bloom2_vs;
    ComPtr<ID3D11Buffer> cbuf;
    bool initialized = false, failed = false;
    bool ensure(ID3D11Device *d) {
        if (initialized && device.Get() == d)
            return !failed;
        device = d;
        vignette_ps.Reset();
        bloom1_vs.Reset();
        bloom2_vs.Reset();
        cbuf.Reset();
        initialized = true;
        failed = true;
        auto compile = [](const char *src, size_t len, const char *profile, ComPtr<ID3DBlob> &out) {
            return SUCCEEDED(D3DCompile(src, len, nullptr, nullptr, nullptr, "main", profile, 0, 0, &out, nullptr));
        };
        ComPtr<ID3DBlob> ps_blob, vs1_blob, vs2_blob;
        if (!compile(vignette_ps_hlsl, sizeof(vignette_ps_hlsl), "ps_5_0", ps_blob) ||
            !compile(bloom1_vs_hlsl, sizeof(bloom1_vs_hlsl), "vs_5_0", vs1_blob) ||
            !compile(bloom2_vs_hlsl, sizeof(bloom2_vs_hlsl), "vs_5_0", vs2_blob))
            return false;
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 16;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(d->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &vignette_ps)) ||
            FAILED(d->CreateVertexShader(vs1_blob->GetBufferPointer(), vs1_blob->GetBufferSize(), nullptr, &bloom1_vs)) ||
            FAILED(d->CreateVertexShader(vs2_blob->GetBufferPointer(), vs2_blob->GetBufferSize(), nullptr, &bloom2_vs)) ||
            FAILED(d->CreateBuffer(&bd, nullptr, &cbuf)))
            return false;
        failed = false;
        return true;
    }
    void reset() {
        std::lock_guard lock(mutex);
        device.Reset();
        vignette_ps.Reset();
        bloom1_vs.Reset();
        bloom2_vs.Reset();
        cbuf.Reset();
        initialized = failed = false;
    }
};
PostEffects &post_effects() {
    static auto *value = new PostEffects;
    return *value;
}
template <class F> void draw_with_post_effects(ID3D11DeviceContext *c, F &&original) {
    const float vig = vignette_strength_live.load(std::memory_order_relaxed);
    const float bloom = bloom_radius_live.load(std::memory_order_relaxed);
    if (vig >= 0.999f && bloom >= 0.999f) {
        original();
        return;
    }
    UINT vig_tag = 0, bloom_tag = 0, sz = sizeof(UINT);
    ComPtr<ID3D11PixelShader> orig_ps;
    ComPtr<ID3D11VertexShader> orig_vs;
    if (vig < 0.999f) {
        c->PSGetShader(&orig_ps, nullptr, nullptr);
        if (orig_ps)
            orig_ps->GetPrivateData(post_effect_tag, &sz, &vig_tag);
    }
    if (bloom < 0.999f) {
        sz = sizeof(UINT);
        c->VSGetShader(&orig_vs, nullptr, nullptr);
        if (orig_vs)
            orig_vs->GetPrivateData(post_effect_tag, &sz, &bloom_tag);
    }
    if (!vig_tag && !bloom_tag) {
        original();
        return;
    }
    ComPtr<ID3D11Device> dev;
    c->GetDevice(&dev);
    auto &pe = post_effects();
    ComPtr<ID3D11PixelShader> rep_ps;
    ComPtr<ID3D11VertexShader> rep_vs;
    ComPtr<ID3D11Buffer> cb;
    {
        std::lock_guard lock(pe.mutex);
        if (!dev || !pe.ensure(dev.Get())) {
            original();
            return;
        }
        if (vig_tag == 1)
            rep_ps = pe.vignette_ps;
        if (bloom_tag == 1)
            rep_vs = pe.bloom1_vs;
        else if (bloom_tag == 2)
            rep_vs = pe.bloom2_vs;
        cb = pe.cbuf;
    }
    const float params[4]{vig, bloom, 0.0f, 0.0f};
    c->UpdateSubresource(cb.Get(), 0, nullptr, params, 0, 0);
    ID3D11Buffer *buf = cb.Get();
    ComPtr<ID3D11Buffer> prev_ps_cb, prev_vs_cb;
    if (rep_ps) {
        c->PSGetConstantBuffers(13, 1, &prev_ps_cb);
        c->PSSetConstantBuffers(13, 1, &buf);
        c->PSSetShader(rep_ps.Get(), nullptr, 0);
    }
    if (rep_vs) {
        c->VSGetConstantBuffers(13, 1, &prev_vs_cb);
        c->VSSetConstantBuffers(13, 1, &buf);
        c->VSSetShader(rep_vs.Get(), nullptr, 0);
    }
    original();
    if (rep_ps) {
        ID3D11Buffer *restore = prev_ps_cb.Get();
        c->PSSetShader(orig_ps.Get(), nullptr, 0);
        c->PSSetConstantBuffers(13, 1, &restore);
    }
    if (rep_vs) {
        ID3D11Buffer *restore = prev_vs_cb.Get();
        c->VSSetShader(orig_vs.Get(), nullptr, 0);
        c->VSSetConstantBuffers(13, 1, &restore);
    }
}
template <class F> void route(ID3D11DeviceContext *c, F &&original) {
    Call call;
    if (inside) {
        original();
        return;
    }
    // Native D3D11 entry points are shared with capture devices in this process.
    auto record = c == hooked.Get() ? ComPtr<Recording>{} : recording(c);
    if (!tracked(c, record)) {
        original();
        return;
    }
    Entry guard;
    auto wrapped = [&] { draw_with_post_effects(c, original); };
    if (!active() && !fg_ui.load(std::memory_order_relaxed)) { preview::draw(c, wrapped); return; }
    if (active() && video::watching() && video::bound(c)) {
        // The video is the picture, not UI, even though a UI shader may draw it.
        ui::Uncover(c, record ? &record->graph.masks : nullptr);
        if (record)
            record->graph.video = true;
        else
            video::drawn();
        preview::draw(c, wrapped);
    } else
        ui::DrawWithPreview(c, wrapped, record ? &record->graph.masks : nullptr);
    if (active()) scene::AfterDraw(c, wrapped, record ? &record->graph : nullptr);
}
void STDMETHODCALLTYPE on_draw(ID3D11DeviceContext *c, UINT a, UINT b) {
    route(c, [&] { originals(c).draw(c, a, b); });
}
void STDMETHODCALLTYPE on_indexed(ID3D11DeviceContext *c, UINT a, UINT b, INT d) {
    route(c, [&] { originals(c).indexed(c, a, b, d); });
}
void STDMETHODCALLTYPE on_instanced(ID3D11DeviceContext *c, UINT a, UINT b, UINT d, UINT e) {
    route(c, [&] { originals(c).instanced(c, a, b, d, e); });
}
void STDMETHODCALLTYPE on_indexed_instanced(ID3D11DeviceContext *c, UINT a, UINT b, UINT d, INT e, UINT f) {
    route(c, [&] { originals(c).indexed_instanced(c, a, b, d, e, f); });
}
void STDMETHODCALLTYPE on_auto(ID3D11DeviceContext *c) {
    route(c, [&] { originals(c).automatic(c); });
}
void STDMETHODCALLTYPE on_indirect(ID3D11DeviceContext *c, ID3D11Buffer *b, UINT n) {
    route(c, [&] { originals(c).indirect(c, b, n); });
}
void STDMETHODCALLTYPE on_indexed_indirect(ID3D11DeviceContext *c, ID3D11Buffer *b, UINT n) {
    route(c, [&] { originals(c).indexed_indirect(c, b, n); });
}
void STDMETHODCALLTYPE on_copy(ID3D11DeviceContext *c, ID3D11Resource *d, ID3D11Resource *s) {
    Call call;
    originals(c).copy(c, d, s);
    if(!inside && c == hooked.Get()){Entry guard;preview::copy(c,d,s,true);}
    if (inside || !active())
        return;
    auto record = c == hooked.Get() ? ComPtr<Recording>{} : recording(c);
    if (!tracked(c, record))
        return;
    Entry guard;
    scene::Copy(d, s, true, c, record ? &record->graph : nullptr);
}
void STDMETHODCALLTYPE on_region(ID3D11DeviceContext *c, ID3D11Resource *d, UINT sub, UINT x, UINT y, UINT z,
                                 ID3D11Resource *s, UINT from, const D3D11_BOX *b) {
    Call call;
    originals(c).region(c, d, sub, x, y, z, s, from, b);
    if(!inside && c == hooked.Get()){Entry guard;preview::copy(c,d,s,!sub && !from && !x && !y && !z && !b);}
    if (inside || !active())
        return;
    auto record = c == hooked.Get() ? ComPtr<Recording>{} : recording(c);
    if (!tracked(c, record))
        return;
    Entry guard;
    scene::Copy(d, s, !sub && !from && !z, c, record ? &record->graph : nullptr, b, x, y);
}
void STDMETHODCALLTYPE on_depth_clear(ID3D11DeviceContext*c,ID3D11DepthStencilView*v,UINT flags,FLOAT depth,UINT8 stencil){
    Call call;originals(c).clear_depth(c,v,flags,depth,stencil);
    if(!inside && c == hooked.Get()){Entry guard;preview::clear_depth(c,v,flags);}
}
void STDMETHODCALLTYPE on_begin_query(ID3D11DeviceContext*c,ID3D11Asynchronous*a){
    Call call;if(preview::queries_active() && (c == hooked.Get() || recording(c)))preview::query(a,true);originals(c).begin_query(c,a);
}
void STDMETHODCALLTYPE on_end_query(ID3D11DeviceContext*c,ID3D11Asynchronous*a){
    Call call;originals(c).end_query(c,a);if(preview::queries_active() && (c == hooked.Get() || recording(c)))preview::query(a,false);
}
void STDMETHODCALLTYPE on_clear(ID3D11DeviceContext *c, ID3D11RenderTargetView *v, const FLOAT *color) {
    Call call;
    originals(c).clear(c, v, color);
    if (inside || !active() || !v)
        return;
    auto record = c == hooked.Get() ? ComPtr<Recording>{} : recording(c);
    if (!tracked(c, record))
        return;
    ComPtr<ID3D11Resource> target;
    v->GetResource(&target);
    auto &s = scene::State();
    std::lock_guard lock(s.mutex);
    if (auto *watch = record ? nullptr : scene::Watched(s, target.Get()))
        *watch = {target.Get(), "clear"};
    scene::Invalidate(s, record ? &record->graph : nullptr, target.Get());
}
HRESULT STDMETHODCALLTYPE on_finish(ID3D11DeviceContext *c, BOOL restore, ID3D11CommandList **out) {
    Call call;
    const auto hr = originals(c).finish(c, restore, out);
    if (FAILED(hr))
        return hr;
    auto source = recording(c);
    if (!out || !*out || (!active() && !fg_ui)) {
        if (source)
            source->graph = {};
        return hr;
    }
    if (!source)
        return hr;
    auto data = new Recording;
    data->graph = std::move(source->graph);
    source->graph = {};
    (*out)->SetPrivateDataInterface(record_id, data);
    data->Release();
    auto &s = scene::State();
    std::lock_guard lock(s.mutex);
    ++s.recorded_lists;
    return hr;
}
void STDMETHODCALLTYPE on_execute(ID3D11DeviceContext *c, ID3D11CommandList *commands, BOOL restore) {
    Call call;
    auto data = (active() || fg_ui) && !inside ? recording(commands) : ComPtr<Recording>{};
    if (!data || c != hooked.Get()) {
        originals(c).execute(c, commands, restore);
        return;
    }
    Entry guard;
    ui::BeforeExecute(c, data->graph.masks);
    originals(c).execute(c, commands, restore);
    // Publish only after the real command list was queued. Recorded but never
    // executed work must never masquerade as the current scene HDR input.
    if (active()) scene::Publish(data->graph);
    if (data->graph.video) video::drawn();
}
constexpr char hdr_source[] = XIVRENDER_HDR_COMPOSITION_HLSL XIVRENDER_HDR_OUTPUT_HLSL R"(
cbuffer Settings:register(b0){ uint Width;uint Height;uint Mode;uint HasScene;uint2 Origin;uint HasMask;uint HasEffects;float Paper;float Peak;float Contrast;float Saturation;float Vibrance;float Black;uint Pq;uint Grade;float UiPaper;float VideoPeak;uint Video;uint Padding; };
Texture2D<float4> Source:register(t0);Texture2D<float4> Scene:register(t1);Texture2D<float4> Reference:register(t2);Texture2D<float4> Mask:register(t3);Texture2D<float4> Effects:register(t4);Texture2D<float4> BeforeOverlay:register(t5);
RWTexture2D<float4> Target:register(u0);
float3 Decode(float3 v){return sign(v)*pow(abs(v),2.2);}
float3 encode(float3 v){return pow(max(v,0),1/2.2);}
float3 compress(float3 v){v=max(v,0);float p=max(v.r,max(v.g,v.b));if(p>.75){float e=p-.75;v*=(.75+.25*e/(.25+e))/p;}return saturate(encode(v));}
[numthreads(8,8,1)]void Compute(uint3 id:SV_DispatchThreadID){
 if(any(id.xy>=uint2(Width,Height)))return;
 float4 s=Source.Load(int3(Origin+id.xy,0));
 if(Mode==0){float3 base=Decode(saturate(s.rgb));if(HasScene){int3 texel=int3(Origin+id.xy,0);float3 ref=Decode(saturate(Reference.Load(texel).rgb)),encoded=Scene.Load(texel).rgb;float3 hdr=sign(encoded)*pow(abs(encoded),2.2);float yRef=dot(ref,float3(.2126,.7152,.0722));float yBase=dot(base,float3(.2126,.7152,.0722));float fallback=yRef>1e-4?clamp(yBase/yRef,0,8):1;float3 relative=ref>1e-4?clamp(base/max(ref,1e-4),0,8):fallback;base=ref>1e-4?relative*hdr:(hdr+(base-ref));}Target[id.xy]=float4(all(isfinite(base))?clamp(base,-60000,60000):0,1);}
 else if(Mode==2)Target[id.xy]=float4(hdr_to2020(s.rgb),s.a);
 else if(Mode==3)Target[id.xy]=float4(hdr_to709(s.rgb),s.a);
 else Target[id.xy]=float4(compress(s.rgb),1);
}
void Vertex(uint id:SV_VertexID,out float4 p:SV_Position){p=float4(id==2?3:-1,id==1?3:-1,0,1);}
float4 Pixel(float4 position:SV_Position):SV_Target{
 uint2 p=uint2(position.xy);float3 s=Source.Load(int3(p,0)).rgb;
 float3 rgb=Decode(saturate(s))*Paper;
 if(HasScene){float3 h=Scene.Load(int3(p,0)).rgb,r=Decode(saturate(Reference.Load(int3(p,0)).rgb));if(HasScene==2)h=Decode(h);float trans=HasMask?saturate(Mask.Load(int3(p,0)).r):1;uint useEffects=HasEffects&1u;uint uiGuard=(HasEffects>>1)&3u;float3 before=(useEffects || uiGuard==2)?Decode(saturate(Effects.Load(int3(p,0)).rgb)):0;
 rgb=hdr_compose(rgb/Paper,h,r,trans,before,useEffects,Paper,Peak,Grade,uiGuard,UiPaper);}
 if(Video){float world=HasMask?saturate(Mask.Load(int3(p,0)).r):1;rgb*=lerp(UiPaper>0?UiPaper/Paper:1,1,world);
 if(VideoPeak>Paper){float3 v=Decode(saturate(s));
 if(Video&2){float3 d=abs(s-BeforeOverlay.Load(int3(p,0)).rgb);world*=1-smoothstep(1.5/255,.05,max(d.r,max(d.g,d.b)));}
 // PumboAutoHDR shader, "By max channel" with its default power 2.5 (Filippo Tarpini, MIT, see
 // THIRD_PARTY_NOTICES.md): a smooth rise by the brightest channel. All channels get the same boost, so colors stay as they are in the video.
 float lift=pow(max(v.r,max(v.g,v.b)),1.5);
 rgb*=1+(VideoPeak/Paper-1)*lift*world;}}
 return float4(hdr_output(rgb,Paper,Peak,Contrast,Saturation,Vibrance,Black,Pq),1);
})";
struct Constants {
    unsigned w, h, mode, has_scene, origin[2], has_mask, has_effects;
    float paper, peak, contrast, saturation, vibrance, black;
    unsigned pq, grade;
    float ui_paper, video_peak; // video_peak: 0 = no boost
    unsigned video; // bit 0: a video is on screen, bit 1: its picture before ReShade's overlay is known
    unsigned padding;
};
static_assert(sizeof(Constants) == 80);
struct Image {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
};
struct Core {
    std::recursive_mutex mutex;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext1> context;
    ComPtr<ID3DDeviceContextState> state;
    ComPtr<ID3D11ComputeShader> compute;
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> pixel;
    ComPtr<ID3D11Buffer> constants;
    Image input, sr_output, scene, reference, effects, before_overlay;
    bool before_overlay_valid = false;
    bool ready = false, scene_valid = false, effects_valid = false, effects_before_ui = false, history_claimed = false;
    bool input_matched = false, scene_matched = false;
    unsigned scene_w = 0, scene_h = 0;
};
Core &core() {
    static auto *s = new Core;
    return *s;
}
bool ok(HRESULT hr, const char *what) {
    if (SUCCEEDED(hr))
        return true;
    report(what);
    return false;
}
bool allocate(Core &s, Image &i, unsigned w, unsigned h, DXGI_FORMAT format, bool writable) {
    D3D11_TEXTURE2D_DESC old{};
    if (i.texture)
        i.texture->GetDesc(&old);
    if (old.Width == w && old.Height == h && old.Format == format && i.srv && (!writable || i.uav))
        return true;
    Image next;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.ArraySize = d.MipLevels = d.SampleDesc.Count = 1;
    d.Format = format;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (writable ? D3D11_BIND_UNORDERED_ACCESS : 0);
    if (!ok(s.device->CreateTexture2D(&d, nullptr, &next.texture), "HDR texture allocation failed") ||
        !ok(s.device->CreateShaderResourceView(next.texture.Get(), nullptr, &next.srv),
            "HDR texture SRV failed") ||
        (writable && !ok(s.device->CreateUnorderedAccessView(next.texture.Get(), nullptr, &next.uav),
                         "HDR texture UAV failed")))
        return false;
    i = std::move(next);
    return true;
}
bool initialize(ID3D11DeviceContext *c) {
    auto &s = core();
    ComPtr<ID3D11Device> d;
    c->GetDevice(&d);
    d = d3d11_identity::native_device(d.Get());
    auto native_context = d3d11_identity::native_context(c);
    if (!d || !native_context) {
        report("HDR requires a verified native immediate D3D11 context");
        return false;
    }
    if (s.device == d && s.ready)
        return true;
    if (s.device) {
        report(s.device == d ? "HDR device initialization is incomplete"
                             : "HDR received a different native D3D11 device");
        return false;
    }
    s.device = d;
    ComPtr<ID3D11Device1> d1;
    if (FAILED(d.As(&d1)) || FAILED(native_context.As(&s.context)))
        return false;
    D3D_FEATURE_LEVEL level = d->GetFeatureLevel(), selected;
    if (FAILED(d1->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device),
                                            &selected, &s.state)))
        return false;
    for (auto entry : {"Compute", "Vertex", "Pixel"}) {
        ComPtr<ID3DBlob> code, errors;
        const char *target = entry[0] == 'C' ? "cs_5_0" : entry[0] == 'V' ? "vs_5_0" : "ps_5_0";
        if (FAILED(D3DCompile(hdr_source, sizeof(hdr_source), "XIVRender HDR", nullptr, nullptr, entry,
                              target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors))) {
            if (errors)
                report(static_cast<const char *>(errors->GetBufferPointer()));
            return false;
        }
        HRESULT hr =
            entry[0] == 'C'
                ? d->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &s.compute)
            : entry[0] == 'V'
                ? d->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &s.vertex)
                : d->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &s.pixel);
        if (FAILED(hr))
            return false;
    }
    D3D11_BUFFER_DESC b{};
    b.ByteWidth = sizeof(Constants);
    b.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    s.ready = SUCCEEDED(d->CreateBuffer(&b, nullptr, &s.constants));
    return s.ready;
}
struct Guard {
    Core &s;
    ComPtr<ID3DDeviceContextState> prior;
    Entry entry;
    Guard(Core &v) : s(v) {
        s.context->SwapDeviceContextState(s.state.Get(), &prior);
    }
    ~Guard() {
        s.context->ClearState();
        s.context->SwapDeviceContextState(prior.Get(), nullptr);
    }
};
ComPtr<ID3D11ShaderResourceView> view(Core &s, ID3D11Texture2D *t) {
    ComPtr<ID3D11ShaderResourceView> v;
    D3D11_TEXTURE2D_DESC d{};
    t->GetDesc(&d);
    D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = scene::Typed(d.Format);
    desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    desc.Texture2D.MipLevels = 1;
    s.device->CreateShaderResourceView(t, &desc, &v);
    return v;
}
Constants constants(unsigned w, unsigned h) {
    const auto cfg = options();
    Constants c{};
    c.w = w;
    c.h = h;
    c.grade = cfg.renodx_grade;
    c.paper = cfg.paper_white_nits;
    c.ui_paper = cfg.ui_white_nits;
    c.peak = cfg.peak_nits;
    c.contrast = cfg.contrast;
    c.saturation = cfg.saturation;
    c.vibrance = cfg.vibrance;
    c.black = cfg.black_nits;
    return c;
}
void dispatch(Core &s, const Constants &b, ID3D11ShaderResourceView *a, ID3D11ShaderResourceView *c,
              ID3D11ShaderResourceView *d, ID3D11UnorderedAccessView *out) {
    s.context->UpdateSubresource(s.constants.Get(), 0, nullptr, &b, 0, 0);
    ID3D11Buffer *buf = s.constants.Get();
    ID3D11ShaderResourceView *inputs[]{a, c, d};
    s.context->CSSetShader(s.compute.Get(), nullptr, 0);
    s.context->CSSetConstantBuffers(0, 1, &buf);
    s.context->CSSetShaderResources(0, 3, inputs);
    s.context->CSSetUnorderedAccessViews(0, 1, &out, nullptr);
    s.context->Dispatch((b.w + 7) / 8, (b.h + 7) / 8, 1);
    ID3D11UnorderedAccessView *none = nullptr;
    ID3D11ShaderResourceView *empty[3]{};
    s.context->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
    s.context->CSSetShaderResources(0, 3, empty);
}
} // namespace
void configure(const Settings &s, bool startup) {
    std::lock_guard lock(options_mutex);
    requested = s.hdr;
    requested_provider = s.fg.enabled ? s.fg.backend : FrameGeneration::Off;
    requested_fsr_mfg = s.fg.fsr_mfg;
    vignette_strength_live.store(std::clamp(s.hdr.vignette_strength, 0.0f, 1.0f), std::memory_order_relaxed);
    bloom_radius_live.store(std::clamp(s.hdr.bloom_radius, 0.0f, 1.0f), std::memory_order_relaxed);
    if (startup) {
        display = {};
        enabled = s.hdr.enabled;
        presented_scene = false;
        message = enabled ? "HDR enabled; waiting for scene and HDR presentation" : "HDR is disabled";
    }
}
void track_fg_ui(bool enable) { fg_ui = enable; }
bool ui_drawn_this_frame(unsigned width, unsigned height) { return ui::HasDrawsThisFrame(width, height); }
bool active() {
    return enabled.load();
}
void commit_output(bool hdr) {
    if (hdr)
        clear_failure();
    if (enabled.exchange(hdr) != hdr) {
        finish_frame();
        report(hdr ? "Scene HDR enabled live" : "SDR output enabled live");
    }
}
void disable(const char *reason) {
    enabled = false;
    if (reason && *reason)
        set_failure(reason);
    report(reason);
}
void defer(const char *reason) {
    enabled = false;
    clear_failure();
    if (reason && *reason)
        report(reason);
}
void set_external_passthrough(bool active) {
    external_passthrough_active.store(active, std::memory_order_release);
}
bool external_passthrough() {
    return external_passthrough_active.load(std::memory_order_acquire);
}
FailureDiagnosis failure_info() {
    std::lock_guard lock(options_mutex);
    return current_failure;
}
void set_failure(const std::string &reason, std::uint32_t code) {
    std::lock_guard lock(options_mutex);
    current_failure = diagnose_failure(reason, code);
}
void clear_failure() {
    std::lock_guard lock(options_mutex);
    current_failure = {};
}
void retry() {
    clear_failure();
    retry_requested.store(true, std::memory_order_release);
}
bool consume_retry_request() {
    return retry_requested.exchange(false, std::memory_order_acq_rel);
}
bool warmup(ID3D11DeviceContext *c, unsigned w, unsigned h) {
    auto &s = core();
    std::lock_guard lock(s.mutex);
    return initialize(c) && allocate(s, s.sr_output, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true) &&
           allocate(s, s.scene, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true) &&
           allocate(s, s.reference, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
}
HdrSettings options() {
    std::lock_guard lock(options_mutex);
    return resolve_display(requested, requested_provider, requested_fsr_mfg);
}
HdrSettings display_settings(const Settings &s) {
    std::lock_guard lock(options_mutex);
    return resolve_display(s.hdr, s.fg.enabled ? s.fg.backend : FrameGeneration::Off, s.fg.fsr_mfg);
}
void set_display(DisplayInfo info) {
    std::lock_guard lock(options_mutex);
    display = info;
}
bool display_known() {
    std::lock_guard lock(options_mutex);
    return display.known;
}
std::string display_status() {
    std::lock_guard lock(options_mutex);
    if (!display.known) return "Waiting for the game display's HDR information.";
    if (!display.hdr) return "Windows reports SDR on the game display.";
    const auto target = resolve_display(requested, requested_provider, requested_fsr_mfg);
    std::ostringstream line;
    line << "Display link: " << display.bits << " bpc. Selected: "
         << (target.output == HdrOutput::ScRgb16Float ? "16-bit scRGB" : "10-bit PQ")
         << ", " << std::lround(target.peak_nits) << " nits"
         << (valid_peak() ? "." : " (manual peak; display peak unavailable).");
    return line.str();
}
void report(const char *text) {
    std::lock_guard lock(options_mutex);
    message = text;
}
std::string status() {
    std::string current;
    {
        std::lock_guard lock(options_mutex);
        current = message;
    }
    if (active()) {
        current += "; " + scene::Summary();
        if (!presented_scene)
            current += "; waiting for native scene highlights (SDR content uses paper white)";
    }
    return current;
}
void tag(ID3D11PixelShader *ps, const void *data, size_t size) {
    if (!ps || !data)
        return;
    unsigned crc = ~0u;
    auto *b = static_cast<const unsigned char *>(data);
    while (size--) {
        crc ^= *b++;
        for (int i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    const unsigned hash = ~crc;
    scene::Tag(ps, hash);
    preview::tag(ps, hash);
    if (hash == 0xcdc56365u) {
        UINT value = 1;
        ps->SetPrivateData(post_effect_tag, sizeof(value), &value);
    }
}
void tag_vertex(ID3D11VertexShader *vs, const void *data, size_t size) {
    if (!vs || !data)
        return;
    unsigned crc = ~0u;
    auto *b = static_cast<const unsigned char *>(data);
    while (size--) {
        crc ^= *b++;
        for (int i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    const unsigned hash = ~crc;
    UINT value = hash == 0xfe5b6b3eu ? 1u : hash == 0x9b242d09u ? 2u : 0u;
    if (value)
        vs->SetPrivateData(post_effect_tag, sizeof(value), &value);
}
bool attach(ID3D11DeviceContext *c, std::string &error) {
    auto native = d3d11_identity::unwrap_context(c);
    if (!native) {
        error = "HDR context identity unavailable";
        return false;
    }
    c = native.Get();
    ComPtr<ID3D11Device> device;
    c->GetDevice(&device);
    device = d3d11_identity::native_device(device.Get());
    std::lock_guard lock(hook_mutex);
    if (!device || (hook_device && hook_device != device)) {
        error = "HDR context belongs to another native device";
        return false;
    }
    hook_device = device;
    const auto k = kind(c);
    if (!k) {
        if (hooked && hooked.Get() != c) {
            error = "HDR already owns another immediate context";
            return false;
        }
        if (!hooked)
            hooked = c;
    } else if (!recording(c)) {
        auto *data = new Recording;
        const auto hr = c->SetPrivateDataInterface(record_id, data);
        data->Release();
        if (FAILED(hr)) {
            error = "HDR deferred metadata attachment failed";
            return false;
        }
    }
    if (kinds_ready[k])
        return true;
    auto &f = functions[k];
    auto **v = *reinterpret_cast<void ***>(c);
    std::vector<void *> added;
    const auto add = [&](unsigned index, void *hook, void **saved) {
        void *target = v[index];
        if (auto found = trampolines.find(target); found != trampolines.end()) {
            *saved = found->second;
            return true;
        }
        if (MH_CreateHook(target, hook, saved) != MH_OK)
            return false;
        trampolines[target] = *saved;
        added.push_back(target);
        return true;
    };
    const bool created =
        add(13, reinterpret_cast<void *>(on_draw), reinterpret_cast<void **>(&f.draw)) &&
        add(12, reinterpret_cast<void *>(on_indexed), reinterpret_cast<void **>(&f.indexed)) &&
        add(21, reinterpret_cast<void *>(on_instanced), reinterpret_cast<void **>(&f.instanced)) &&
        add(20, reinterpret_cast<void *>(on_indexed_instanced),
            reinterpret_cast<void **>(&f.indexed_instanced)) &&
        add(38, reinterpret_cast<void *>(on_auto), reinterpret_cast<void **>(&f.automatic)) &&
        add(39, reinterpret_cast<void *>(on_indexed_indirect),
            reinterpret_cast<void **>(&f.indexed_indirect)) &&
        add(40, reinterpret_cast<void *>(on_indirect), reinterpret_cast<void **>(&f.indirect)) &&
        add(47, reinterpret_cast<void *>(on_copy), reinterpret_cast<void **>(&f.copy)) &&
        add(46, reinterpret_cast<void *>(on_region), reinterpret_cast<void **>(&f.region)) &&
        add(50, reinterpret_cast<void *>(on_clear), reinterpret_cast<void **>(&f.clear)) &&
        add(53, reinterpret_cast<void *>(on_depth_clear), reinterpret_cast<void **>(&f.clear_depth)) &&
        add(27, reinterpret_cast<void *>(on_begin_query), reinterpret_cast<void **>(&f.begin_query)) &&
        add(28, reinterpret_cast<void *>(on_end_query), reinterpret_cast<void **>(&f.end_query)) &&
        add(114, reinterpret_cast<void *>(on_finish), reinterpret_cast<void **>(&f.finish)) &&
        add(58, reinterpret_cast<void *>(on_execute), reinterpret_cast<void **>(&f.execute));
    if (!created) {
        for (auto *target : added) {
            MH_RemoveHook(target);
            trampolines.erase(target);
        }
        error = "HDR native context hook unavailable";
        return false;
    }
    kinds_ready[k] = true;
    for (auto *target : added)
        if (MH_EnableHook(target) != MH_OK) {
            for (auto *undo : added) {
                MH_DisableHook(undo);
                MH_RemoveHook(undo);
                trampolines.erase(undo);
            }
            kinds_ready[k] = false;
            error = "HDR context hook activation failed";
            return false;
        }
    native_hook_targets.insert(native_hook_targets.end(), added.begin(), added.end());
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&attach), &pinned);
    return true;
}
bool prepare_dlss(ID3D11DeviceContext *c, ID3D11Texture2D *n, unsigned w, unsigned h, unsigned x, unsigned y,
                  unsigned ow, unsigned oh, DlssInput &out) {
    if (!active() || !n || !w || !h || !ow || !oh)
        return false;
    D3D11_TEXTURE2D_DESC native{};
    n->GetDesc(&native);
    if (native.SampleDesc.Count != 1 || x > native.Width || y > native.Height || w > native.Width - x ||
        h > native.Height - y) {
        report("HDR DLSS input subrect exceeds its native texture");
        return false;
    }
    auto &s = core();
    std::lock_guard lock(s.mutex);
    if (!initialize(c))
        return false;
    // Each native feature retains its own immutable DLSS output. Switching a
    // quality/model handle cannot recycle an older handle's history buffer.
    if (out.output) {
        if (s.sr_output.texture != out.output) {
            s.sr_output = {};
            s.sr_output.texture = out.output;
            if (!ok(s.device->CreateShaderResourceView(out.output.Get(), nullptr, &s.sr_output.srv),
                    "HDR history view creation failed") ||
                !ok(s.device->CreateUnorderedAccessView(out.output.Get(), nullptr, &s.sr_output.uav),
                    "HDR history write view creation failed"))
                return false;
        }
    } else if (s.sr_output.texture && s.sr_output.texture.Get() != out.output.Get()) {
        // The startup warmup buffer can be claimed by the first feature only.
        if (s.history_claimed)
            s.sr_output = {};
        s.history_claimed = true;
    }
    if (!initialize(c) || !allocate(s, s.input, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true) ||
        !allocate(s, s.sr_output, ow, oh, DXGI_FORMAT_R16G16B16A16_FLOAT, true) ||
        !allocate(s, s.scene, ow, oh, DXGI_FORMAT_R16G16B16A16_FLOAT, true))
        return false;
    auto src = view(s, n);
    if (!src)
        return false;
    auto captured = scene::Find(n, x, y, w, h);
    auto b = constants(w, h);
    b.origin[0] = x;
    b.origin[1] = y;
    auto ref = captured ? view(s, captured->reference.Get()) : nullptr;
    if (!ref || !captured->srv)
        captured.reset();
    b.has_scene = captured ? 1u : 0u;
    Guard guard(s);
    dispatch(s, b, src.Get(), captured ? captured->srv.Get() : nullptr, ref.Get(), s.input.uav.Get());
    s.input_matched = b.has_scene != 0;
    s.history_claimed = true;
    out = {s.input.texture, s.sr_output.texture, s.scene.texture, w, h};
    report(captured ? "RenoDX scene HDR feeding native DLSS"
                    : "HDR DLSS active; waiting for recognized RenoDX scene input");
    return true;
}
bool encode_dlss(ID3D11DeviceContext *c) {
    auto &s = core();
    std::lock_guard lock(s.mutex);
    if (!initialize(c) || !s.input.srv || !s.scene.uav)
        return false;
    D3D11_TEXTURE2D_DESC input{}, working{};
    s.input.texture->GetDesc(&input);
    s.scene.texture->GetDesc(&working);
    if (input.Width > working.Width || input.Height > working.Height) {
        report("HDR DLSS input exceeds its working buffer");
        return false;
    }
    Guard guard(s);
    auto b = constants(input.Width, input.Height);
    b.mode = 2;
    // Native DLSS clips negative channels even with IsHDR. BT.2020 represents
    // valid wide-gamut colour without negative channels. PreSR has already
    // consumed the Rec.709 source; working is not used until begin_nr below.
    dispatch(s, b, s.input.srv.Get(), nullptr, nullptr, s.scene.uav.Get());
    D3D11_BOX box{0, 0, 0, input.Width, input.Height, 1};
    s.context->CopySubresourceRegion(s.input.texture.Get(), 0, 0, 0, 0, s.scene.texture.Get(), 0, &box);
    return true;
}
bool begin_nr(ID3D11DeviceContext *c) {
    auto &s = core();
    std::lock_guard lock(s.mutex);
    if (!s.scene.uav || !s.sr_output.srv || !initialize(c))
        return false;
    Guard guard(s);
    D3D11_TEXTURE2D_DESC output{};
    s.sr_output.texture->GetDesc(&output);
    auto b = constants(output.Width, output.Height);
    b.mode = 3;
    // NR, guides and composition retain the extended Rec.709 contract. Never
    // decode in-place: NGX owns the colour space of its retained SR history.
    dispatch(s, b, s.sr_output.srv.Get(), nullptr, nullptr, s.scene.uav.Get());
    return true;
}
bool finish_dlss(ID3D11DeviceContext *c, ID3D11Texture2D *n, unsigned w, unsigned h, unsigned x, unsigned y) {
    if (!active() || !n)
        return false;
    auto &s = core();
    std::lock_guard lock(s.mutex);
    if (!initialize(c) || !s.scene.texture ||
        !allocate(s, s.reference, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true))
        return false;
    D3D11_TEXTURE2D_DESC target{};
    n->GetDesc(&target);
    if (target.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || x > target.Width || y > target.Height ||
        w > target.Width - x || h > target.Height - y)
        return false;
    Guard guard(s);
    auto b = constants(w, h);
    b.mode = 1;
    dispatch(s, b, s.scene.srv.Get(), nullptr, nullptr, s.reference.uav.Get());
    D3D11_BOX full{0, 0, 0, w, h, 1};
    s.context->CopySubresourceRegion(n, 0, x, y, 0, s.reference.texture.Get(), 0, &full);
    s.scene_valid = true;
    s.scene_matched = s.input_matched;
    s.scene_w = w;
    s.scene_h = h;
    return true;
}

void register_backbuffer(ID3D11Texture2D *t) {
    ui::RegisterBackbuffer(t);
}
void begin_effects(ID3D11Texture2D *t, bool before_ui) {
    if (active() || fg_ui) ui::SetPaused(true);
    if (!active()) return;
    auto &s = core();
    std::lock_guard lock(s.mutex);
    s.effects_valid = false;
    s.effects_before_ui = before_ui;
    if (!t || !s.context)
        return;
    D3D11_TEXTURE2D_DESC d{};
    t->GetDesc(&d);
    if (d.SampleDesc.Count != 1 ||
        !allocate(s, s.effects, d.Width, d.Height, scene::Typed(d.Format), false))
        return;
    Entry guard;
    s.context->CopySubresourceRegion(s.effects.texture.Get(), 0, 0, 0, 0, t, 0, nullptr);
    s.effects_valid = true;
}
void end_effects() {
    ui::SetPaused(false);
}
void before_overlay(ID3D11Texture2D *t) {
    if (!t || !active() || !video::in_frame())
        return;
    auto &s = core();
    std::lock_guard lock(s.mutex);
    s.before_overlay_valid = false;
    if (!s.context)
        return;
    D3D11_TEXTURE2D_DESC d{};
    t->GetDesc(&d);
    if (d.SampleDesc.Count != 1 ||
        !allocate(s, s.before_overlay, d.Width, d.Height, scene::Typed(d.Format), false))
        return;
    Entry guard;
    s.context->CopySubresourceRegion(s.before_overlay.texture.Get(), 0, 0, 0, 0, t, 0, nullptr);
    s.before_overlay_valid = true;
}
bool present(ID3D11DeviceContext *c, ID3D11Texture2D *source, ID3D11RenderTargetView *target, unsigned w,
             unsigned h, bool pq, ID3D11Texture2D *effects_before, bool hudless) {
    if (!source || !target)
        return false;
    auto &s = core();
    std::lock_guard lock(s.mutex);
    if (!initialize(c))
        return false;
    auto src = view(s, source);
    if (!src)
        return false;
    auto mask = hudless ? ComPtr<ID3D11ShaderResourceView>{} : ui::Mask(s.device.Get(), w, h);
    auto effects = effects_before ? view(s, effects_before) : s.effects.srv;
    auto b = constants(w, h);
    b.pq = pq ? 1u : 0u;
    b.has_scene = s.scene_valid && s.scene_w == w && s.scene_h == h;
    ID3D11ShaderResourceView *scene_srv = b.has_scene ? s.scene.srv.Get() : nullptr;
    ID3D11ShaderResourceView *ref_srv = b.has_scene ? s.reference.srv.Get() : nullptr;
    ComPtr<ID3D11ShaderResourceView> fallback_ref;
    std::shared_ptr<scene::Slot> fallback_slot;
    if (!b.has_scene && !video::in_frame()) {
        fallback_slot = scene::Find(source, 0, 0, w, h);
        if (!fallback_slot)
            fallback_slot = scene::Latest(w, h);
        if (fallback_slot && fallback_slot->srv && fallback_slot->reference) {
            fallback_ref = view(s, fallback_slot->reference.Get());
            if (fallback_ref) {
                scene_srv = fallback_slot->srv.Get();
                ref_srv = fallback_ref.Get();
                b.has_scene = 2u; // fallback_slot->srv holds gamma-2.2 encoded extended HDR
            }
        }
    }
    if (video::in_frame()) {
        const auto cfg = options();
        b.has_scene = 0; // a world hidden behind the video must not add its highlights
        scene_srv = nullptr;
        ref_srv = nullptr;
        b.video_peak = cfg.video_boost ? std::min(cfg.video_peak_nits, cfg.peak_nits) : 0;
        b.video = 1;
        if (!hudless && s.before_overlay_valid) {
            D3D11_TEXTURE2D_DESC d{};
            s.before_overlay.texture->GetDesc(&d);
            if (d.Width == w && d.Height == h)
                b.video |= 2;
        }
    }
    if (!hudless) presented_scene = b.has_scene && (fallback_slot ? true : s.scene_matched);
    b.has_mask = mask ? 1u : 0u;
    bool effects_size_ok = s.effects_valid && s.effects.texture != nullptr;
    if (effects_size_ok && !effects_before) {
        D3D11_TEXTURE2D_DESC ed{};
        s.effects.texture->GetDesc(&ed);
        effects_size_ok = (ed.Width == w && ed.Height == h);
    }
    const bool have_before = effects_before ? bool(effects) : effects_size_ok;
    const bool use_effects = have_before && options().preserve_reshade_highlights;
    unsigned ui_guard = 0;
    if (!hudless && b.has_scene) {
        if (have_before && !effects_before && !s.effects_before_ui)
            ui_guard = 2;
        else if (!have_before)
            ui_guard = 1;
    }
    b.has_effects = (use_effects ? 1u : 0u) | (ui_guard << 1);
    Guard guard(s);
    s.context->UpdateSubresource(s.constants.Get(), 0, nullptr, &b, 0, 0);
    ID3D11Buffer *buf = s.constants.Get();
    ID3D11ShaderResourceView *inputs[]{src.Get(), scene_srv,
                                       ref_srv, mask.Get(),
                                       (use_effects || ui_guard == 2) ? effects.Get() : nullptr,
                                       (b.video & 2) ? s.before_overlay.srv.Get() : nullptr};
    s.context->PSSetShaderResources(0, 6, inputs);
    s.context->PSSetConstantBuffers(0, 1, &buf);
    s.context->VSSetShader(s.vertex.Get(), nullptr, 0);
    s.context->PSSetShader(s.pixel.Get(), nullptr, 0);
    s.context->OMSetRenderTargets(1, &target, nullptr);
    D3D11_VIEWPORT viewport{0, 0, float(w), float(h), 0, 1};
    s.context->RSSetViewports(1, &viewport);
    s.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    s.context->Draw(3, 0);
    return true;
}
void finish_frame() {
    scene::EndFrame();
    ui::EndFrame(gpu_telemetry::vram_high_pressure());
    video::finish_frame();
    auto &s = core();
    std::lock_guard lock(s.mutex);
    s.scene_valid = false;
    s.effects_valid = false;
    s.effects_before_ui = false;
    s.before_overlay_valid = false;
    if (s.before_overlay.texture && !video::watching())
        s.before_overlay = {};
    if (!active()) {
        s.scene = {};
        s.reference = {};
        s.effects = {};
    }
}
void shutdown() {
    fg_ui = false;
    enabled = false;
    external_passthrough_active = false;
    video::remove();
    std::lock_guard hooks_lock(hook_mutex);
    for (auto *t : native_hook_targets)
        MH_DisableHook(t);
    const auto deadline = GetTickCount64() + 500;
    while (calls && GetTickCount64() < deadline)
        Sleep(1);
    if (calls)
        return;
    for (auto *t : native_hook_targets)
        MH_RemoveHook(t);
    native_hook_targets.clear();
    trampolines.clear();
    kinds_ready[0] = kinds_ready[1] = false;
    hooked.Reset();
    hook_device.Reset();
    scene::Reset();
    ui::Reset();
    post_effects().reset();
    auto &s = core();
    std::lock_guard lock(s.mutex);
    s.input = {};
    s.sr_output = {};
    s.scene = {};
    s.reference = {};
    s.effects = {};
    s.before_overlay = {};
    s.before_overlay_valid = false;
    s.compute.Reset();
    s.vertex.Reset();
    s.pixel.Reset();
    s.constants.Reset();
    s.state.Reset();
    s.context.Reset();
    s.device.Reset();
    s.ready = s.scene_valid = s.effects_valid = s.history_claimed = false;
}
} // namespace xivrender::hdr
