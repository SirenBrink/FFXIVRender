#include "xivrender/nr_presr.hpp"
#include <algorithm>
namespace xivrender::nr {
using Microsoft::WRL::ComPtr;
std::uint64_t PreSr::StorageBytes() const {
    std::uint64_t bytes=transfer.StorageBytes();
    for(auto*t:{clean.Get(),edited.Get()}) if(t){D3D11_TEXTURE2D_DESC d{};t->GetDesc(&d);bytes+=std::uint64_t(d.Width)*d.Height*(d.Format==DXGI_FORMAT_R32G32B32A32_FLOAT?16u:8u);}
    return bytes;
}
void PreSr::Cancel() {
    if (async_pending && active_pipeline)
        active_pipeline->CancelAsync();
    async_pending = false;
    cached_frame = false;
    active_pipeline = nullptr;
    ready = history = false;
    cadence_remaining = 0;
}
void PreSr::Reset() {
    if (async_pending && active_pipeline)
        active_pipeline->CancelAsync();
    async_pending = false;
    cached_frame = false;
    active_pipeline = nullptr;
    cadence_remaining = 0;
    auto previous_device=device;
    const bool allocated=clean!=nullptr;
    ready = history = false; clean.Reset(); edited.Reset(); clean_view.Reset(); edited_view.Reset();
    device.Reset(); transfer.Reset(); staged = {};
    if(allocated && previous_device) {
        ComPtr<ID3D11DeviceContext> context; previous_device->GetImmediateContext(&context);
        // Flush released private objects without clearing the game's state.
        context->Flush();
    }
}
bool PreSr::Generate(ID3D11Device *d, Pipeline &pipeline, const FrameInput &input,
                     const NeuralRenderingSettings &cfg, bool focused, std::string &error) {
    if (async_pending && active_pipeline)
        active_pipeline->CancelAsync();
    async_pending = false;
    cached_frame = false;
    active_pipeline = nullptr;
    ready = false;
    if (!d || !cfg.enabled || !cfg.generate_before_sr_apply_after || !input.images.color) return false;
    if(pipeline.Status().failed && cfg==settings) {
        pipeline.Service(true); Reset(); error=pipeline.Status().message; return false;
    }
    auto f = input.images;
    D3D11_TEXTURE2D_DESC source{}; f.color->GetDesc(&source);
    if (!f.output_width || !f.output_height || source.SampleDesc.Count != 1 || source.ArraySize != 1 ||
        (source.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && source.Format != DXGI_FORMAT_R32G32B32A32_FLOAT) ||
        f.output_x > source.Width || f.output_y > source.Height ||
        f.output_width > source.Width-f.output_x || f.output_height > source.Height-f.output_y) {
        error = "Unsupported PreSR input crop or format; clean native SR retained"; return false;
    }
    const bool continuous = history && input.frame_id == previous_frame + 1 && cfg == settings &&
        input.sr_feature == staged.sr_feature && input.hdr == staged.hdr && !input.reset &&
        f.output_width == staged.images.output_width && f.output_height == staged.images.output_height;
    const bool same_crop = f.output_x == staged.images.output_x && f.output_y == staged.images.output_y &&
        f.depth_x == staged.images.depth_x && f.depth_y == staged.images.depth_y &&
        f.motion_x == staged.images.motion_x && f.motion_y == staged.images.motion_y;
    // Edit Cache fast path in PreSR: skip D3D12 NR submission on intermediate
    // cadence frames and reproject the cached high-res residual after DLSS.
    if (cfg.edit_cadence > 1 && (!cfg.pause_on_focus_loss || focused) && continuous && same_crop &&
        cadence_remaining > 0 && transfer.HasHistory() && device.Get() == d) {
        --cadence_remaining;
        staged = input;
        settings = cfg;
        reset_transfer = false;
        cached_frame = true;
        ready = true;
        previous_frame = input.frame_id;
        previous_jitter_x = f.jitter_x;
        previous_jitter_y = f.jitter_y;
        pipeline.NoteCachedFrame(cfg.edit_cadence, input.frame_id);
        return true;
    }
    D3D11_TEXTURE2D_DESC old{}; if (clean) clean->GetDesc(&old);
    if (device.Get() != d || !clean || old.Width < f.output_width || old.Height < f.output_height || old.Format != source.Format) {
        Reset(); device = d;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=std::max(f.output_width,input.model_reference_width);
        desc.Height=std::max(f.output_height,input.model_reference_height); desc.Format=source.Format;
        desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
        desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        HRESULT hr = d->CreateTexture2D(&desc, nullptr, &clean);
        if (SUCCEEDED(hr)) hr = d->CreateTexture2D(&desc, nullptr, &edited);
        if (SUCCEEDED(hr)) hr = d->CreateShaderResourceView(clean.Get(), nullptr, &clean_view);
        if (SUCCEEDED(hr)) hr = d->CreateShaderResourceView(edited.Get(), nullptr, &edited_view);
        if (FAILED(hr)) {
            Reset();
            settings = cfg;
            error = "PreSR private input allocation failed: " + std::to_string(hr);
            pipeline.Fault(error);
            return false;
        }
    }
    ComPtr<ID3D11DeviceContext> context; d->GetImmediateContext(&context);
    D3D11_BOX box{f.output_x,f.output_y,0,f.output_x+f.output_width,f.output_y+f.output_height,1};
    context->CopySubresourceRegion(clean.Get(),0,0,0,0,f.color,0,&box);
    context->CopyResource(edited.Get(),clean.Get());
    auto work=input;
    work.reset = !continuous || !same_crop;
    reset_transfer = work.reset;
    if (continuous && same_crop && !input.motion_jittered) {
        work.images.motion_jitter_uv_x = (previous_jitter_x - f.jitter_x) / f.output_width;
        work.images.motion_jitter_uv_y = (previous_jitter_y - f.jitter_y) / f.output_height;
    }
    staged=input; settings=cfg;
    work.images.color=edited.Get(); work.images.output_x=work.images.output_y=0;
    work.images.color_jittered=true;
    // Submit NR asynchronously to D3D12 so it overlaps on the GPU while D3D11
    // executes hdr::encode_dlss and native DLSS Super Resolution.
    ready = pipeline.BeginAsync(work, cfg, focused);
    async_pending = ready;
    active_pipeline = ready ? &pipeline : nullptr;
    history = ready;
    previous_frame = input.frame_id;
    previous_jitter_x = f.jitter_x; previous_jitter_y = f.jitter_y;
    if (!ready) {
        cadence_remaining = 0;
        error = pipeline.Status().message;
        if (pipeline.Status().failed) Reset();
    }
    return ready;
}
bool PreSr::Apply(ID3D11Device *d, const FrameInput &output, const NeuralRenderingSettings &cfg, std::string &error) {
    const bool matched = ready && d == device.Get() && cfg == settings && cfg.enabled && cfg.generate_before_sr_apply_after &&
        output.frame_id == staged.frame_id && output.sr_feature == staged.sr_feature && output.hdr == staged.hdr &&
        output.images.guide_width == staged.images.guide_width && output.images.guide_height == staged.images.guide_height;
    ready = false;
    const bool was_cached = cached_frame;
    cached_frame = false;
    if (!matched) {
        if (async_pending && active_pipeline)
            active_pipeline->CancelAsync();
        async_pending = false;
        active_pipeline = nullptr;
        history = false;
        cadence_remaining = 0;
        error = "PreSR has no matching generated edit; clean native SR retained";
        return false;
    }
    if (async_pending && active_pipeline) {
        auto *p = active_pipeline;
        async_pending = false;
        active_pipeline = nullptr;
        if (!p->FinishAsync()) {
            history = false;
            cadence_remaining = 0;
            error = p->Status().message;
            if (p->Status().failed) Reset();
            return false;
        }
    }
    auto target = output.images;
    target.presr_residual = true;
    target.linear_hdr = output.hdr;
    target.temporal_residual = true;
    target.reproject_only = was_cached;
    target.reset_residual = was_cached ? false : reset_transfer;
    target.history_weight = cfg.residual_history;
    // The edit already contains the user's controls; do not apply strengths
    // or foveated mapping a second time. Both references are now linear HDR
    // when HDR is active, not the model's encoded proxy.
    NeuralRenderingSettings neutral;
    neutral.rcas_sharpening = cfg.rcas_sharpening;
    neutral.match_game_tones = cfg.match_game_tones;
    neutral.view_mode = cfg.view_mode;
    const bool applied = transfer.Composite(d, target, staged.images.output_width, staged.images.output_height,
                                            was_cached ? nullptr : clean_view.Get(),
                                            was_cached ? nullptr : edited_view.Get(), error, &neutral);
    if (!applied) {
        history = false;
        cadence_remaining = 0;
    } else if (!was_cached) {
        cadence_remaining = cfg.edit_cadence > 1 ? (cfg.edit_cadence - 1) : 0;
    }
    return applied;
}
}
