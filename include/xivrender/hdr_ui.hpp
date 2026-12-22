// Adapted from the SirenBrink OptiScaler fork, GPL-3.0-or-later.
#pragma once
#include <memory>
#include <cstdint>
#include <d3d11.h>
#include <wrl/client.h>
#include <mutex>
#include <vector>
#include <array>
#include <algorithm>
#include "xivrender/preview.hpp"

// Accumulate native UI transmittance, including atlas-backed panels behind
// rendered previews. RGB remains in the native SDR chain; this mask only tells
// HDR composition how much of the original world can pass through the UI.
namespace xivrender::hdr::ui {
using Microsoft::WRL::ComPtr;
inline constexpr GUID tag{0x69ac2fe2, 0x65cf, 0x4290, {0x87, 0x26, 0x31, 0x0b, 0x0c, 0x54, 0x12, 0x92}};
inline bool Tag(ID3D11PixelShader *shader, UINT crc) {
    switch (crc) {
    // Native CharaView display pass (equipment/inspect), also used by the
    // preview replacement path. Its opaque draw must block world HDR just
    // like an opaque atlas-backed portrait. Replay its native blend/clip
    // contract rather than forcing texture alpha or all UI to opaque.
    case 2067850010u:
    case 3865947726u:
    case 2966694105u:
    case 3759127293u:
    case 1898885941u:
    case 4076256744u:
    case 3915247300u:
    case 1823062889u: {
        UINT value = 1;
        return SUCCEEDED(shader->SetPrivateData(tag, sizeof(value), &value));
    }
    }
    return false;
}
struct Slot {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> rtv;

    UINT width = 0, height = 0;
    std::uint64_t clear_frame = 0;
    std::uint64_t last_used_frame = 0;
};
struct Data {
    std::mutex mutex;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11BlendState> blend, opaqueBlend;
    struct DepthState {
        ComPtr<ID3D11DepthStencilState> native, readOnly;
    };
    std::vector<DepthState> depthStates;
    std::vector<std::shared_ptr<Slot>> slots;
    std::shared_ptr<Slot> current;
    ID3D11Texture2D *backbuffer = nullptr;
    ID3D11Texture2D *last_ui_target = nullptr;
    std::uint64_t last_ui_frame = 0;
    uint64_t draws = 0;
    bool sealed = false;
    bool paused = false;
    std::uint64_t frame = 1;
};
inline Data &State() {
    static auto *value = new Data;
    return *value;
}
template <class F>
inline void BeforeDraw(ID3D11DeviceContext *c, F &&draw,
                       std::vector<std::shared_ptr<Slot>> *recorded_masks = nullptr) {
    ID3D11Texture2D *known_backbuffer = nullptr;
    ID3D11Texture2D *known_ui_target = nullptr;
    std::uint64_t known_ui_frame = 0;
    std::uint64_t current_frame = 0;
    {
        auto &s = State();
        std::lock_guard lock(s.mutex);
        if ((s.paused || s.sealed) && !recorded_masks)
            return;
        known_backbuffer = s.backbuffer;
        known_ui_target = s.last_ui_target;
        known_ui_frame = s.last_ui_frame;
        current_frame = s.frame;
    }
    ComPtr<ID3D11PixelShader> shader;
    c->PSGetShader(&shader, nullptr, nullptr);
    if (!shader)
        return;
    UINT marked = 0, size = sizeof(marked);
    const bool tagged = SUCCEEDED(shader->GetPrivateData(tag, &size, &marked)) && marked != 0;
    // Fast reject for non-tagged shaders on deferred contexts or when we have
    // no known swapchain backbuffer / UI target to match against.
    if (!tagged && (recorded_masks || (!known_backbuffer && known_ui_frame != current_frame)))
        return;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11DepthStencilView> depth;
    c->OMGetRenderTargets(1, &target, &depth);
    if (!target)
        return;
    ComPtr<ID3D11Resource> resource;
    target->GetResource(&resource);
    ComPtr<ID3D11Texture2D> native;
    if (FAILED(resource.As(&native)))
        return;
    if (!tagged) {
        // Capture third-party ImGui/overlay UI draws (e.g. Dalamud windows)
        // rendered directly onto the swapchain backbuffer so HDR highlights,
        // ReShade gain, and Frame Generation do not bleed through them.
        const bool on_active_ui_target =
            known_ui_frame == current_frame && known_ui_target && native.Get() == known_ui_target;
        const bool target_matches =
            (known_backbuffer && native.Get() == known_backbuffer) || on_active_ui_target;
        if (!target_matches)
            return;
        D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        c->IAGetPrimitiveTopology(&topology);
        if (topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST)
            return;
        ComPtr<ID3D11RasterizerState> rs;
        c->RSGetState(&rs);
        if (!rs)
            return;
        D3D11_RASTERIZER_DESC rsd{};
        rs->GetDesc(&rsd);
        // Before the game's 2D UI pass starts, require ImGui/Dalamud's scissor+cull-none signature.
        // Once tagged UI draws have started on the active UI target, also capture FFXIV's own
        // untagged 2D UI / nameplate draws (which use alpha blending without scissor).
        if (rsd.FillMode != D3D11_FILL_SOLID)
            return;
        if (!on_active_ui_target && (rsd.CullMode != D3D11_CULL_NONE || !rsd.ScissorEnable))
            return;
    }
    std::array<ComPtr<ID3D11ShaderResourceView>, 8> inputs;
    ID3D11ShaderResourceView *rawInputs[8]{};
    c->PSGetShaderResources(0, 8, rawInputs);
    for (UINT i = 0; i < 8; ++i)
        inputs[i].Attach(rawInputs[i]);
    ComPtr<ID3D11Texture2D> source;
    D3D11_TEXTURE2D_DESC sd{};
    for (UINT i = 0; i < 8; ++i)
        if (inputs[i]) {
            resource.Reset();
            inputs[i]->GetResource(&resource);
            ComPtr<ID3D11Texture2D> t;
            if (FAILED(resource.As(&t)))
                continue;
            D3D11_TEXTURE2D_DESC desc{};
            t->GetDesc(&desc);
            if (desc.SampleDesc.Count != 1)
                continue;
            if (!source || UINT64(desc.Width) * desc.Height > UINT64(sd.Width) * sd.Height) {
                source = t;
                sd = desc;
            }
        }
    D3D11_TEXTURE2D_DESC td{};
    native->GetDesc(&td);
    if (td.Width < 640 || td.Height < 360 || td.SampleDesc.Count != 1 || (source && source == native))
        return;
    // Replay BEFORE the native draw, with identical clipping/tests but no
    // depth/stencil writes. The actual native draw then runs exactly once.
    ComPtr<ID3D11DepthStencilState> nativeDepth;
    UINT stencilRef = 0;
    D3D11_DEPTH_STENCIL_DESC dd{};
    if (depth) {
        c->OMGetDepthStencilState(&nativeDepth, &stencilRef);
        if (nativeDepth)
            nativeDepth->GetDesc(&dd);
        else {
            dd.DepthEnable = true;
            dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
            dd.DepthFunc = D3D11_COMPARISON_LESS;
            dd.StencilReadMask = dd.StencilWriteMask = 255;
            dd.FrontFace = dd.BackFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP,
                                          D3D11_COMPARISON_ALWAYS};
        }
        if (!tagged && dd.DepthEnable)
            return;
    }
    ComPtr<ID3D11BlendState> original;
    FLOAT factor[4]{};
    UINT sampleMask = 0;
    c->OMGetBlendState(&original, factor, &sampleMask);
    D3D11_BLEND_DESC bd{};
    if (original)
        original->GetDesc(&bd);
    else
        bd.RenderTarget[0].RenderTargetWriteMask = 15;
    const auto &nativeBlend = bd.RenderTarget[0];
    const bool opaque = !nativeBlend.BlendEnable || (nativeBlend.BlendOp == D3D11_BLEND_OP_ADD &&
                                                     nativeBlend.DestBlend == D3D11_BLEND_ZERO);
    // Non-tagged overlay draws (ImGui/Dalamud) must use standard alpha blending
    // so full-screen opaque post-processing passes are never misclassified.
    if (!tagged && (!original || !nativeBlend.BlendEnable || opaque))
        return;
    auto &s = State();
    if (original &&
        (bd.AlphaToCoverageEnable || (nativeBlend.RenderTargetWriteMask & 7) != 7 ||
         (nativeBlend.BlendEnable && !opaque &&
          (nativeBlend.BlendOp != D3D11_BLEND_OP_ADD ||
           (nativeBlend.SrcBlend != D3D11_BLEND_SRC_ALPHA && nativeBlend.SrcBlend != D3D11_BLEND_ONE) ||
           nativeBlend.DestBlend != D3D11_BLEND_INV_SRC_ALPHA))))
        return;
    ComPtr<ID3D11Predicate> predicate;
    BOOL predicateValue = FALSE;
    c->GetPredication(&predicate, &predicateValue);
    if (predicate)
        return;
    std::array<ComPtr<ID3D11RenderTargetView>, 8> targets;
    ID3D11RenderTargetView *raw[8]{};
    c->OMGetRenderTargets(8, raw, nullptr);
    for (UINT i = 0; i < 8; ++i)
        targets[i].Attach(raw[i]);
    for (UINT i = 1; i < 8; ++i)
        if (raw[i])
            return;
    ComPtr<ID3D11Device> device;
    c->GetDevice(&device);
    std::lock_guard lock(s.mutex);
    if (s.device != device) {
        s.device = device;
        s.blend.Reset();
        s.opaqueBlend.Reset();
        s.depthStates.clear();
        s.current.reset();
        s.slots.clear();
    }
    auto &maskBlend = opaque ? s.opaqueBlend : s.blend;
    if (!maskBlend) {
        D3D11_BLEND_DESC b{};
        auto &r = b.RenderTarget[0];
        r.BlendEnable = true;
        r.SrcBlend = D3D11_BLEND_ZERO;
        r.DestBlend = opaque ? D3D11_BLEND_ZERO : D3D11_BLEND_INV_SRC_ALPHA;
        r.BlendOp = D3D11_BLEND_OP_ADD;
        r.SrcBlendAlpha = D3D11_BLEND_ZERO;
        r.DestBlendAlpha = opaque ? D3D11_BLEND_ZERO : D3D11_BLEND_INV_SRC_ALPHA;
        r.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        r.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(device->CreateBlendState(&b, &maskBlend)))
            return;
    }
    ComPtr<ID3D11DepthStencilState> readOnly;
    if (depth) {
        for (auto &entry : s.depthStates)
            if (entry.native == nativeDepth) {
                readOnly = entry.readOnly;
                break;
            }
        if (!readOnly) {
            if (s.depthStates.size() >= 32)
                return;
            dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
            dd.StencilWriteMask = 0;
            if (FAILED(device->CreateDepthStencilState(&dd, &readOnly)))
                return;
            s.depthStates.push_back({nativeDepth, readOnly});
        }
    }
    std::shared_ptr<Slot> selected;
    for (auto &slot : s.slots)
        if (slot->width == td.Width && slot->height == td.Height) {
            selected = slot;
            break;
        }
    if (!selected) {
        for (auto &slot : s.slots)
            if (slot.use_count() == 1) {
                selected = slot;
                break;
            }
        if (!selected) {
            if (s.slots.size() >= 6)
                return;
            selected = std::make_shared<Slot>();
            s.slots.push_back(selected);
        }
        auto &p = *selected;
        p = Slot{};
        D3D11_TEXTURE2D_DESC d{};
        d.Width = td.Width;
        d.Height = td.Height;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_R8_UNORM;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&d, nullptr, &p.texture)) ||
            FAILED(device->CreateRenderTargetView(p.texture.Get(), nullptr, &p.rtv)))
            return;
        p.width = d.Width;
        p.height = d.Height;
    }
    auto &p = *selected;
    p.last_used_frame = s.frame;
    if (recorded_masks) {
        if (std::find(recorded_masks->begin(), recorded_masks->end(), selected) == recorded_masks->end())
            recorded_masks->push_back(selected);
    } else {
        if (p.clear_frame != s.frame) {
            const FLOAT clear[]{1, 1, 1, 1};
            c->ClearRenderTargetView(p.rtv.Get(), clear);
            p.clear_frame = s.frame;
        }
        if (!s.current ||
            std::uint64_t(p.width) * p.height >= std::uint64_t(s.current->width) * s.current->height)
            s.current = selected;
        if (tagged) {
            s.last_ui_target = native.Get();
            s.last_ui_frame = s.frame;
        }
    }
    c->OMSetRenderTargets(1, p.rtv.GetAddressOf(), depth.Get());
    c->OMSetBlendState(maskBlend.Get(), factor, sampleMask);
    if (depth)
        c->OMSetDepthStencilState(readOnly.Get(), stencilRef);
    draw();
    c->OMSetRenderTargets(8, raw, depth.Get());
    c->OMSetBlendState(original.Get(), factor, sampleMask);
    if (depth)
        c->OMSetDepthStencilState(nativeDepth.Get(), stencilRef);
    ++s.draws;
}
template<class F> inline void DrawWithPreview(ID3D11DeviceContext *c,F&& draw,
                                             std::vector<std::shared_ptr<Slot>> *recorded_masks=nullptr){
    // Preview replacement binds its composed texture only for this callback.
    // Capture coverage there too, so native and upscaled/de-jittered alpha
    // cannot disagree. Atlas UI without a replacement follows the same path.
    preview::draw(c,[&]{BeforeDraw(c,draw,recorded_masks);draw();});
}
inline void BeforeExecute(ID3D11DeviceContext *context, const std::vector<std::shared_ptr<Slot>> &masks) {
    auto &s = State();
    std::lock_guard lock(s.mutex);
    for (const auto &mask : masks) {
        mask->last_used_frame = s.frame;
        if (mask->clear_frame != s.frame) {
            const FLOAT clear[]{1, 1, 1, 1};
            context->ClearRenderTargetView(mask->rtv.Get(), clear);
            mask->clear_frame = s.frame;
        }
        if (!s.current ||
            std::uint64_t(mask->width) * mask->height >= std::uint64_t(s.current->width) * s.current->height)
            s.current = mask;
    }
}
// A pre-rendered video covers the screen: UI drawn before it is hidden, so the
// mask starts over and only UI drawn on top (subtitles) stays protected.
inline void Uncover(ID3D11DeviceContext *c, std::vector<std::shared_ptr<Slot>> *recorded_masks) {
    auto &s = State();
    std::lock_guard lock(s.mutex);
    for (auto &slot : s.slots) {
        if (!slot->rtv || (recorded_masks ? slot->last_used_frame + 1 < s.frame : slot->clear_frame != s.frame))
            continue;
        const FLOAT clear[]{1, 1, 1, 1};
        c->ClearRenderTargetView(slot->rtv.Get(), clear);
        if (recorded_masks &&
            std::find(recorded_masks->begin(), recorded_masks->end(), slot) == recorded_masks->end())
            recorded_masks->push_back(slot);
    }
}
inline bool HasDrawsThisFrame(UINT width, UINT height) {
    auto &s = State();
    std::lock_guard lock(s.mutex);
    return s.current != nullptr && s.current->width == width && s.current->height == height;
}
inline Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> Mask(ID3D11Device *device, UINT width, UINT height) {
    auto &s = State();
    std::lock_guard lock(s.mutex);
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    if (s.current && s.current->width == width && s.current->height == height)
        device->CreateShaderResourceView(s.current->texture.Get(), nullptr, &view);
    return view;
}
// Marks the whole picture as UI, for frame generation while a video is shown:
// motion and depth belong to the hidden 3D world. Reads outside this single
// black texel return 0 as well.
inline Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> Covered(ID3D11Device *device) {
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = d.Height = d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
    d.Format = DXGI_FORMAT_R8_UNORM;
    d.Usage = D3D11_USAGE_IMMUTABLE;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const std::uint8_t zero = 0;
    const D3D11_SUBRESOURCE_DATA data{&zero, 1, 0};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    if (SUCCEEDED(device->CreateTexture2D(&d, &data, &texture)))
        device->CreateShaderResourceView(texture.Get(), nullptr, &view);
    return view;
}
inline void RegisterBackbuffer(ID3D11Texture2D *texture) {
    auto &s = State();
    std::lock_guard lock(s.mutex);
    s.backbuffer = texture;
}
inline void SetPaused(bool pause) {
    auto &s = State();
    std::lock_guard lock(s.mutex);
    s.paused = pause;
}
inline void SealFrame() {
    auto &s = State();
    std::lock_guard lock(s.mutex);
    s.sealed = true;
}
inline void EndFrame(bool trim_aggressively = false) {
    auto &s = State();
    std::lock_guard lock(s.mutex);
    s.current.reset();
    s.last_ui_target = nullptr;
    s.sealed = false;
    s.paused = false;
    ++s.frame;
    // Retain masks referenced by deferred command lists. Under VRAM pressure,
    // reclaim unreferenced mask slots much sooner (16 frames vs. 120 frames).
    const std::uint64_t max_idle = trim_aggressively ? 16u : 120u;
    std::erase_if(s.slots, [&](const auto &slot) {
        return slot.use_count() == 1 && s.frame - slot->last_used_frame > max_idle;
    });
}
inline void Reset() {
    auto &s = State();
    std::lock_guard lock(s.mutex);
    s.current.reset();
    s.backbuffer = nullptr;
    s.last_ui_target = nullptr;
    s.last_ui_frame = 0;
    s.slots.clear();
    s.depthStates.clear();
    s.blend.Reset();
    s.opaqueBlend.Reset();
    s.device.Reset();
    s.sealed = false;
    s.paused = false;
}
} // namespace xivrender::hdr::ui
