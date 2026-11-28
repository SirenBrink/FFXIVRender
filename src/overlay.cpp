#include "xivrender/output_limit.hpp"
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>
#include <windows.h>

#include "xivrender/app.hpp"
#include "xivrender/render_status.hpp"
#include "xivrender/local_dlss.hpp"
#include "xivrender/overlay.hpp"
#include "xivrender/native_nr.hpp"
#include "xivrender/hdr.hpp"
#include "xivrender/screenshots.hpp"
#include "xivrender/preview.hpp"
#include "xivrender/preview_effects.hpp"
#include "xivrender/frame_generation.hpp"
#include "xivrender/fg_diagnostics.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace xivrender {
namespace {

void tooltip(const char *text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

bool nr_slider(const char *label, float &value, float low, float high, const char *format = "%.2f") {
    return ImGui::SliderFloat(label, &value, low, high, format, ImGuiSliderFlags_AlwaysClamp);
}
bool nr_profile(NrPassProfile &p) {
    bool changed = false;
    const char *styles[]{"Standard", "Natural", "Cinematic"};
    int style = int(p.style);
    if (ImGui::Combo("Appearance profile", &style, styles, IM_ARRAYSIZE(styles))) {
        p.style = unsigned(style);
        changed = true;
    }
    changed |= nr_slider("Intensity", p.intensity, 0, 2);
    changed |= nr_slider("Local structure", p.structure, 0, 2);
    changed |= nr_slider("Local tone", p.tone, 0, 2);
    changed |= nr_slider("Skin structure", p.skin, -1, 2);
    tooltip("-1 uses the model's default skin structure.");
    changed |= ImGui::Checkbox("Automatic skin mask", &p.auto_mask);
    const char *presets[]{"Default", "Preset 1", "Preset 2", "Preset 3"};
    int preset = int(p.preset);
    if (ImGui::Combo("Model preset hint", &preset, presets, IM_ARRAYSIZE(presets))) {
        p.preset = unsigned(preset);
        changed = true;
    }
    tooltip("Passes the preset hint to the selected NR runtime. Its visual effect depends on that runtime "
            "and is unverified. Use Appearance profile for style selection.");
    return changed;
}
bool nr_shortcut(Settings &s) {
    if (!ImGui::TreeNode("NR toggle shortcut"))
        return false;
    struct Key { unsigned code; std::string name; };
    static const std::vector<Key> keys = [] {
        std::vector<Key> list{{0, "Unbound"}};
        for (unsigned i = 0; i < 24; ++i)
            list.push_back({VK_F1 + i, "F" + std::to_string(i + 1)});
        for (unsigned c = 'A'; c <= 'Z'; ++c) list.push_back({c, std::string(1, char(c))});
        for (unsigned c = '0'; c <= '9'; ++c) list.push_back({c, std::string(1, char(c))});
        for (unsigned i = 0; i < 10; ++i) list.push_back({VK_NUMPAD0 + i, "Numpad " + std::to_string(i)});
        list.insert(list.end(), {{VK_INSERT, "Insert"}, {VK_DELETE, "Delete"}, {VK_HOME, "Home"},
                                 {VK_END, "End"}, {VK_PRIOR, "Page Up"}, {VK_NEXT, "Page Down"},
                                 {VK_PAUSE, "Pause"}, {VK_SCROLL, "Scroll Lock"}});
        return list;
    }();
    bool changed = false;
    const auto it = std::find_if(keys.begin(), keys.end(), [&](const Key &k) { return k.code == s.nr_toggle_key; });
    if (ImGui::BeginCombo("Toggle key", it == keys.end() ? "Custom" : it->name.c_str())) {
        for (const auto &key : keys)
            if (ImGui::Selectable(key.name.c_str(), key.code == s.nr_toggle_key)) {
                s.nr_toggle_key = key.code;
                changed = true;
            }
        ImGui::EndCombo();
    }
    ImGui::BeginDisabled(!s.nr_toggle_key);
    changed |= ImGui::CheckboxFlags("Ctrl", &s.nr_toggle_modifiers, 1u);
    ImGui::SameLine();
    changed |= ImGui::CheckboxFlags("Shift", &s.nr_toggle_modifiers, 2u);
    ImGui::SameLine();
    changed |= ImGui::CheckboxFlags("Alt", &s.nr_toggle_modifiers, 4u);
    ImGui::EndDisabled();
    ImGui::TreePop();
    return changed;
}

bool nr_controls(NeuralRenderingSettings &s) {
    bool changed = false;
    float passes = float(s.passes);
    if (nr_slider("NR passes", passes, 1, 8, "%.0f")) {
        s.passes = unsigned(passes + .5f);
        changed = true;
    }
    tooltip("Each pass has independent temporal history and uses additional GPU work and model memory. Start "
            "with two passes at a reduced model resolution.");
    ImGui::BeginDisabled(s.passes < 2);
    changed |= nr_slider("Multipass feedback", s.feedback, 0, 1, "%.3f");
    tooltip("How much of the previous pass reaches the next. 1 uses the full result; 0 runs each pass from "
            "the clean image. No frames are skipped.");
    ImGui::EndDisabled();
    for (unsigned i = 0; i < s.passes; ++i) {
        ImGui::PushID(int(i));
        const auto name = "Pass " + std::to_string(i + 1);
        if (ImGui::TreeNodeEx(name.c_str(), i == 0 ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
            if (!i)
                changed |= nr_profile(s.profile);
            else {
                auto &pass = s.later_passes[i - 1];
                if (ImGui::Checkbox("Inherit pass 1 (local tone = 0)", &pass.inherit)) {
                    if (!pass.inherit) {
                        pass.profile = s.profile;
                        pass.profile.tone = 0;
                    }
                    changed = true;
                }
                ImGui::BeginDisabled(pass.inherit);
                if (pass.inherit) {
                    auto inherited = nr_pass_profile(s, i);
                    nr_profile(inherited);
                } else
                    changed |= nr_profile(pass.profile);
                ImGui::EndDisabled();
            }
            if (ImGui::SmallButton("Reset pass")) {
                if (!i)
                    s.profile = {};
                else
                    s.later_passes[i - 1] = {};
                changed = true;
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (ImGui::TreeNode("Effect strength and colour")) {
        changed |= ImGui::Checkbox("Show NR effect", &s.apply_model);
        tooltip("Hide the correction for comparison. The model continues running; disable NR to stop its GPU "
                "cost.");
        changed |= nr_slider("Detail strength", s.detail_strength, 0, 2);
        changed |= nr_slider("Colour strength", s.colour_strength, 0, 4);
        tooltip("Scales the colour component of the NR correction. 0 retains the source chroma; 1 applies "
                "the full correction.");
        changed |= ImGui::Checkbox("Separate skin and environment", &s.separate_skin);
        tooltip("Approximate colour-based skin selection. Warm materials can also be selected.");
        ImGui::BeginDisabled(!s.separate_skin);
        changed |= ImGui::Checkbox("Allow skin colour changes", &s.skin_colour);
        changed |= nr_slider("Skin detail", s.skin_detail, 0, 1);
        changed |= nr_slider("Skin colour", s.skin_colour_strength, 0, 1);
        changed |= nr_slider("Environment detail", s.environment_detail, 0, 1);
        changed |= nr_slider("Environment colour", s.environment_colour, 0, 1);
        ImGui::EndDisabled();
        if (ImGui::SmallButton("Reset effect strength")) {
            s.apply_model = true;
            s.detail_strength = s.colour_strength = 1;
            s.separate_skin = false;
            s.skin_colour = true;
            s.skin_detail = s.skin_colour_strength = s.environment_detail = s.environment_colour = 1;
            changed = true;
        }
        ImGui::TreePop();
    }
    changed |= ImGui::Checkbox("Foveated NR / peripheral compression", &s.foveated);
    tooltip("Preserves central pixel density while reducing the NR grid at the edges. Color, depth, motion "
            "and residual composition use the same transform. The original DLSS image remains intact.");
    if (s.foveated) {
        if (nr_slider("Central region", s.central_fraction, .1f, .95f)) {
            s.work_fraction = std::max(s.work_fraction, s.central_fraction + .01f);
            changed = true;
        }
        changed |= nr_slider("Peripheral work fraction", s.work_fraction, s.central_fraction + .01f, 1.f);
        ImGui::TextDisabled("NR grid: %.1f%% of uniform pixels", s.work_fraction * s.work_fraction * 100);
    }
    int reuse_interval=int(s.bottleneck_interval);
    if(ImGui::SliderInt("NR bottleneck interval",&reuse_interval,1,4)) { s.bottleneck_interval=unsigned(reuse_interval); changed=true; }
    tooltip("1 computes every frame. 2 to 4 set the maximum refresh interval. On the verified 310.9.16 runtime, each pass recomputes while coarse features are changing.");
    changed |= ImGui::Checkbox("Reuse first NR pass only",&s.first_pass_reuse_only);
    ImGui::TextWrapped(
        "Tuning applies while dragging. Changing the pass count or model dimensions reloads NR after the value settles.");
    return changed;
}

bool hdr_controls(Settings &s) {
    bool changed = false;
    ImGui::SeparatorText("RenoDX scene HDR");
    if (ImGui::Checkbox("Enable scene HDR", &s.hdr.enabled)) {
        if (s.hdr.enabled) {
            s.dlss.hdr_input = true;
            s.nr.hdr_input = true;
        }
        changed = true;
    }
    tooltip("Uses the game's original extended scene lighting through RenoDX FFXIV shaders. Saves an "
            "SDR-compatible layer for existing ReShade effects. Enable Windows HDR before launching.");
    changed |= ImGui::Checkbox("Use display HDR format and peak brightness", &s.hdr.automatic_display);
    tooltip("Follows the monitor containing the game window. Links above 10 bpc use 16-bit scRGB when the frame generation provider supports it. Turn off to restore manual settings.");
    if (s.hdr.automatic_display) {
        ImGui::TextWrapped("%s", hdr::display_status().c_str());
    } else {
        const char *formats[]{"HDR10 / 10-bit PQ", "16-bit floating point / scRGB"};
        int output = s.hdr.output == HdrOutput::ScRgb16Float ? 1 : 0;
        if (ImGui::Combo("HDR output", &output, formats, IM_ARRAYSIZE(formats))) {
            s.hdr.output = output ? HdrOutput::ScRgb16Float : HdrOutput::Pq10;
            changed = true;
        }
        tooltip("Applies at the next presentation boundary. 16-bit scRGB supports ordinary presentation and FSR FG. DLSS-G and "
                "XeFG integrations require 10-bit HDR10/PQ, while scene processing can remain FP16.");
    }
    ImGui::TextWrapped("%s", hdr::status().c_str());
    if (hdr::display_settings(s).enabled != hdr::active()) {
        ImGui::TextWrapped("Output change is pending. If it cannot be applied, the previous output is retained; check the presentation status.");
    }
    const auto slider = [&](const char *label, float &v, float low, float high, float fallback,
                            const char *format) {
        ImGui::PushID(label);
        bool edit = ImGui::SliderFloat(label, &v, low, high, format, ImGuiSliderFlags_AlwaysClamp);
        if (&v == &s.hdr.peak_nits)
            tooltip("Sets the output range for scene highlights above paper white. Compare a bright light or reflection while dragging. Use Paper white for HUD brightness.");
        if (&v == &s.hdr.paper_white_nits)
            tooltip("Sets diffuse white and HUD brightness. The default is 203 nits. Leave room above it for bright scene highlights.");
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset")) {
            v = fallback;
            edit = true;
        }
        ImGui::PopID();
        return edit;
    };
    if (!s.hdr.automatic_display)
        changed |= slider("Peak brightness", s.hdr.peak_nits, std::max(203.f, s.hdr.paper_white_nits), 4000, 1000,
                          "%.0f nits");
    changed |= slider("Paper white", s.hdr.paper_white_nits, 48, std::min(1000.f, s.hdr.peak_nits), 203,
                      "%.0f nits");
    changed |= slider("Black level", s.hdr.black_nits, 0, 1, 0, "%.3f nits");
    changed |= slider("HDR saturation", s.hdr.saturation, 0, 2, 1, "%.2f");
    changed |= slider("HDR vibrance", s.hdr.vibrance, -1, 1, 0, "%.2f");
    changed |= slider("HDR contrast", s.hdr.contrast, .5f, 1.5f, 1, "%.2f");
    changed |= ImGui::Checkbox("RenoDX FFXIV scene grade", &s.hdr.renodx_grade);
    changed |= ImGui::Checkbox("Preserve HDR highlights through ReShade", &s.hdr.preserve_reshade_highlights);
    tooltip("ReShade effects receive bounded SDR. Their measured colour edits are carried onto retained HDR "
            "scene highlights.");
    changed |= ImGui::Checkbox("Use scene HDR range for NR", &s.nr.hdr_input);
    tooltip("Offers the extended scene range to NR through a bounded reversible proxy. Off uses a clipped "
            "SDR model input while preserving the clean HDR scene. Applies live and resets NR history.");
    ImGui::TextDisabled(
        "HDR DLSS uses the native model with linear scene input and separate output/history.");
    changed |= ImGui::Checkbox("HDR copy of ReShade screenshots", &s.hdr.screenshot_enabled);
    tooltip("Use ReShade's configured screenshot key. Saves an additional -HDR.png in ReShade's screenshot "
            "folder, including effects and UI from that real HDR frame. No separate hotkey.");
    int profile=int(s.hdr.screenshot_profile);
    if(ImGui::Combo("HDR screenshot colour profile", &profile,"Standard PQ (cICP)\0ICC PQ compatibility\0")) {
        s.hdr.screenshot_profile=ScreenshotProfile(profile);changed=true;
    }
    ImGui::TextWrapped("%s",screenshots::status().c_str());
    return changed;
}


} // namespace

void draw_overlay(reshade::api::effect_runtime *runtime) {
    if(preview::effects::private_call())return;
    (void)runtime;
    auto settings = settings_snapshot();
    const auto status = status_snapshot();
    static std::string save_message;
    bool changed = false;

    ImGui::TextUnformatted("XIVRender 0.4.62");
    if (!status.evaluations)
        ImGui::TextWrapped("Enable DLSS in FFXIV's graphics settings to use these controls.");
    ImGui::TextWrapped("%s", rendering_status::dlss(status, GetTickCount64()).c_str());
    if (!status.dlss_frame.empty()) ImGui::TextWrapped("%s", status.dlss_frame.c_str());
    if (!status.message.empty())
        ImGui::TextWrapped("%s", status.message.c_str());
    ImGui::SeparatorText("DLSS resolution");
    if (status.evaluated_resolution) {
        ImGui::Text("Input:  %u x %u", status.render_width, status.render_height);
        ImGui::Text("Output: %u x %u", status.output_width, status.output_height);
        ImGui::TextDisabled("Last successful DLSS frame");
    } else {
        ImGui::TextDisabled("Input:  Waiting for DLSS");
        ImGui::TextDisabled("Output: Waiting for DLSS");
    }

    ImGui::Separator();
    ImGui::BeginDisabled(status.conflict);
    changed |= ImGui::Checkbox("Enable DLSS controls", &settings.dlss.enabled);
    tooltip("Apply XIVRender's quality, model and texture-detail choices. FFXIV still owns the game's DLSS "
            "graphics option. Frame generation, latency reduction, NR and ReShade depth work independently "
            "when these controls are off.");
    ImGui::BeginDisabled(!settings.dlss.enabled || !status.native_dlss_hooks);

    const char *quality_names[] = {"Native / DLAA", "Ultra Quality", "Quality",
                                   "Balanced",      "Performance",   "Ultra Performance", "Game / native DRS"};
    int quality = std::clamp(static_cast<int>(settings.dlss.quality), 0, 6);
    ImGui::BeginDisabled(!status.native_quality);
    if (ImGui::Combo("Quality", &quality, quality_names, IM_ARRAYSIZE(quality_names))) {
        settings.dlss.quality = static_cast<DlssQuality>(quality);
        changed = true;
    }
    tooltip(status.native_quality
                ? "Changes resolution live. Game / native DRS preserves FFXIV's size ranges and raster jitter; model selection remains independent."
                : "Live quality control is waiting for this game version to be recognized.");
    ImGui::EndDisabled();

    const char *preset_names[] = {"Automatic", "Preset A", "Preset B", "Preset C", "Preset D",
                                  "Preset E",  "Preset F", "Preset G", "Preset H", "Preset I",
                                  "Preset J",  "Preset K", "Preset L", "Preset M"};
    int preset = std::clamp(static_cast<int>(settings.dlss.model_preset), 0, 13);
    if (ImGui::Combo("Model preset", &preset, preset_names, IM_ARRAYSIZE(preset_names))) {
        settings.dlss.model_preset = static_cast<DlssModelPreset>(preset);
        changed = true;
    }
    tooltip("Recreates native DLSS with the requested model, without changing quality. "
            "Availability depends on the installed NVIDIA DLSS runtime.");
    if (status.native_dlss_hooks && settings.dlss.enabled &&
        status.last_created_model != int(settings.dlss.model_preset))
        ImGui::TextDisabled("Model change pending a new native DLSS feature.");
    changed |= ImGui::Checkbox("Automatic texture detail", &settings.dlss.automatic_mip_bias);
    tooltip("Updates texture mip bias when the actual render resolution changes.");
    ImGui::EndDisabled();
    ImGui::EndDisabled();

    if (status.render_width && status.render_height && status.display_width && status.display_height) {
        if (settings.dlss.automatic_mip_bias)
            ImGui::Text("Texture bias: %.5f", status.mip_bias);
        if (status.jitter_phases)
            ImGui::Text("Jitter phase target: %u", status.jitter_phases);
    } else
        ImGui::TextDisabled("Render resolution has not been measured yet.");

    ImGui::SeparatorText("Character preview DLSS");
    changed |= ImGui::Checkbox("Enable character preview DLSS", &settings.preview.dlss);
    tooltip("Upscale character previews and portraits with separate DLSS histories. Turn off to use the game's native previews and retire preview DLSS resources. Main-scene DLSS is independent.");
    ImGui::BeginDisabled(!settings.preview.dlss);
    int preview_instances=int(settings.preview.nr_instance_limit);
    if(ImGui::SliderInt("Maximum preview DLSS instances", &preview_instances,1,4)) {
        settings.preview.nr_instance_limit=unsigned(preview_instances);changed=true;
    }
    tooltip("Limits preview DLSS instances only; the main scene is not included. One uses the least memory. Extra views use native rendering when the limit or memory budget is reached. Lowering the limit retires excess instances safely.");
    changed |= ImGui::Checkbox("ReShade effects inside previews and portraits", &settings.preview.effects);
    tooltip("Uses the active preset with separate preview guides and history. Only character textures are processed; surrounding HUD is untouched. Requires preview DLSS and uses additional memory. Preview NR is never used.");
    ImGui::EndDisabled();
    ImGui::TextWrapped("%s",preview::status().c_str());

    ImGui::SeparatorText("Frame Generation");
    const auto fg_state = fg::status();
    changed |= ImGui::Checkbox("Enable frame generation", &settings.fg.enabled);
    const char *fg_names[]{"Off", "NVIDIA DLSS-G", "Intel XeFG", "AMD FSR FG"};
    int fg_backend = std::clamp(int(settings.fg.backend), 0, 3);
    if (ImGui::Combo("Frame generation provider", &fg_backend, fg_names, IM_ARRAYSIZE(fg_names))) {
        settings.fg.backend = static_cast<FrameGeneration>(fg_backend);
        settings.fg.factor = std::min(settings.fg.factor, fg_backend == 3 ? (settings.fg.fsr_mfg ? 6u : 2u) : 6u);
        changed = true;
    }
    float output_limit=settings.fg.max_output_fps;
    if(ImGui::SliderFloat("Max output FPS",&output_limit,0,500,output_limit>0?"%.1f FPS":"Unlimited")){
        settings.fg.max_output_fps=output_limit>0?std::max(30.f,output_limit):0;changed=true;
    }
    tooltip("Caps the final output including generated frames. Zero is unlimited. Dynamic frame generation has a separate target.");
    if(ImGui::Button("Auto VRR limit")){
        const auto display=fg::display_timing();const auto limit=fg::vrr_output_cap(display.refresh_hz);
        if(limit>0){settings.fg.max_output_fps=limit;settings.fg.vrr_presentation=true;changed=true;}
    }
    tooltip("Reads the game display's refresh rate and leaves 0.3 ms of headroom, as in OptiScaler. Enable VRR in your display and driver; this button does not change them.");
    changed |= ImGui::Checkbox("VRR presentation", &settings.fg.vrr_presentation);
    tooltip("Uses unsynchronised flip presentation when supported in windowed/borderless mode. Your display and driver must have VRR enabled.");
    const char *latency_names[]{"Automatic", "Off", "NVIDIA Reflex", "Intel XeLL", "AMD Anti-Lag 2"};
    int latency = std::clamp(int(settings.fg.latency), 0, 4);
    if (ImGui::Combo("Latency reduction", &latency, latency_names, IM_ARRAYSIZE(latency_names))) {
        settings.fg.latency = static_cast<LatencyReduction>(latency);
        changed = true;
    }
    tooltip("Selects latency reduction separately for FSR and ordinary frames. Automatic uses Reflex. "
            "Availability is checked on the current device; a menu choice does not imply support.");
    changed |= ImGui::Checkbox("Keep latency reduction enabled with FG off", &settings.fg.reflex);
    if (settings.fg.enabled && settings.fg.backend == FrameGeneration::XeFG)
        ImGui::TextWrapped("XeFG requires XeLL. Your latency selection is retained for FSR and FG off.");
    if (settings.fg.enabled && settings.fg.backend == FrameGeneration::DlssG)
        ImGui::TextWrapped("DLSS-G uses its required Reflex integration. Your selection is retained for FSR and FG off.");
    ImGui::TextDisabled("Provider and latency changes apply live once FG presentation has started.");
    if (!fg::output_requested())
        ImGui::TextWrapped("Waiting for the presentation bridge; check the status for initialization errors.");
    if (settings.fg.backend == FrameGeneration::FsrFG) {
        if (ImGui::Checkbox("FSR multi-frame generation (DLSS Enabler)", &settings.fg.fsr_mfg)) {
            if (!settings.fg.fsr_mfg) settings.fg.factor = 2;
            changed = true;
        }
        tooltip("Enables 2X through 6X when supported by DLSS Enabler. Off keeps classic FidelityFX 2X. "
                "The provider is safely recreated when this changes. MFG supports SDR and 10-bit HDR/PQ.");
        if (settings.fg.fsr_mfg && settings.hdr.enabled && settings.hdr.output == HdrOutput::ScRgb16Float)
            ImGui::TextWrapped("FSR MFG needs 10-bit HDR/PQ. Classic FSR 2X also supports scRGB.");
    }
    int fg_limit = settings.fg.backend == FrameGeneration::FsrFG  ? (settings.fg.fsr_mfg ? 6 : 2)
                         : settings.fg.backend == FrameGeneration::XeFG ? (settings.fg.xefg_unlock ? 6 : 2)
                                                                        : 6;
    if(settings.fg.backend==FrameGeneration::FsrFG && settings.fg.fsr_mfg &&
       fg_state.available && fg_state.provider==FrameGeneration::FsrFG && fg_state.maximum>=3)
        fg_limit=std::min(fg_limit,int(fg_state.maximum));
    if(settings.fg.backend==FrameGeneration::DlssG) {
        const char *presets[]{"Automatic","Preset A","Preset B","Preset C"};
        int fg_preset=int(settings.fg.model_preset);
        if(ImGui::Combo("DLSS-G model preset",&fg_preset,presets,4)) { settings.fg.model_preset=FgModelPreset(fg_preset); changed=true; }
        tooltip("Applies at a drained presentation boundary using verified native runtime hooks. Unsupported compatibility runtimes retain their current preset.");
        if(!fg_state.preset_status.empty()) ImGui::TextWrapped("%s",fg_state.preset_status.c_str());
    }
    int fg_factor = std::clamp(int(settings.fg.factor), 2, fg_limit);
    if (ImGui::SliderInt("FG multiplier", &fg_factor, 2, fg_limit, "%dX")) {
        settings.fg.factor = unsigned(fg_factor);
        settings.fg.dynamic = false;
        changed = true;
    }
    tooltip("Choosing a multiplier switches to manual control. Enable Dynamic frame generation to choose the multiplier automatically.");
    if (settings.fg.backend != FrameGeneration::FsrFG || settings.fg.fsr_mfg) {
        changed |= ImGui::Checkbox("Dynamic frame generation", &settings.fg.dynamic);
        tooltip("Automatically adjusts the multiplier to approach the target FPS. The manual slider is used after Dynamic frame generation is turned off.");
        ImGui::BeginDisabled(!settings.fg.dynamic);
        int target = int(settings.fg.target_fps);
        if (ImGui::SliderInt("Target display FPS", &target, 30, 360)) {
            settings.fg.target_fps = unsigned(target);
            changed = true;
        }
        ImGui::EndDisabled();
        ImGui::Text("Multiplier control: %s", settings.fg.dynamic ? "Automatic" : "Manual");
        if (fg_state.available && fg_state.provider == settings.fg.backend)
            ImGui::Text("Active multiplier: %uX", fg_state.factor);
    }
    if (settings.fg.backend == FrameGeneration::XeFG) {
        changed |= ImGui::Checkbox("Enable verified XeFG 6X unlock", &settings.fg.xefg_unlock);
        tooltip("Uses the verified 1.3.1.78 provider and generated-frame pacing. Changes retire and recreate "
                "the provider live.");
    }
    if (settings.fg.enabled && settings.hdr.enabled && settings.hdr.output == HdrOutput::ScRgb16Float &&
        settings.fg.backend != FrameGeneration::FsrFG)
        ImGui::TextWrapped("DLSS-G and XeFG require 10-bit PQ HDR. Select 10-bit HDR, or use FSR "
                           "FG for 16-bit scRGB.");
    ImGui::TextWrapped("%s", fg_state.message.c_str());
    if (!fg_state.transition.empty())
        ImGui::TextWrapped("%s", fg_state.transition.c_str());
    if (!fg_state.last_error.empty())
        ImGui::TextWrapped("Last FG error: %s", fg_state.last_error.c_str());
    if (settings.fg.backend == FrameGeneration::DlssG && !fg_state.compatibility.empty())
        ImGui::TextWrapped("%s", fg_state.compatibility.c_str());
    ImGui::TextUnformatted("HUD isolation: always enabled");
    tooltip("Uses the OptiScaler_Hudless or XIVRender_Hudless marker after scene effects in REST's pre-UI group. "
            "Late Present fallback and deferred captures are rejected. Native scene isolation remains the fallback.");
    ImGui::Text("REST scene captures: %llu", static_cast<unsigned long long>(fg_state.rest_captures));
    if (fg_state.available) {
        if (fg_state.rate_measured) {
            ImGui::Text("Observed output: %.2fX; device limit: %uX", fg_state.observed_ratio,
                        fg_state.maximum);
            ImGui::Text("Real: %.1f FPS; presented: %.1f FPS", fg_state.real_fps, fg_state.displayed_fps);
        } else
            ImGui::Text("Measuring output rate; device limit: %uX", fg_state.maximum);
        ImGui::TextWrapped("Latency: %s", fg_state.latency_name.c_str());
    }

    ImGui::SeparatorText("Neural Rendering");
    const auto nr_status = native_nr::snapshot();
    ImGui::BeginDisabled(status.conflict);
    changed |= ImGui::Checkbox("Enable Neural Rendering", &settings.nr.enabled);
    tooltip("Runs NR over the game scene after native DLSS, before HUD and ReShade effects.");
    changed |= nr_shortcut(settings);
    changed |= ImGui::Checkbox("PreSR: generate NR before DLSS, apply after", &settings.nr.generate_before_sr_apply_after);
    tooltip("Processes a private copy at the native input resolution. Transfers the current-frame NR edit onto clean DLSS detail with matched jitter, preserving HDR and alpha. Model resolution is relative to input size in this mode.");
    changed |= nr_slider("Temporal residual history",settings.nr.residual_history,0,.95f);
    tooltip("Stabilizes only the neural edit using motion, depth and clean-scene history. Zero disables accumulation; higher values trade responsiveness for stability.");
    const char *nr_versions[]{"310.9.16 (compatibility)", "310.8 (compatibility)"};
    int nr_version = settings.nr.runtime_id == "310.8-compat" ? 1 : 0;
    if (ImGui::Combo("NR version", &nr_version, nr_versions, IM_ARRAYSIZE(nr_versions))) {
        settings.nr.runtime_id = nr_version ? "310.8-compat" : "310.9.16-compat";
        changed = true;
    }
    tooltip("Changes live. The previous model retires safely before the selected version loads.");
    float nr_percent = settings.nr.model_scale * 100;
    if (nr_slider("NR model resolution", nr_percent, 25, 200, "%.0f%%")) {
        settings.nr.model_scale = nr_percent / 100;
        changed = true;
    }
    tooltip("Lower values reduce NR cost. The NR change is applied over the original DLSS detail. "
            "Hold Ctrl and click the value to enter an exact percentage.");
    changed |= ImGui::Checkbox("Pause NR while game is unfocused", &settings.nr.pause_on_focus_loss);
    ImGui::TextWrapped("%s", rendering_status::nr(nr_status, settings.nr.enabled).c_str());
    if (!nr_status.active_runtime.empty())
        ImGui::Text("Loaded NR: %s | Model: %u x %u | Passes: %u", nr_status.active_runtime.c_str(), nr_status.width,
                    nr_status.height, nr_status.passes);
    if(nr_status.presr_storage_bytes) ImGui::Text("PreSR private images: %.1f MiB",double(nr_status.presr_storage_bytes)/(1024*1024));
    if (nr_status.failed && ImGui::Button("Retry NR"))
        native_nr::retry();
    changed |= nr_controls(settings.nr);
    if(settings.nr.bottleneck_interval>1) {
        ImGui::Text("NR bottlenecks: %llu computed, %llu reused",nr_status.bottleneck_computed,nr_status.bottleneck_reused);
        if(nr_status.reuse_disabled) ImGui::TextWrapped("Using full computation for unverified bottleneck bindings or an unexpected kernel sequence.");
        else if(!nr_status.bottleneck_computed) ImGui::TextWrapped("Waiting for a verified bottleneck; unsupported models keep full computation.");
    }
    if (ImGui::TreeNode("Saved NR profiles")) {
        static int slot = 0;
        static std::string message;
        const char *slots[]{"Profile 1", "Profile 2", "Profile 3", "Profile 4",
                            "Profile 5", "Profile 6", "Profile 7", "Profile 8"};
        ImGui::Combo("Profile slot", &slot, slots, IM_ARRAYSIZE(slots));
        if (ImGui::Button("Save NR profile")) {
            std::string error;
            message = save_nr_slot(unsigned(slot + 1), settings.nr, error) ? "NR profile saved." : error;
        }
        ImGui::SameLine();
        if (ImGui::Button("Load NR profile")) {
            std::string error;
            if (load_nr_slot(unsigned(slot + 1), settings.nr, error)) {
                changed = true;
                message = "NR profile loaded.";
            } else
                message = error;
        }
        tooltip("Loads NR tuning and performance choices. Keeps the current runtime, enabled state and focus "
                "behavior. Other features are unchanged.");
        if (!message.empty())
            ImGui::TextWrapped("%s", message.c_str());
        ImGui::TreePop();
    }
    ImGui::EndDisabled();

    changed |= hdr_controls(settings);
    if (ImGui::TreeNode("Whole-settings profiles")) {
        static int slot = 0;
        const char *slots[]{"Profile 1", "Profile 2", "Profile 3", "Profile 4",
                            "Profile 5", "Profile 6", "Profile 7", "Profile 8"};
        ImGui::Combo("Slot", &slot, slots, IM_ARRAYSIZE(slots));
        if (ImGui::Button("Save profile")) {
            std::string error;
            save_message = save_full_slot(unsigned(slot + 1), settings, error) ? "Settings profile saved." : error;
        }
        ImGui::SameLine();
        if (ImGui::Button("Load profile")) {
            std::string error;
            if (load_full_slot(unsigned(slot + 1), settings, error))
                changed = true;
            else
                save_message = error;
        }
        tooltip("Applies every XIVRender setting, including the NR shortcut. Save settings to use this profile at startup.");
        ImGui::TreePop();
    }
    if (changed) {
        request_settings(settings);
        save_message = "Changes requested. Save settings to keep them.";
    }
    if (ImGui::Button("Save settings")) {
        std::string error;
        save_message =
            save_requested_settings(error) ? "Settings saved." : "Could not save settings: " + error;
    }
    ImGui::SameLine();
    if (ImGui::Button("Check runtime files"))
        request_rescan();
    tooltip("Read file versions and availability. This does not reload libraries or change DLSS settings. "
            "Restart after replacing game or rendering libraries.");
    if (!save_message.empty())
        ImGui::TextWrapped("%s", save_message.c_str());

    changed = false;
    auto depth_settings = settings_snapshot();
    if (ImGui::Checkbox("Automatic ReShade depth", &depth_settings.reshade.automatic_depth)) {
        request_settings(depth_settings);
        save_message = "Changes requested. Save settings to keep them.";
    }
    tooltip("Use the active game depth region automatically. Existing manual depth transforms are retained.");
    if(ImGui::Checkbox("Automatic RTGI DLSS scale",&depth_settings.reshade.automatic_rtgi_scale)) {
        request_settings(depth_settings);
        save_message="Changes requested. Save settings to keep them.";
    }
    tooltip("Synchronizes RTGI and shared guides to the measured fixed DLSS ratio. Quality changes reload effects once. Native DRS uses a stable output-sized RTGI grid with automatic depth, avoiding per-frame recompilation.");
    if (ImGui::Checkbox("Native ReShade guides", &depth_settings.reshade.native_guides)) {
        if(depth_settings.reshade.native_guides) depth_settings.reshade.automatic_depth=true;
        request_settings(depth_settings);
        save_message = "Changes requested. Save settings to keep them.";
    }
    tooltip("Requires native game DLSS. Enable XIVRender_Guides before effects that consume its guides, replacing their optical-flow provider. iMMERSE is optional. Supplies native motion and reconstructed surface guides without editing other shaders.");
    ImGui::Separator();
    if (ImGui::CollapsingHeader("Diagnostics")) {
        ImGui::TextWrapped("%s",preview::effects::status().c_str());
        ImGui::TextWrapped("FG recording: %s", fg::diagnostics::enabled() ? fg::diagnostics::path().c_str() : "Disabled");
        if (fg::diagnostics::error())
            ImGui::Text("FG log write error: %u", fg::diagnostics::error());
        ImGui::Text("State: %s", status.phase.c_str());
        ImGui::Text("DLSS hooks: %s", status.native_dlss_hooks ? "Ready" : "Not active");
        ImGui::TextWrapped("%s", local_dlss::status().c_str());
        ImGui::Text("Live quality: %s", status.native_quality ? "Ready" : "Not active");
        ImGui::Text("DLSS evaluations: %llu", static_cast<unsigned long long>(status.evaluations));
        ImGui::Text("Feature creations: %llu", static_cast<unsigned long long>(status.creates));
        ImGui::Text("Failures: %llu", static_cast<unsigned long long>(status.failures));
        ImGui::Text("Real presents: %llu", static_cast<unsigned long long>(status.real_presents));
        ImGui::Text("NR: %llu evaluations, %llu applied, %llu skipped, %llu failures",
                    static_cast<unsigned long long>(nr_status.evaluations),
                    static_cast<unsigned long long>(nr_status.applied),
                    static_cast<unsigned long long>(nr_status.skipped),
                    static_cast<unsigned long long>(nr_status.failures));
        ImGui::TextWrapped("NR kernels: %s", nr_status.precision.c_str());
        if (status.evaluated_resolution) {
            ImGui::Text("Input source: %s", status.resolution_source.c_str());
            ImGui::Text("Input texture allocation: %u x %u", status.input_allocation_width,
                        status.input_allocation_height);
        }
        if (!status.runtime.empty())
            ImGui::TextWrapped("%s", status.runtime.c_str());
        if (!status.signatures.empty())
            ImGui::TextWrapped("%s", status.signatures.c_str());
    }
    if (ImGui::Button("Copy rendering status")) {
        const auto details = std::string("XIVRender 0.4.62\n") +
            rendering_status::summary(status, nr_status, settings.nr.enabled, fg_state.message, GetTickCount64()) +
            "\nRuntime policy: " + local_dlss::status() + "\nHDR: " + hdr::status();
        ImGui::SetClipboardText(details.c_str());
    }
    tooltip("Copy the current rendering state and startup blocker, even when logging is disabled.");
    ImGui::Separator();
    auto logging_settings = settings_snapshot();
    if (ImGui::Checkbox("Enable logging", &logging_settings.logging)) {
        request_settings(logging_settings);
        save_message = "Changes requested. Save settings to keep them.";
    }
    tooltip("Write XIVRender.log and detailed frame-generation logs. Takes effect immediately; use Save settings to remember this choice. ReShade and other components manage their own logs.");
}

} // namespace xivrender
