// Native FFXIV NGX interception. No proxy DLL and no OptiScaler runtime.
#include "xivrender/native_dlss.hpp"
#include "xivrender/preview_ngx.hpp"
#include "xivrender/preview.hpp"
#include "xivrender/app.hpp"
#include "xivrender/ffxiv_hooks.hpp"
#include "xivrender/policies.hpp"
#include "xivrender/depth.hpp"
#include "xivrender/mip_bias.hpp"
#include "xivrender/trace.hpp"
#include "xivrender/ngx_parameters.hpp"
#include "xivrender/native_nr_api.hpp"
#include "xivrender/native_nr.hpp"
#include "xivrender/hdr.hpp"
#include "xivrender/frame_generation.hpp"
#include "xivrender/fg_diagnostics.hpp"
#include "xivrender/ngx_lifecycle.hpp"
#include "xivrender/dlss_sizes.hpp"
#include "xivrender/d3d11_work.hpp"
#include "xivrender/process_modules.hpp"
#include "xivrender/dlss_identity.hpp"
#include "xivrender/utf8_path.hpp"
#include <MinHook.h>
#include <nvsdk_ngx.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <cmath>
#include <cstring>
#include <vector>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iomanip>
namespace xivrender::native_dlss {
namespace {
using Microsoft::WRL::ComPtr;
using Create = NVSDK_NGX_Result(NVSDK_CONV *)(ID3D11DeviceContext *, NVSDK_NGX_Feature, NVSDK_NGX_Parameter *,
                                              NVSDK_NGX_Handle **);
using Evaluate = NVSDK_NGX_Result(NVSDK_CONV *)(ID3D11DeviceContext *, const NVSDK_NGX_Handle *,
                                                const NVSDK_NGX_Parameter *, PFN_NVSDK_NGX_ProgressCallback);
using Release = NVSDK_NGX_Result(NVSDK_CONV *)(NVSDK_NGX_Handle *);
using Optimal = NVSDK_NGX_Result(NVSDK_CONV *)(NVSDK_NGX_Parameter *);
Create original_create = nullptr;
Evaluate original_evaluate = nullptr;
Release original_release = nullptr;
Optimal original_optimal = nullptr;
decltype(&XIVSR_InvokeCallback) invoke_callback = nullptr;
HMODULE caller_bridge = nullptr;
std::recursive_mutex mutex;
std::atomic<bool> installed{false}, stopping{false};
// Preview calls bypass the main-view interception but share its NGX lock.
// A busy native call causes a clean preview fallback, never a lock inversion.
template<class F,class... A> NVSDK_NGX_Result preview_call(F fn,A... args){
    std::unique_lock lock(mutex,std::try_to_lock);
    if(!lock.owns_lock() || stopping || !installed || !fn)return NVSDK_NGX_Result_FAIL_FeatureNotSupported;
    return fn(args...);
}
std::atomic<unsigned> inside{0};
struct Call {
    Call() {
        inside.fetch_add(1, std::memory_order_acquire);
    }
    ~Call() {
        inside.fetch_sub(1, std::memory_order_release);
    }
};
HMODULE pinned_addon = nullptr, pinned_runtime = nullptr;
ULONGLONG last_probe = 0;
std::vector<void *> targets;
struct Feature {
    unsigned width = 0, height = 0, out_width = 0, out_height = 0;
    bool main = false;
    unsigned allocation_width = 0, allocation_height = 0;
    const char *source = "creation contract";
    unsigned flags = 0;
    bool flags_known = false;
    hdr::DlssInput hdr_buffers;
};
// NGX owns live feature handles. Keep their private inputs/history until its
// successful ReleaseFeature, including addon teardown before game teardown.
// No COM destruction under the loader lock if the game exits with live handles.
auto &features = *new std::unordered_map<const NVSDK_NGX_Handle *, Feature>;

struct DlssDeringer {
    struct FormatInfo {
        DXGI_FORMAT srv = DXGI_FORMAT_UNKNOWN;
        DXGI_FORMAT scratch_tex = DXGI_FORMAT_UNKNOWN;
        DXGI_FORMAT scratch_uav = DXGI_FORMAT_UNKNOWN;
        bool is_srgb = false;
    };
    struct Params {
        std::uint32_t in_x, in_y, in_w, in_h;
        std::uint32_t out_x, out_y, out_w, out_h;
        std::uint32_t out_srgb, pad0, pad1, pad2;
    };
    static FormatInfo map_format(DXGI_FORMAT fmt) {
        switch (fmt) {
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            return {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, false};
        case DXGI_FORMAT_R11G11B10_FLOAT:
            return {DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R11G11B10_FLOAT, false};
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
            return {DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT, false};
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            return {DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM, false};
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            return {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, false};
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            return {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM, true};
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            return {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM, false};
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            return {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM, true};
        default:
            return {};
        }
    }
    static ComPtr<ID3DBlob> compile_shader() {
        static std::once_flag once;
        static ComPtr<ID3DBlob> cached;
        std::call_once(once, [] {
            static constexpr char kSource[] = R"(
Texture2D<float4> InputColor : register(t0);
Texture2D<float4> DlssOutput : register(t1);
RWTexture2D<float4> ScratchOut : register(u0);
cbuffer Params : register(b0) {
    uint InBaseX, InBaseY, InWidth, InHeight;
    uint OutBaseX, OutBaseY, OutWidth, OutHeight;
    uint OutputIsSrgb, Pad0, Pad1, Pad2;
};
float3 linear_to_srgb(float3 c) {
    c = saturate(c);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055;
    return (c <= 0.0031308) ? lo : hi;
}
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= OutWidth || id.y >= OutHeight) return;
    float4 cur = DlssOutput.Load(int3(int(OutBaseX + id.x), int(OutBaseY + id.y), 0));
    float2 uv = (float2(id.xy) + 0.5) / float2(OutWidth, OutHeight);
    int2 max_in = int2(int(InWidth) - 1, int(InHeight) - 1);
    int2 center = clamp(int2(floor(uv * float2(InWidth, InHeight))), int2(0, 0), max_in);
    float3 lo = float3(3.4e38, 3.4e38, 3.4e38);
    float3 hi = float3(-3.4e38, -3.4e38, -3.4e38);
    float3 fallback = float3(0.0, 0.0, 0.0);
    bool has_valid = false;
    bool has_center = false;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            int2 p = clamp(center + int2(dx, dy), int2(0, 0), max_in);
            float3 s = InputColor.Load(int3(int(InBaseX) + p.x, int(InBaseY) + p.y, 0)).rgb;
            if (!any(isnan(s) || isinf(s))) {
                lo = min(lo, s);
                hi = max(hi, s);
                if (!has_valid || (dx == 0 && dy == 0 && !has_center)) {
                    fallback = s;
                    if (dx == 0 && dy == 0) has_center = true;
                }
                has_valid = true;
            }
        }
    }
    if (has_valid) {
        if (any(isnan(cur.rgb) || isinf(cur.rgb)))
            cur.rgb = fallback;
        else
            cur.rgb = clamp(cur.rgb, lo, hi);
    }
    if (OutputIsSrgb != 0)
        cur.rgb = linear_to_srgb(cur.rgb);
    ScratchOut[id.xy] = cur;
}
)";
            ComPtr<ID3DBlob> blob, err;
            if (SUCCEEDED(D3DCompile(kSource, sizeof(kSource) - 1, "xivrender_dlss_deringer", nullptr, nullptr,
                                     "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, 0,
                                     &blob, &err)))
                cached = std::move(blob);
            else if (err)
                log_message(std::string("Post-DLSS anti-ringing shader compile failed: ") +
                            static_cast<const char *>(err->GetBufferPointer()));
        });
        return cached;
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3DDeviceContextState> state;
    ComPtr<ID3D11ComputeShader> shader;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11Texture2D> scratch;
    ComPtr<ID3D11UnorderedAccessView> scratch_uav;
    DXGI_FORMAT scratch_format = DXGI_FORMAT_UNKNOWN;
    unsigned scratch_w = 0, scratch_h = 0;

    void reset() {
        scratch_uav.Reset();
        scratch.Reset();
        scratch_format = DXGI_FORMAT_UNKNOWN;
        scratch_w = scratch_h = 0;
        constants.Reset();
        shader.Reset();
        state.Reset();
        device.Reset();
    }

    bool ensure_device(ID3D11Device *dev) {
        if (!dev) return false;
        if (device.Get() == dev && shader && constants && state) return true;
        reset();
        const auto blob = compile_shader();
        if (!blob) return false;
        ComPtr<ID3D11Device1> dev1;
        if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&dev1)))) return false;
        const D3D_FEATURE_LEVEL fl = dev->GetFeatureLevel();
        ComPtr<ID3DDeviceContextState> s;
        if (FAILED(dev1->CreateDeviceContextState(0, &fl, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device), nullptr, &s)))
            return false;
        ComPtr<ID3D11ComputeShader> cs;
        if (FAILED(dev->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &cs)))
            return false;
        D3D11_BUFFER_DESC cb{};
        cb.ByteWidth = sizeof(Params);
        cb.Usage = D3D11_USAGE_DYNAMIC;
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ComPtr<ID3D11Buffer> buf;
        if (FAILED(dev->CreateBuffer(&cb, nullptr, &buf))) return false;
        device = dev;
        state = std::move(s);
        shader = std::move(cs);
        constants = std::move(buf);
        return true;
    }

    bool ensure_scratch(unsigned w, unsigned h, const FormatInfo &fmt) {
        if (scratch && scratch_uav && scratch_w == w && scratch_h == h && scratch_format == fmt.scratch_tex)
            return true;
        scratch_uav.Reset();
        scratch.Reset();
        scratch_format = DXGI_FORMAT_UNKNOWN;
        scratch_w = scratch_h = 0;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = fmt.scratch_tex;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        ComPtr<ID3D11Texture2D> tex;
        if (FAILED(device->CreateTexture2D(&td, nullptr, &tex))) return false;
        D3D11_UNORDERED_ACCESS_VIEW_DESC uavd{};
        uavd.Format = fmt.scratch_uav;
        uavd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11UnorderedAccessView> uav;
        if (FAILED(device->CreateUnorderedAccessView(tex.Get(), &uavd, &uav))) return false;
        scratch = std::move(tex);
        scratch_uav = std::move(uav);
        scratch_format = fmt.scratch_tex;
        scratch_w = w;
        scratch_h = h;
        return true;
    }

    void apply(ID3D11DeviceContext *ctx, ID3D11Texture2D *in_tex, unsigned in_x, unsigned in_y, unsigned in_w,
               unsigned in_h, ID3D11Texture2D *out_tex, unsigned out_x, unsigned out_y, unsigned out_w,
               unsigned out_h) {
        if (!ctx || !in_tex || !out_tex || !in_w || !in_h || !out_w || !out_h || in_tex == out_tex) return;
        D3D11_TEXTURE2D_DESC in_desc{}, out_desc{};
        in_tex->GetDesc(&in_desc);
        out_tex->GetDesc(&out_desc);
        if (in_desc.SampleDesc.Count != 1 || out_desc.SampleDesc.Count != 1) return;
        if (!(in_desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) || !(out_desc.BindFlags & D3D11_BIND_SHADER_RESOURCE))
            return;
        if (in_x + in_w > in_desc.Width || in_y + in_h > in_desc.Height || out_x + out_w > out_desc.Width ||
            out_y + out_h > out_desc.Height)
            return;
        const auto in_fmt = map_format(in_desc.Format);
        const auto out_fmt = map_format(out_desc.Format);
        if (in_fmt.srv == DXGI_FORMAT_UNKNOWN || out_fmt.srv == DXGI_FORMAT_UNKNOWN ||
            in_fmt.is_srgb != out_fmt.is_srgb)
            return;
        ComPtr<ID3D11Device> dev;
        ctx->GetDevice(&dev);
        if (!ensure_device(dev.Get()) || !ensure_scratch(out_w, out_h, out_fmt)) return;
        ComPtr<ID3D11DeviceContext1> ctx1;
        if (FAILED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1)))) return;

        D3D11_SHADER_RESOURCE_VIEW_DESC in_srvd{};
        in_srvd.Format = in_fmt.srv;
        in_srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        in_srvd.Texture2D.MipLevels = 1;
        ComPtr<ID3D11ShaderResourceView> in_srv;
        if (FAILED(dev->CreateShaderResourceView(in_tex, &in_srvd, &in_srv))) return;

        D3D11_SHADER_RESOURCE_VIEW_DESC out_srvd{};
        out_srvd.Format = out_fmt.srv;
        out_srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        out_srvd.Texture2D.MipLevels = 1;
        ComPtr<ID3D11ShaderResourceView> out_srv;
        if (FAILED(dev->CreateShaderResourceView(out_tex, &out_srvd, &out_srv))) return;

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return;
        const Params params{in_x, in_y, in_w, in_h, out_x, out_y, out_w, out_h, out_fmt.is_srgb ? 1u : 0u, 0, 0, 0};
        std::memcpy(mapped.pData, &params, sizeof(params));
        ctx->Unmap(constants.Get(), 0);

        ComPtr<ID3DDeviceContextState> prev;
        ctx1->SwapDeviceContextState(state.Get(), &prev);
        ID3D11ShaderResourceView *srvs[2] = {in_srv.Get(), out_srv.Get()};
        ID3D11UnorderedAccessView *uavs[1] = {scratch_uav.Get()};
        ID3D11Buffer *cbs[1] = {constants.Get()};
        ctx->CSSetShader(shader.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, cbs);
        ctx->CSSetShaderResources(0, 2, srvs);
        ctx->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        ctx->Dispatch((out_w + 7) / 8, (out_h + 7) / 8, 1);
        ID3D11ShaderResourceView *null_srvs[2] = {};
        ID3D11UnorderedAccessView *null_uavs[1] = {};
        ID3D11Buffer *null_cbs[1] = {};
        ctx->CSSetShaderResources(0, 2, null_srvs);
        ctx->CSSetUnorderedAccessViews(0, 1, null_uavs, nullptr);
        ctx->CSSetConstantBuffers(0, 1, null_cbs);
        ctx->CSSetShader(nullptr, nullptr, 0);
        ctx1->SwapDeviceContextState(prev.Get(), nullptr);

        const D3D11_BOX box{0, 0, 0, out_w, out_h, 1};
        ctx->CopySubresourceRegion(out_tex, 0, out_x, out_y, 0, scratch.Get(), 0, &box);
    }
};
DlssDeringer deringer;
unsigned value(const NVSDK_NGX_Parameter *p, const char *name, unsigned fallback = 0) {
    unsigned v = fallback;
    return p && p->Get(name, &v) == NVSDK_NGX_Result_Success ? v : fallback;
}
int integer_value(const NVSDK_NGX_Parameter *p, const char *name, int fallback = -1) {
    int v = fallback;
    if (p && p->Get(name, &v) == NVSDK_NGX_Result_Success)
        return v;
    unsigned u = 0;
    return p && p->Get(name, &u) == NVSDK_NGX_Result_Success && u <= INT_MAX ? int(u) : fallback;
}
NVSDK_NGX_Result NVSDK_CONV optimal(NVSDK_NGX_Parameter *p) {
    Call call;
    std::lock_guard lock(mutex);
    const auto cfg = settings_snapshot();
    const auto status = status_snapshot();
    const int quality = integer_value(p, NVSDK_NGX_Parameter_PerfQualityValue);
    const auto width = value(p, NVSDK_NGX_Parameter_Width), height = value(p, NVSDK_NGX_Parameter_Height);
    const auto scale = ngx_scale(quality);
    const bool control = !stopping && p && fixed_dlss_resolution(cfg.dlss) && scale && width && height &&
                         width == status.display_width && height == status.display_height && width <= 16384 &&
                         height <= 16384;
    if (control && quality == 4)
        p->Set(NVSDK_NGX_Parameter_PerfQualityValue, 2);
    const auto result =
        static_cast<NVSDK_NGX_Result>(invoke_callback(reinterpret_cast<void *>(original_optimal), p));
    if (control && quality == 4)
        p->Set(NVSDK_NGX_Parameter_PerfQualityValue, quality);
    if (control && result == NVSDK_NGX_Result_Success) {
        const auto w = dlss_extent(width, *scale), h = dlss_extent(height, *scale);
        p->Set(NVSDK_NGX_Parameter_OutWidth, w);
        p->Set(NVSDK_NGX_Parameter_OutHeight, h);
        p->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Width, w);
        p->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height, h);
        p->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width, w);
        p->Set(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height, h);
    }
    static TraceBudget trace;
    if (trace.take(trace_epoch(), 24)) {
        log_message("NGX optimal contract request#" + std::to_string(trace_epoch()) +
                    ": perf_quality=" + std::to_string(quality) + ", controlled=" + std::to_string(control) +
                    ", display=" + std::to_string(width) + "x" + std::to_string(height) +
                    ", returned=" + std::to_string(value(p, NVSDK_NGX_Parameter_OutWidth)) + "x" +
                    std::to_string(value(p, NVSDK_NGX_Parameter_OutHeight)) +
                    ", result=" + std::to_string(unsigned(result)));
    }
    return result;
}
void startup(const std::string &reason) {
    modify_status([&](Status &s) { s.dlss_startup = reason; });
}
Feature dimensions(const NVSDK_NGX_Parameter *p, bool evaluation = false) {
    Feature f;
    f.flags_known =
        p && p->Get(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, &f.flags) == NVSDK_NGX_Result_Success;
    f.width = value(p, NVSDK_NGX_Parameter_Width);
    f.height = value(p, NVSDK_NGX_Parameter_Height);
    f.out_width = value(p, NVSDK_NGX_Parameter_OutWidth);
    f.out_height = value(p, NVSDK_NGX_Parameter_OutHeight);
    auto extent = [&](const char *key, unsigned &w, unsigned &h) {
        ID3D11Resource *raw = nullptr;
        p->Get(key, &raw);
        ComPtr<ID3D11Texture2D> texture;
        if (raw && SUCCEEDED(raw->QueryInterface(IID_PPV_ARGS(&texture)))) {
            D3D11_TEXTURE2D_DESC d{};
            texture->GetDesc(&d);
            if (!w)
                w = d.Width;
            if (!h)
                h = d.Height;
        }
    };
    extent(NVSDK_NGX_Parameter_Output, f.out_width, f.out_height);
    extent(NVSDK_NGX_Parameter_Color, f.width, f.height);
    if (evaluation) {
        f.width = value(p, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, f.width);
        f.height = value(p, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, f.height);
    }
    const auto status = status_snapshot();
    f.main = f.out_width >= 640 && f.out_height >= 360 && status.display_width &&
             f.out_width == status.display_width && f.out_height == status.display_height;
    return f;
}
void texture_extent(const NVSDK_NGX_Parameter *p, const char *key, unsigned &w, unsigned &h,
                    unsigned &format) {
    ID3D11Resource *raw = nullptr;
    ComPtr<ID3D11Texture2D> texture;
    if (p->Get(key, &raw) == NVSDK_NGX_Result_Success && raw &&
        SUCCEEDED(raw->QueryInterface(IID_PPV_ARGS(&texture)))) {
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        w = desc.Width;
        h = desc.Height;
        format = unsigned(desc.Format);
    }
}
std::string float_parameter(const NVSDK_NGX_Parameter *p, const char *key) {
    float v = 0;
    if (p->Get(key, &v) != NVSDK_NGX_Result_Success)
        return "missing";
    std::ostringstream out;
    out << std::setprecision(9) << v;
    return out.str();
}
constexpr std::array<const char *, 6> preset_keys{
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraQuality};
NVSDK_NGX_Result NVSDK_CONV create(ID3D11DeviceContext *context, NVSDK_NGX_Feature id, NVSDK_NGX_Parameter *p,
                                   NVSDK_NGX_Handle **handle) {
    Call call;
    d3d11_work::Guard context_owner;
    std::lock_guard lock(mutex);
    if (stopping || !p || id != NVSDK_NGX_Feature_SuperSampling)
        return original_create(context, id, p, handle);
    auto f = dimensions(p);
    const auto settings = settings_snapshot();
    std::array<unsigned, 6> previous{};
    const bool override =
        f.main && settings.dlss.enabled && settings.dlss.model_preset != DlssModelPreset::Automatic;
    if (override)
        for (size_t i = 0; i < preset_keys.size(); ++i) {
            previous[i] = value(p, preset_keys[i]);
            p->Set(preset_keys[i], unsigned(settings.dlss.model_preset));
        }
    // Let FFXIV and NGX own the handle and all GPU model history. A live preset
    // request uses the native resize/recreate path, never a second private model.
    const int previous_quality = integer_value(p, NVSDK_NGX_Parameter_PerfQualityValue);
    const bool custom_ultra_quality = f.main && fixed_dlss_resolution(settings.dlss) && previous_quality == 4;
    if (custom_ultra_quality)
        p->Set(NVSDK_NGX_Parameter_PerfQualityValue, 2);
    const unsigned original_flags = value(p, NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags);
    const bool hdr_feature = f.main && f.flags_known && hdr::active();
    if (hdr_feature) {
        f.flags |= NVSDK_NGX_DLSS_Feature_Flags_IsHDR;
        p->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, f.flags);
    }
    const auto result = original_create(context, id, p, handle);
    if (hdr_feature)
        p->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, original_flags);
    if (custom_ultra_quality)
        p->Set(NVSDK_NGX_Parameter_PerfQualityValue, previous_quality);
    if (override)
        for (size_t i = 0; i < preset_keys.size(); ++i)
            p->Set(preset_keys[i], previous[i]);
    if (result == NVSDK_NGX_Result_Success && handle && *handle) {
        features[*handle] = f;
        if (f.main) {
            if(f.flags_known)preview::set_main_hdr((f.flags&NVSDK_NGX_DLSS_Feature_Flags_IsHDR)!=0);
            modify_status([&](Status &s) {
                s.last_created_model =
                    override ? int(settings.dlss.model_preset) : int(DlssModelPreset::Automatic);
                ++s.creates;
                s.message = "Native DLSS feature created";
            });
            log_message("Native DLSS feature created: " + std::to_string(f.width) + "x" +
                        std::to_string(f.height) + " -> " + std::to_string(f.out_width) + "x" +
                        std::to_string(f.out_height) + ", requested model " +
                        std::to_string(unsigned(settings.dlss.model_preset)));
        }
    } else if (f.main) {
        modify_status([&](Status &s) {
            ++s.failures;
            s.message = "Native DLSS creation failed; see XIVRender.log";
        });
    }
    std::ostringstream created;
    created << "NGX Create request#" << trace_epoch() << " context=" << context
            << " handle=" << (handle ? *handle : nullptr) << " main=" << f.main
            << " quality=" << quality_name(settings.dlss.quality)
            << " requested_model=" << model_name(settings.dlss.model_preset) << " hint_override=" << override
            << " custom_ultra_quality=" << custom_ultra_quality << " input_contract=" << f.width << 'x'
            << f.height << " output_contract=" << f.out_width << 'x' << f.out_height
            << " perf_quality=" << value(p, NVSDK_NGX_Parameter_PerfQualityValue, 999) << " flags=" << f.flags
            << " hdr=" << hdr_feature << " result=0x" << std::hex << unsigned(result);
    log_message(created.str());
    return result;
}
NVSDK_NGX_Result NVSDK_CONV evaluate(ID3D11DeviceContext *context, const NVSDK_NGX_Handle *handle,
                                     const NVSDK_NGX_Parameter *p, PFN_NVSDK_NGX_ProgressCallback callback) {
    const auto lock_started = fg::TimingClock::now();
    Call call;
    d3d11_work::Guard context_owner;
    std::lock_guard lock(mutex);
    const bool profile_timing = fg::output_requested();
    if (profile_timing)
        fg::note_timing(fg::TimingPhase::NativeSrLock, fg::elapsed_ms(lock_started));
    if (stopping || !p)
        return original_evaluate(context, handle, p, callback);
    auto found = features.find(handle);
    auto f = found == features.end() ? dimensions(p, true) : found->second;
    const auto nr_reference_width = f.width, nr_reference_height = f.height;
    // Late addon attachment may miss CreateFeature. Recover only from explicit
    // native evaluation metadata; do not assume that a preview is the world.
    unsigned colour_format = 0, out_format = 0, output_allocation_width = 0, output_allocation_height = 0;
    texture_extent(p, NVSDK_NGX_Parameter_Color, f.allocation_width, f.allocation_height, colour_format);
    texture_extent(p, NVSDK_NGX_Parameter_Output, output_allocation_width, output_allocation_height,
                   out_format);
    const auto active_width = value(p, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width);
    const auto active_height = value(p, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height);
    if (active_width && active_height && (!f.allocation_width || active_width <= f.allocation_width) &&
        (!f.allocation_height || active_height <= f.allocation_height)) {
        f.width = active_width;
        f.height = active_height;
        f.source = "evaluation subrect";
    }
    if (!f.out_width)
        f.out_width = value(p, NVSDK_NGX_Parameter_OutWidth);
    if (!f.out_height)
        f.out_height = value(p, NVSDK_NGX_Parameter_OutHeight);
    if (!f.main) {
        const auto s = status_snapshot();
        f.main = f.out_width >= 640 && f.out_height >= 360 && f.out_width == s.display_width &&
                 f.out_height == s.display_height;
        if (f.main && found != features.end())
            found->second.main = true; // created before the display size was known
    }
    const auto settings = settings_snapshot();
    if (f.main && f.width && f.height && f.out_width && f.out_height) {
        if(f.flags_known)preview::set_main_hdr((f.flags&NVSDK_NGX_DLSS_Feature_Flags_IsHDR)!=0);
        ffxiv::measured_size(f.width, f.height, f.out_width, f.out_height);
        ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        if (!mip::is_attached())
            attach_device(device.Get());
        mip::update(settings.dlss.enabled && settings.dlss.automatic_mip_bias, f.width, f.out_width);
        ID3D11Resource *raw = nullptr;
        p->Get(NVSDK_NGX_Parameter_Depth, &raw);
        ComPtr<ID3D11Texture2D> depth_texture;
        if (raw)
            raw->QueryInterface(IID_PPV_ARGS(&depth_texture));
        if (depth_texture && settings.reshade.automatic_depth)
            depth::capture(context, depth_texture.Get(), f.width, f.height,
                           value(p, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X),
                           value(p, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y), f.out_width,
                           f.out_height, !fixed_dlss_resolution(settings.dlss));
    }
    hdr::DlssInput hdr_input = f.hdr_buffers;
    NgxOverlay hdr_parameters(p);
    const bool hdr_feature =
        f.main && f.flags_known && (f.flags & NVSDK_NGX_DLSS_Feature_Flags_IsHDR) && hdr::active();
    if (hdr_feature) {
        ID3D11Resource *raw = nullptr;
        ComPtr<ID3D11Texture2D> color;
        p->Get(NVSDK_NGX_Parameter_Color, &raw);
        if (raw)
            raw->QueryInterface(IID_PPV_ARGS(&color));
        if (!color || !hdr::prepare_dlss(context, color.Get(), f.width, f.height,
                                         value(p, NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X),
                                         value(p, NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y),
                                         f.out_width, f.out_height, hdr_input)) {
            const auto failed = modify_status([](Status &s) {
                ++s.failures;
                s.message = "HDR input preparation failed; see log";
            });
            if (failed.failures <= 8 || failed.failures % 256 == 0)
                log_message("HDR input preparation rejected before native DLSS: " + hdr::status());
            // The native camera producer already queued this world frame.
            // Consume its cohort even though no output can be interpolated.
            if (fg::output_requested())
                fg::capture({});
            native_nr::cancel_presr();
            return NVSDK_NGX_Result_FAIL_InvalidParameter;
        }
        if (found != features.end())
            found->second.hdr_buffers = hdr_input;
        hdr_parameters.Set(NVSDK_NGX_Parameter_Color, static_cast<ID3D11Resource *>(hdr_input.color.Get()));
        hdr_parameters.Set(NVSDK_NGX_Parameter_Output, static_cast<ID3D11Resource *>(hdr_input.output.Get()));
        hdr_parameters.Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X, 0u);
        hdr_parameters.Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y, 0u);
        hdr_parameters.Set(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X, 0u);
        hdr_parameters.Set(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y, 0u);
    }
    static std::uint64_t real_frame = 0;
    const auto frame_id = f.main ? ++real_frame : 0;
    if (f.main && f.flags_known && settings.nr.enabled && settings.nr.generate_before_sr_apply_after &&
        context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        const auto texture = [&](const char *key) {
            ID3D11Resource *raw=nullptr; ComPtr<ID3D11Texture2D> image;
            if (p->Get(key,&raw)==NVSDK_NGX_Result_Success && raw) raw->QueryInterface(IID_PPV_ARGS(&image));
            return image;
        };
        auto color=hdr_feature?hdr_input.color:texture(NVSDK_NGX_Parameter_Color);
        auto depth=texture(NVSDK_NGX_Parameter_Depth), motion=texture(NVSDK_NGX_Parameter_MotionVectors);
        nr::FrameInput pre;
        pre.model_reference_width=nr_reference_width;
        pre.model_reference_height=nr_reference_height;
        pre.frame_id=frame_id; pre.sr_feature=handle;
        pre.reset=value(p,NVSDK_NGX_Parameter_Reset)!=0;
        pre.hdr=(f.flags & NVSDK_NGX_DLSS_Feature_Flags_IsHDR)!=0;
        pre.motion_jittered=(f.flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered)!=0;
        auto &i=pre.images;
        i.color=color.Get(); i.depth=depth.Get(); i.motion=motion.Get();
        i.output_width=i.guide_width=f.width; i.output_height=i.guide_height=f.height;
        i.output_x=hdr_feature?0:value(p,NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X);
        i.output_y=hdr_feature?0:value(p,NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y);
        i.depth_x=value(p,NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X);
        i.depth_y=value(p,NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y);
        const bool low=(f.flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes)!=0;
        i.motion_width=low?f.width:f.out_width; i.motion_height=low?f.height:f.out_height;
        i.motion_x=value(p,NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X);
        i.motion_y=value(p,NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y);
        p->Get(NVSDK_NGX_Parameter_Jitter_Offset_X,&i.jitter_x);
        p->Get(NVSDK_NGX_Parameter_Jitter_Offset_Y,&i.jitter_y);
        p->Get(NVSDK_NGX_Parameter_MV_Scale_X,&i.motion_scale_x);
        p->Get(NVSDK_NGX_Parameter_MV_Scale_Y,&i.motion_scale_y);
        // Native scales express output pixels; NR now normalizes at input size.
        i.motion_scale_x *= f.out_width ? float(f.width)/f.out_width : 0;
        i.motion_scale_y *= f.out_height ? float(f.height)/f.out_height : 0;
        i.depth_inverted=(f.flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted)!=0;
        i.linear_hdr=pre.hdr;
        const auto nr_started=fg::TimingClock::now();
        native_nr::before_upscale(pre);
        if (profile_timing) fg::note_timing(fg::TimingPhase::NeuralRendering,fg::elapsed_ms(nr_started));
    }
    if (hdr_feature && !hdr::encode_dlss(context)) {
        native_nr::cancel_presr();
        if (fg::output_requested()) fg::capture({});
        hdr::report("HDR input colour conversion failed before native DLSS");
        return NVSDK_NGX_Result_FAIL_InvalidParameter;
    }
    const auto evaluate_started = fg::TimingClock::now();
    const auto result = original_evaluate(context, handle, hdr_feature ? &hdr_parameters : p, callback);
    modify_status([&](Status &s) {
        ++s.dlss_calls;
        if (result == NVSDK_NGX_Result_Success) ++s.dlss_successes;
        if (result != NVSDK_NGX_Result_Success)
            s.dlss_frame = "Native DLSS evaluation failed; NGX result " + std::to_string(unsigned(result));
        else if (!f.main)
            s.dlss_frame = "DLSS output " + std::to_string(f.out_width) + "x" + std::to_string(f.out_height) +
                " does not match scene " + std::to_string(s.display_width) + "x" + std::to_string(s.display_height);
        else if (!f.flags_known)
            s.dlss_frame = "DLSS works, but its creation metadata was not captured; NR/FG cannot safely use this feature";
        else if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
            s.dlss_frame = "DLSS uses a deferred context; NR/FG require the native immediate context";
        else s.dlss_frame.clear();
    });
    if (f.main && result != NVSDK_NGX_Result_Success) native_nr::cancel_presr();
    if (profile_timing)
        fg::note_timing(fg::TimingPhase::NativeSrEvaluate, fg::elapsed_ms(evaluate_started));
    if (f.main && fg::output_requested() &&
        (result != NVSDK_NGX_Result_Success || !f.flags_known ||
         context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE))
        fg::capture({});
    if(result==NVSDK_NGX_Result_Success && f.main && context->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE)
        depth::observe_resolution(f.width,f.height,f.out_width,f.out_height,!fixed_dlss_resolution(settings.dlss));
    if (result == NVSDK_NGX_Result_Success && f.main && context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        const auto texture = [&](const char *key) {
            ID3D11Resource *raw = nullptr;
            ComPtr<ID3D11Texture2D> image;
            if (p->Get(key, &raw) == NVSDK_NGX_Result_Success && raw)
                raw->QueryInterface(IID_PPV_ARGS(&image));
            return image;
        };
        auto in_tex = hdr_feature ? hdr_input.color : texture(NVSDK_NGX_Parameter_Color);
        auto out_tex = hdr_feature ? hdr_input.output : texture(NVSDK_NGX_Parameter_Output);
        const unsigned in_x = hdr_feature ? 0 : value(p, NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X);
        const unsigned in_y = hdr_feature ? 0 : value(p, NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y);
        const unsigned out_x = hdr_feature ? 0 : value(p, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X);
        const unsigned out_y = hdr_feature ? 0 : value(p, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y);
        deringer.apply(context, in_tex.Get(), in_x, in_y, f.width, f.height, out_tex.Get(), out_x, out_y, f.out_width,
                       f.out_height);
    }
    if (result == NVSDK_NGX_Result_Success && hdr_feature)
        hdr::begin_nr(context);
    if (result == NVSDK_NGX_Result_Success && f.main && f.flags_known &&
        context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE &&
        (settings.nr.enabled || native_nr::needs_service() || fg::output_requested() || settings.reshade.native_guides)) {
        const auto texture = [&](const char *key) {
            ID3D11Resource *raw = nullptr;
            ComPtr<ID3D11Texture2D> image;
            if (p->Get(key, &raw) == NVSDK_NGX_Result_Success && raw)
                raw->QueryInterface(IID_PPV_ARGS(&image));
            return image;
        };
        auto color = hdr_feature ? hdr_input.working : texture(NVSDK_NGX_Parameter_Output);
        auto depth = texture(NVSDK_NGX_Parameter_Depth);
        auto motion = texture(NVSDK_NGX_Parameter_MotionVectors);
        nr::FrameInput frame;
        auto &images = frame.images;
        images.color = color.Get();
        images.depth = depth.Get();
        images.motion = motion.Get();
        images.output_width = f.out_width;
        images.output_height = f.out_height;
        images.output_x = hdr_feature ? 0 : value(p, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X);
        images.output_y = hdr_feature ? 0 : value(p, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y);
        images.guide_width = f.width;
        images.guide_height = f.height;
        images.depth_x = value(p, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X);
        images.depth_y = value(p, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y);
        const bool low_motion = (f.flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0;
        images.motion_width = low_motion ? f.width : f.out_width;
        images.motion_height = low_motion ? f.height : f.out_height;
        images.motion_x = value(p, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X);
        images.motion_y = value(p, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y);
        p->Get(NVSDK_NGX_Parameter_Jitter_Offset_X, &images.jitter_x);
        p->Get(NVSDK_NGX_Parameter_Jitter_Offset_Y, &images.jitter_y);
        p->Get(NVSDK_NGX_Parameter_MV_Scale_X, &images.motion_scale_x);
        p->Get(NVSDK_NGX_Parameter_MV_Scale_Y, &images.motion_scale_y);
        images.depth_inverted = (f.flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0;
        frame.hdr = (f.flags & NVSDK_NGX_DLSS_Feature_Flags_IsHDR) != 0;
        images.linear_hdr = frame.hdr;
        frame.motion_jittered = (f.flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0;
        frame.reset = value(p, NVSDK_NGX_Parameter_Reset) != 0;
        frame.sr_feature = handle;
        frame.frame_id = frame_id;
        depth::capture_motion(frame);
        if (settings.nr.enabled || native_nr::needs_service()) {
            const auto nr_started = fg::TimingClock::now();
            native_nr::after_upscale(frame);
            if (profile_timing)
                fg::note_timing(fg::TimingPhase::NeuralRendering, fg::elapsed_ms(nr_started));
        }
        fg::capture(frame);
    }
    if (result == NVSDK_NGX_Result_Success && hdr_feature) {
        ID3D11Resource *raw = nullptr;
        ComPtr<ID3D11Texture2D> color;
        p->Get(NVSDK_NGX_Parameter_Output, &raw);
        if (raw)
            raw->QueryInterface(IID_PPV_ARGS(&color));
        if (!hdr::finish_dlss(context, color.Get(), f.out_width, f.out_height,
                              value(p, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X),
                              value(p, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y)))
            hdr::report("HDR output conversion failed");
    }
    if (f.main) {
        const auto s = modify_status([&](Status &s) {
            s.jitter_phases = jitter_phase_count(f.width, f.out_width);
            s.mip_bias = mip::current();
            if (result == NVSDK_NGX_Result_Success) {
                s.render_width = f.width;
                s.render_height = f.height;
                s.output_width = f.out_width;
                s.output_height = f.out_height;
                s.input_allocation_width = f.allocation_width;
                s.input_allocation_height = f.allocation_height;
                s.resolution_source = f.source;
                s.evaluated_resolution = f.width && f.height && f.out_width && f.out_height;
                s.last_evaluation_tick = GetTickCount64();
                ++s.evaluations;
            } else
                ++s.failures;
        });
        static TraceBudget trace;
        static Feature last_layout;
        const bool layout_changed = f.width != last_layout.width || f.height != last_layout.height ||
                                    f.out_width != last_layout.out_width ||
                                    f.out_height != last_layout.out_height;
        const bool report_failure =
            result != NVSDK_NGX_Result_Success && (s.failures <= 8 || s.failures % 256 == 0);
        if (trace.take(trace_epoch()) || layout_changed || report_failure) {
            std::ostringstream line;
            line << "NGX Evaluate request#" << trace_epoch() << " eval=" << s.evaluations
                 << " handle=" << handle << " context=" << context
                 << " context_type=" << unsigned(context->GetType())
                 << " quality_request=" << quality_name(settings.dlss.quality)
                 << " model_request=" << model_name(settings.dlss.model_preset) << " input=" << f.width << 'x'
                 << f.height << " source=" << f.source << " output=" << f.out_width << 'x' << f.out_height
                 << " colour_allocation=" << f.allocation_width << 'x' << f.allocation_height
                 << " colour_format=" << colour_format << " output_allocation=" << output_allocation_width
                 << 'x' << output_allocation_height << " output_format=" << out_format
                 << " hdr=" << hdr_feature << " hdr_status=" << hdr::status()
                 << " jitter=" << float_parameter(p, NVSDK_NGX_Parameter_Jitter_Offset_X) << ','
                 << float_parameter(p, NVSDK_NGX_Parameter_Jitter_Offset_Y)
                 << " mv_scale=" << float_parameter(p, NVSDK_NGX_Parameter_MV_Scale_X) << ','
                 << float_parameter(p, NVSDK_NGX_Parameter_MV_Scale_Y)
                 << " frame_ms=" << float_parameter(p, NVSDK_NGX_Parameter_FrameTimeDeltaInMsec)
                 << " pre_exposure=" << float_parameter(p, NVSDK_NGX_Parameter_DLSS_Pre_Exposure)
                 << " reset=" << value(p, NVSDK_NGX_Parameter_Reset, 999) << " mip_bias=" << s.mip_bias
                 << " sampler_variants=" << mip::sampler_creations() << " result=0x" << std::hex
                 << unsigned(result);
            log_message(line.str());
        }
        last_layout = f;
    }
    return result;
}
NVSDK_NGX_Result NVSDK_CONV release(NVSDK_NGX_Handle *handle) {
    fg::diagnostics::Scope phase("native.dlss_release");
    Call call;
    auto presentation = fg::lock_native_source();
    d3d11_work::Guard context_owner;
    std::lock_guard lock(mutex);
    std::string retirement_error;
    if (!fg::retire_native_source(handle, retirement_error)) {
        log_message("Native SR release retained while FG is busy: " + retirement_error);
        return NVSDK_NGX_Result_FAIL_PlatformError;
    }
    const auto result = original_release(handle);
    if (result == NVSDK_NGX_Result_Success) {
        const auto found = features.find(handle);
        const bool main = found != features.end() && found->second.main;
        if (found != features.end())
            features.erase(found);
        // Evaluation takes its camera under this same mutex, so every camera
        // still queued belongs to an evaluation of the released feature.
        if (main && std::none_of(features.begin(), features.end(),
                                 [](const auto &entry) { return entry.second.main; }))
            fg::native_source_released();
    }
    return result;
}
HMODULE find_runtime() {
    std::vector<HMODULE> modules;
    DWORD module_error = 0;
    if (!process_modules(modules, module_error)) {
        startup("Cannot obtain a complete loaded-module list; retrying DLSS discovery; Windows error " + std::to_string(module_error));
        return nullptr;
    }
    // Streamline can load an additional SR snippet for its own dependencies.
    // Those private copies must not suppress interception of FFXIV's native
    // snippet, or receive the game's quality/HDR/NR hooks themselves. Do not
    // prefer arbitrary filenames outside this explicitly owned subtree: NVIDIA
    // cache replacements can have hashed names, and true ambiguity remains an
    // error rather than guessing which caller owns the model.
    std::filesystem::path private_root;
    HMODULE self = nullptr;
    wchar_t own_path[32768]{};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&poll), &self) &&
        GetModuleFileNameW(self, own_path, 32768))
        private_root =
            (std::filesystem::path(own_path).parent_path() / L"XIVRender/runtime").lexically_normal();
    auto private_prefix = private_root.native();
    if (!private_prefix.empty() && private_prefix.back() != L'\\')
        private_prefix += L'\\';
    HMODULE found = nullptr;
    std::filesystem::path found_path;
    unsigned ignored_private = 0;
    for (auto module : modules) {
        if (!GetProcAddress(module, "NVSDK_NGX_D3D11_CreateFeature") ||
            !GetProcAddress(module, "NVSDK_NGX_D3D11_EvaluateFeature") ||
            !GetProcAddress(module, "NVSDK_NGX_D3D11_ReleaseFeature"))
            continue;
        wchar_t path[32768]{};
        if (!GetModuleFileNameW(module, path, 32768))
            continue;
        const auto candidate = std::filesystem::path(path).lexically_normal();
        const auto &native = candidate.native();
        if (!private_prefix.empty() && native.size() > private_prefix.size() &&
            _wcsnicmp(native.c_str(), private_prefix.c_str(), private_prefix.size()) == 0) {
            ++ignored_private;
            continue;
        }
        bool identity = _wcsicmp(std::filesystem::path(path).filename().c_str(), L"nvngx_dlss.dll") == 0;
        if (!identity && GetProcAddress(module, "NGX_SNIPPETS_GetRequiredDriverSupport")) {
            DWORD ignored = 0;
            const auto length = GetFileVersionInfoSizeW(path, &ignored);
            std::vector<std::uint8_t> info(length);
            if (length && GetFileVersionInfoW(path, 0, length, info.data())) {
                struct Translation {
                    WORD language, codepage;
                };
                Translation *translations = nullptr;
                UINT bytes = 0;
                if (VerQueryValueW(info.data(), L"\\VarFileInfo\\Translation",
                                   reinterpret_cast<void **>(&translations), &bytes))
                    for (unsigned j = 0; j < bytes / sizeof(Translation); ++j) {
                        auto field = [&](const wchar_t *name) -> const wchar_t * {
                            wchar_t key[128]{};
                            swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\%s",
                                       translations[j].language, translations[j].codepage, name);
                            wchar_t *text = nullptr;
                            UINT chars = 0;
                            return VerQueryValueW(info.data(), key, reinterpret_cast<void **>(&text), &chars) &&
                                   text && chars && text[chars - 1] == L'\0' ? text : L"";
                        };
                        if (dlss_sr_metadata(field(L"OriginalFilename"), field(L"CompanyName"),
                                             field(L"InternalName"), field(L"ProductName"))) {
                            identity = true;
                            break;
                        }
                    }
            }
        }
        if (identity) {
            if (found && found != module) {
                startup("More than one game DLSS runtime is loaded; hooks withheld to avoid attaching to the wrong model");
                static ULONGLONG last_ambiguity = 0;
                const auto now = GetTickCount64();
                if (!last_ambiguity || now - last_ambiguity >= 15000) {
                    last_ambiguity = now;
                    log_message(
                        "Multiple non-private native DLSS SR runtimes are loaded; interception withheld: " +
                        utf8_path(found_path) + " and " + utf8_path(candidate));
                }
                return nullptr;
            }
            found = module;
            found_path = candidate;
        }
    }
    static std::filesystem::path reported_selection;
    static unsigned reported_private = 0;
    if (found && (found_path != reported_selection || ignored_private != reported_private)) {
        reported_selection = found_path;
        reported_private = ignored_private;
        log_message("Native DLSS SR selected: " + utf8_path(found_path) +
                    "; private provider/helper modules excluded=" + std::to_string(ignored_private));
    }
    if (!found) startup("No recognized game DLSS SR runtime found in " + std::to_string(modules.size()) +
                        " loaded modules; private provider modules excluded=" + std::to_string(ignored_private));
    return found;
}
bool pristine(HMODULE module, void *function) {
    wchar_t path[32768]{};
    if (!GetModuleFileNameW(module, path, 32768))
        return false;
    std::ifstream file(std::filesystem::path(path), std::ios::binary);
    if (!file)
        return false;
    // Model DLLs may contain hundreds of megabytes of weights. Only PE headers
    // and the target prologue are needed; never load the model image into RAM.
    IMAGE_DOS_HEADER dos{};
    if (!file.read(reinterpret_cast<char *>(&dos), sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < 0 || dos.e_lfanew > 16 * 1024 * 1024)
        return false;
    file.seekg(dos.e_lfanew);
    DWORD signature = 0;
    IMAGE_FILE_HEADER header{};
    if (!file.read(reinterpret_cast<char *>(&signature), sizeof(signature)) ||
        signature != IMAGE_NT_SIGNATURE || !file.read(reinterpret_cast<char *>(&header), sizeof(header)) ||
        header.Machine != IMAGE_FILE_MACHINE_AMD64 || header.NumberOfSections > 96)
        return false;
    file.seekg(header.SizeOfOptionalHeader, std::ios::cur);
    std::vector<IMAGE_SECTION_HEADER> sections(header.NumberOfSections);
    if (!file.read(reinterpret_cast<char *>(sections.data()),
                   std::streamsize(sections.size() * sizeof(IMAGE_SECTION_HEADER))))
        return false;
    const auto offset = reinterpret_cast<std::uintptr_t>(function) - reinterpret_cast<std::uintptr_t>(module);
    std::array<std::uint8_t, 16> disk{}, live{};
    bool located = false;
    for (const auto &section : sections)
        if (offset >= section.VirtualAddress && offset - section.VirtualAddress < section.SizeOfRawData &&
            section.SizeOfRawData - (offset - section.VirtualAddress) >= disk.size() &&
            (section.Characteristics & IMAGE_SCN_MEM_EXECUTE)) {
            file.seekg(std::streamoff(section.PointerToRawData) +
                       std::streamoff(offset - section.VirtualAddress));
            located = bool(file.read(reinterpret_cast<char *>(disk.data()), disk.size()));
            break;
        }
    SIZE_T copied = 0;
    return located && ReadProcessMemory(GetCurrentProcess(), function, live.data(), live.size(), &copied) &&
           copied == live.size() && live == disk;
}
} // namespace
void attach_device(ID3D11Device *device) {
    if (!device || stopping || mip::is_attached())
        return;
    std::string shutdown_error;
    if (!ngx::guard_native_shutdown(device, shutdown_error) && !shutdown_error.empty())
        log_message(shutdown_error);
    ComPtr<ID3D11DeviceContext> context;
    device->GetImmediateContext(&context);
    std::string error;
    if (!mip::attach(context.Get(), error) && !error.empty()) {
        static bool reported = false;
        if (!reported) {
            reported = true;
            log_message(error);
        }
    }
}
void poll() {
    std::string shutdown_error;
    ngx::guard_native_shutdown(nullptr, shutdown_error);
    if (installed || stopping)
        return;
    std::lock_guard lock(mutex);
    if (installed || stopping || GetTickCount64() - last_probe < 500)
        return;
    last_probe = GetTickCount64();
    HMODULE module = find_runtime();
    if (!module)
        return;
    DWORD bridge_error = ERROR_MOD_NOT_FOUND;
    if (!caller_bridge) {
        HMODULE self = nullptr;
        wchar_t own_path[32768]{};
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&poll), &self) &&
            GetModuleFileNameW(self, own_path, 32768)) {
            const auto path = std::filesystem::path(own_path).parent_path() /
                              L"XIVRender/runtime/XIVRender_nvngx.dll_nr.dll";
            caller_bridge = LoadLibraryExW(
                path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (!caller_bridge) bridge_error = GetLastError();
        }
    }
    const auto populate = caller_bridge ? reinterpret_cast<decltype(&XIVSR_PopulateCallbacks)>(
                                              GetProcAddress(caller_bridge, "XIVSR_PopulateCallbacks"))
                                        : nullptr;
    invoke_callback = caller_bridge ? reinterpret_cast<decltype(&XIVSR_InvokeCallback)>(
                                          GetProcAddress(caller_bridge, "XIVSR_InvokeCallback"))
                                    : nullptr;
    ngx::Parameters capabilities;
    void *optimal_target = nullptr;
    if (!caller_bridge) {
        startup("DLSS callback bridge could not load: XIVRender/runtime/XIVRender_nvngx.dll_nr.dll; Windows error " +
                std::to_string(bridge_error));
        return;
    }
    if (!populate || !invoke_callback) {
        startup("DLSS callback bridge is incompatible: required SR exports are missing");
        return;
    }
    const auto populated = populate(module, &capabilities);
    if (populated != 1) {
        startup("Game DLSS runtime rejected callback discovery; NGX result " + std::to_string(populated));
        return;
    }
    if (capabilities.Get(NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, &optimal_target) !=
            NVSDK_NGX_Result_Success || !optimal_target) {
        startup("Game DLSS runtime did not supply its optimal-resolution callback; retrying discovery");
        return;
    }
    if (!pristine(module, optimal_target)) {
        startup("DLSS resolution callback is modified or cannot be verified; another controller may own it");
        return;
    }
    const char *names[]{"NVSDK_NGX_D3D11_CreateFeature", "NVSDK_NGX_D3D11_EvaluateFeature",
                        "NVSDK_NGX_D3D11_ReleaseFeature"};
    void *hooks[]{reinterpret_cast<void *>(&create), reinterpret_cast<void *>(&evaluate),
                  reinterpret_cast<void *>(&release)};
    void **originals[]{reinterpret_cast<void **>(&original_create),
                       reinterpret_cast<void **>(&original_evaluate),
                       reinterpret_cast<void **>(&original_release)};
    for (unsigned i = 0; i < 3; ++i) {
        auto *target = reinterpret_cast<void *>(GetProcAddress(module, names[i]));
        const bool unchanged = target && pristine(module, target);
        const auto hook_result = unchanged ? MH_CreateHook(target, hooks[i], originals[i]) : MH_ERROR_NOT_EXECUTABLE;
        if (!unchanged || hook_result != MH_OK) {
            log_message(std::string("Native DLSS hook rejected: ") + names[i] +
                        "; export=" + std::to_string(reinterpret_cast<std::uintptr_t>(target)) +
                        "; unchanged=" + std::to_string(unchanged) +
                        "; hook=" + MH_StatusToString(hook_result));
            for (auto *p : targets)
                MH_RemoveHook(p);
            targets.clear();
            auto s = status_snapshot();
            s.conflict = true;
            s.dlss_startup = std::string("Cannot install ") + names[i] + ": " + MH_StatusToString(hook_result) + "; retrying safely";
            s.message = "DLSS hooks unavailable or already modified by another addon";
            update_status(s);
            // No hooks were enabled. Retry a later stable load instead of
            // permanently disabling controls after a transient startup failure.
            return;
        }
        targets.push_back(target);
    }
    const auto optimal_hook = MH_CreateHook(optimal_target, reinterpret_cast<void *>(&optimal),
                                            reinterpret_cast<void **>(&original_optimal));
    if (optimal_hook != MH_OK) {
        for (auto *p : targets) MH_RemoveHook(p);
        targets.clear();
        // None of our hooks are enabled. A temporarily busy callback must not
        // permanently latch startup off; never remove the other owner's hook.
        startup(std::string("DLSS resolution hook unavailable: ") + MH_StatusToString(optimal_hook) +
                "; retrying safely");
        return;
    }
    targets.push_back(optimal_target);
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&poll), &pinned_addon) ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(targets.front()), &pinned_runtime)) {
        for (auto *p : targets)
            MH_RemoveHook(p);
        targets.clear();
        startup("Cannot retain DLSS callback modules for safe lifetime; retrying startup");
        return;
    }
    for (auto *p : targets)
        if (MH_EnableHook(p) != MH_OK) {
            for (auto *q : targets)
                MH_DisableHook(q);
            // An enabled wrapper may already be waiting for this mutex. Keep
            // its trampoline alive until shutdown can drain outside the lock.
            if (!inside.load(std::memory_order_acquire)) {
                for (auto *q : targets)
                    MH_RemoveHook(q);
                targets.clear();
            }
            stopping = !targets.empty();
            startup(stopping ? "DLSS hook activation failed with a callback in flight; restart required"
                             : "DLSS hook activation failed; retrying safely");
            return;
        }

    installed = true;
    preview::set_ngx({
        [](NVSDK_NGX_Parameter**p){try{*p=new ngx::Parameters;return NVSDK_NGX_Result_Success;}catch(...){return NVSDK_NGX_Result_FAIL_OutOfGPUMemory;}},
        [](NVSDK_NGX_Parameter*p){delete static_cast<ngx::Parameters*>(p);return NVSDK_NGX_Result_Success;},
        [](ID3D11DeviceContext*c,NVSDK_NGX_Feature f,NVSDK_NGX_Parameter*p,NVSDK_NGX_Handle**h){return preview_call(original_create,c,f,p,h);},
        [](ID3D11DeviceContext*c,const NVSDK_NGX_Handle*h,const NVSDK_NGX_Parameter*p,PFN_NVSDK_NGX_ProgressCallback f){return preview_call(original_evaluate,c,h,p,f);},
        [](NVSDK_NGX_Handle*h){return preview_call(original_release,h);}});
    auto s = status_snapshot();
    s.native_dlss_hooks = true;
    s.dlss_startup = "DLSS hooks installed";
    s.conflict = false;
    s.phase = "Native DLSS adapter";
    s.message = "DLSS interception ready; enable native DLSS in FFXIV";
    update_status(s);
    ffxiv::request_feature_refresh();
    log_message("Native DLSS hooks installed; native model ownership retained");
}
bool active() {
    return installed;
}
void shutdown() {
    stopping = true;
    for (auto *p : targets)
        MH_DisableHook(p);
    const auto deadline = GetTickCount64() + 1000;
    while (inside.load(std::memory_order_acquire) && GetTickCount64() < deadline)
        Sleep(1);
    if (inside.load(std::memory_order_acquire)) {
        installed = false;
        log_message("Native DLSS hooks disabled; busy trampolines retained until process exit");
        return;
    }
    std::lock_guard lock(mutex);
    for (auto *p : targets)
        MH_RemoveHook(p);
    targets.clear();
    installed = false;
    // Live game-owned handles may still reference their HDR textures.
    {
        fg::diagnostics::Scope phase("shutdown.native_nr");
        native_nr::shutdown();
    }
    mip::detach();
    deringer.reset();
    depth::reset();
    // Both addon code and original runtime remain pinned for process teardown.
}
} // namespace xivrender::native_dlss
