// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from OptiScaler misc/FfxivReShadeDepth.cpp (SirenBrink fork).
#include <xivrender/depth.hpp>
#include <xivrender/app.hpp>
#include <xivrender/lightwarden_compat.hpp>
#include <xivrender/depth_effect_cache.hpp>
#include <xivrender/guide_motion.hpp>
#include <xivrender/rtgi_scale.hpp>

#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xivrender::depth {
namespace {
namespace api = reshade::api;
using Microsoft::WRL::ComPtr;

struct Binding {
    api::resource_view linear{}, srgb{};
    ComPtr<ID3D11ShaderResourceView> keep_linear, keep_srgb, keep_capture, keep_motion;
    std::vector<std::pair<api::effect_uniform_variable, bool>> ready;
    bool active = false;
    bool motion_bound = false;
};
struct Data {
    std::recursive_mutex mutex;
    CaptureImage image;
    guides::MotionImage motion;
    bool motion_ready=false;
    bool guide_consumer=false;
    float motion_jitter[2]{};
    std::uint64_t motion_captures=0;
    rtgi::Resolution resolution;
    std::unordered_map<api::effect_runtime *,rtgi::Synchronizer> scales;
    std::string scale_message;
    ComPtr<ID3D11Device> native_device;
    std::unordered_map<api::effect_runtime *, Binding> bindings;
    std::unordered_map<api::effect_runtime *,
                       EffectMetadata<api::effect_texture_variable, api::effect_uniform_variable>>
        effects;
    unsigned out_width = 0, out_height = 0;
    ULONGLONG produced = 0;
    bool consumer = false, output_sized_consumer=false;
    std::string message = "Waiting for scene depth";
};
Data &state() {
    static auto *value = new Data;
    return *value;
}

void restore(api::effect_runtime *runtime, Binding &binding) {
    if (!binding.active && !binding.motion_bound)
        return;
    if (binding.motion_bound) {
        runtime->update_texture_bindings("XIVRENDER_MOTION", {}, {});
        binding.motion_bound = false;
        binding.keep_motion.Reset();
    }
    if (binding.active) {
        runtime->update_texture_bindings("DEPTH", binding.linear, binding.srgb);
        for (const auto &[variable, value] : binding.ready)
            runtime->set_uniform_value_bool(variable, &value, 1);
    }
    binding = Binding{};
}

} // namespace

void capture_motion(const nr::FrameInput &frame) {
    auto &data=state();std::lock_guard lock(data.mutex);
    data.motion_ready=false;
    for (const auto &[rt, b] : data.bindings) {
        (void)rt;
        if (b.motion_bound) return; // Defer reset/realloc while ReShade holds the SRV.
    }
    if(!settings_snapshot().reshade.native_guides || !data.guide_consumer){data.motion.Reset();return;}
    if(data.native_device) data.motion_ready=data.motion.Capture(data.native_device.Get(),frame);
    if(data.motion_ready) {
        ++data.motion_captures;
        data.motion_jitter[0]=frame.images.jitter_x/frame.images.guide_width;
        data.motion_jitter[1]=frame.images.jitter_y/frame.images.guide_height;
    }
}
void finish_frame(api::effect_runtime *runtime) {
    if(!runtime || runtime->get_device()->get_api()!=api::device_api::d3d11) return;
    auto &data=state();std::lock_guard lock(data.mutex);
    uint32_t w=0,h=0;runtime->get_screenshot_width_and_height(&w,&h);
    if(w==data.resolution.output_width && h==data.resolution.output_height) {
        const auto cfg=settings_snapshot();
        auto &scale=data.scales[runtime];
        scale.tick(runtime,data.resolution,GetTickCount64(),cfg.reshade.automatic_rtgi_scale,cfg.reshade.automatic_depth);
        data.scale_message=scale.status;
    }
    if(w==data.out_width && h==data.out_height) {data.motion_ready=false;data.produced=0;}
    if(!runtime->get_effects_state()){
        runtime->update_texture_bindings("XIVRENDER_MOTION",{},{});
        data.guide_consumer=false;data.motion.Reset();
    }
}
void observe_resolution(unsigned width,unsigned height,unsigned output_width,unsigned output_height,bool dynamic) {
    auto &data=state();std::lock_guard lock(data.mutex);
    data.resolution={width,height,output_width,output_height,dynamic,GetTickCount64()};
}

void capture(ID3D11DeviceContext *context, ID3D11Texture2D *source, unsigned width, unsigned height,
             unsigned x, unsigned y, unsigned outputWidth, unsigned outputHeight, bool variable_resolution) {
    auto &data = state();
    std::lock_guard lock(data.mutex);
    data.produced = 0;
    if (!settings_snapshot().reshade.automatic_depth) {
        data.message = "Automatic ReShade depth disabled";
        return;
    }
    if (!context || !source || !outputWidth || !outputHeight ||
        context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        data.message = "Scene depth unavailable; generic depth retained";
        return;
    }
    data.out_width = outputWidth;
    data.out_height = outputHeight;
    // A concurrent/interleaved effect group still owns this image. Do not
    // overwrite it or allocate another full-size image until the group ends.
    for (const auto &[runtime, binding] : data.bindings) {
        (void)runtime;
        if (binding.active) {
            data.message = "Scene depth capture deferred until effects finish";
            return;
        }
    }
    if (!data.consumer || !data.native_device) {
        data.message = "Waiting for a ReShade depth consumer";
        return;
    }
    // Native device identity comes from the supported ReShade runtime API.
    // Resource GetDevice may have been redirected to ReShade's proxy.
    if (!data.image.Capture(source, width, height, x, y, outputWidth, outputHeight, data.native_device.Get(),
                            variable_resolution || data.output_sized_consumer)) {
        data.message = "Scene depth capture unavailable; generic depth retained";
        return;
    }
    data.produced = GetTickCount64();
    data.message = "Automatic scene depth: " + std::to_string(width) + "x" + std::to_string(height) + " -> " +
                   std::to_string(data.image.Width()) + "x" + std::to_string(data.image.Height());
}

void initialize_runtime(api::effect_runtime *runtime) {
    if (!runtime || !runtime->get_device() || runtime->get_device()->get_api() != api::device_api::d3d11)
        return;
    auto &data = state();
    std::lock_guard lock(data.mutex);
    uint32_t width = 0, height = 0;
    runtime->get_screenshot_width_and_height(&width, &height);
    if (!data.out_width || (width == data.out_width && height == data.out_height)) {
        data.native_device = reinterpret_cast<ID3D11Device *>(runtime->get_device()->get_native());
        data.consumer = true;
    }
}
void reload_runtime(api::effect_runtime *runtime) {
    auto &data=state();std::lock_guard lock(data.mutex);
    auto scale=data.scales.extract(runtime);
    forget_runtime(runtime);
    initialize_runtime(runtime);
    if(!scale.empty()){scale.mapped().invalidate();data.scales.insert(std::move(scale));}
}
void begin_effects(api::effect_runtime *runtime, api::command_list *, api::resource_view,
                   api::resource_view) {
    if (!runtime || !runtime->get_device() || runtime->get_device()->get_api() != api::device_api::d3d11)
        return;
    auto &data = state();
    std::lock_guard lock(data.mutex);
    const bool automatic=settings_snapshot().reshade.automatic_depth;
    auto &effects = data.effects[runtime];
    effects.load(runtime);
    data.guide_consumer=false;
    if(!effects.guide_uniforms.empty()) {
        const auto technique=runtime->find_technique(nullptr,"XIVRender_Guides");
        data.guide_consumer=technique.handle && runtime->get_technique_state(technique) && runtime->get_effects_state();
    }
    uint32_t motion_width=0,motion_height=0;runtime->get_screenshot_width_and_height(&motion_width,&motion_height);
    const bool guides_enabled=settings_snapshot().reshade.native_guides;
    const bool motion_ready=guides_enabled && data.guide_consumer && automatic && data.motion_ready && data.produced && data.image.View() && !effects.manual &&
        data.native_device.Get()==reinterpret_cast<ID3D11Device*>(runtime->get_device()->get_native()) &&
        data.motion.Width()==motion_width && data.motion.Height()==motion_height;
    for(auto uniform:effects.guide_uniforms) runtime->set_uniform_value_bool(uniform,&motion_ready,1);
    const float jitter[2]{motion_ready?data.motion_jitter[0]:0,motion_ready?data.motion_jitter[1]:0};
    for(auto uniform:effects.guide_jitter_uniforms) runtime->set_uniform_value_float(uniform,jitter,2);
    auto &motion_slot = data.bindings[runtime];
    if (motion_ready) {
        motion_slot.keep_motion = data.motion.View();
        motion_slot.motion_bound = true;
        runtime->update_texture_bindings("XIVRENDER_MOTION", api::resource_view{reinterpret_cast<uint64_t>(data.motion.View())}, {});
    } else if (motion_slot.motion_bound) {
        runtime->update_texture_bindings("XIVRENDER_MOTION", {}, {});
        motion_slot.motion_bound = false;
        motion_slot.keep_motion.Reset();
    }
    if(!guides_enabled || !data.guide_consumer) {
        data.motion_ready=false;
        bool any_motion_bound = false;
        for (const auto &[rt, b] : data.bindings) { (void)rt; if (b.motion_bound) any_motion_bound = true; }
        if (!any_motion_bound) data.motion.Reset();
    }
    // Modern depth consumers may use output-pixel coordinates as well
    // as normalized sampling. Give them an output-sized depth image, even
    // with fixed-ratio DLSS; compact storage is not their full contract.
    if(effects.output_sized && !effects.manual) data.output_sized_consumer=true;
    if(!automatic) return;
    if (lightwarden::present()) {
        if (guides_enabled && data.guide_consumer) {
            const auto native = reinterpret_cast<ID3D11Device *>(runtime->get_device()->get_native());
            data.consumer = true;
            if (!data.out_width || (motion_width == data.out_width && motion_height == data.out_height))
                data.native_device = native;
        }
        data.message = "Deferred to Lightwarden depth (Generic Depth retained)";
        return;
    }
    if (!effects.texture.handle) {
        data.message = "Waiting for a compiled ReShade depth texture";
        return;
    }
    if (effects.manual) {
        data.message = "Manual ReShade depth transform retained";
        return;
    }
    uint32_t width = 0, height = 0;
    runtime->get_screenshot_width_and_height(&width, &height);
    const auto native = reinterpret_cast<ID3D11Device *>(runtime->get_device()->get_native());
    data.consumer = true;
    if (!data.out_width || (width == data.out_width && height == data.out_height))
        data.native_device = native;
    // Both compact fixed-ratio depth and output-sized DRS depth expose the
    // complete active crop through normalized UVs. Match the capture's intended
    // output window, not the depth resource's storage dimensions.
    if (!data.image.View() || data.image.Device() != native || !data.produced || width != data.out_width ||
        height != data.out_height)
        return;
    auto &binding = data.bindings[runtime];
    if (binding.active)
        return;
    runtime->get_texture_binding(effects.texture, &binding.linear, &binding.srgb);
    binding.keep_linear = reinterpret_cast<ID3D11ShaderResourceView *>(binding.linear.handle);
    binding.keep_srgb = reinterpret_cast<ID3D11ShaderResourceView *>(binding.srgb.handle);
    binding.keep_capture = data.image.View();
    const api::resource_view compact{reinterpret_cast<uint64_t>(data.image.View())};
    binding.active = true;
    runtime->update_texture_bindings("DEPTH", compact, compact);
    for (const auto uniform : effects.ready_uniforms) {
        bool previous = false;
        runtime->get_uniform_value_bool(uniform, &previous, 1);
        binding.ready.emplace_back(uniform, previous);
        const bool available = true;
        runtime->set_uniform_value_bool(uniform, &available, 1);
    }
}

void end_effects(api::effect_runtime *runtime, api::command_list *, api::resource_view, api::resource_view) {
    if (!runtime)
        return;
    auto &data = state();
    std::lock_guard lock(data.mutex);
    if (auto found = data.bindings.find(runtime); found != data.bindings.end())
        restore(runtime, found->second);
}

void forget_runtime(api::effect_runtime *runtime) {
    if (!runtime)
        return;
    auto &data = state();
    std::lock_guard lock(data.mutex);
    // ReShade has invalidated handles at reload/destroy time. Never call them.
    data.bindings.erase(runtime);
    data.effects.erase(runtime);
    data.scales.erase(runtime);
    data.output_sized_consumer = false;
    for (const auto &[other, cached] : data.effects)
        if (cached.output_sized && !cached.manual)
            data.output_sized_consumer = true;
    if (data.bindings.empty() && data.effects.empty()) {
        data.motion_ready=false;data.motion.Reset();
        data.guide_consumer=false;
        data.image.Reset();
        data.native_device.Reset();
        data.produced = 0;
        data.out_width = data.out_height = 0;
        data.consumer = false;
        data.message = "Waiting for a ReShade depth consumer";
    }
}

void reset() {
    auto &data = state();
    std::lock_guard lock(data.mutex);
    // Called on the render/lifecycle thread, after runtime-destroy callbacks
    // have removed dead runtimes. Restore any still-valid active effect group.
    for (auto &[runtime, binding] : data.bindings)
        restore(runtime, binding);
    data.bindings.clear();
    data.effects.clear();
    data.scales.clear();data.resolution={};data.scale_message.clear();
    data.image.Reset();
    data.native_device.Reset();
    data.consumer = false;
    data.motion_ready=false;data.motion.Reset();
    data.guide_consumer=false;
    data.produced = 0;
    data.out_width = data.out_height = 0;
    data.output_sized_consumer=false;
    data.message = "Waiting for scene depth";
}

std::string status() {
    auto &data = state();
    std::lock_guard lock(data.mutex);
    return data.message + (data.scale_message.empty()?"":"; "+data.scale_message) + (settings_snapshot().reshade.native_guides ?
        "; native guide captures="+std::to_string(data.motion_captures) : "");
}

} // namespace xivrender::depth
