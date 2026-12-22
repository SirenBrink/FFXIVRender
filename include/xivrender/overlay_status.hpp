#pragma once
// Status logic shared by both menu layouts (Modern: overlay.cpp, Classic: overlay_classic.cpp).
//
// Works out what each subsystem is doing and which problems need attention, so both layouts always
// report the same thing. Only the menus use it; colors, sizes and placement stay in each layout.
// Include after imgui.h and reshade.hpp.

#include "xivrender/app.hpp"
#include "xivrender/ffxiv_hooks.hpp"
#include "xivrender/failure_diagnosis.hpp"
#include "xivrender/frame_generation.hpp"
#include "xivrender/frame_pacing.hpp"
#include "xivrender/gpu_telemetry.hpp"
#include "xivrender/hdr.hpp"
#include "xivrender/lightwarden_compat.hpp"
#include "xivrender/local_dlss.hpp"
#include "xivrender/native_nr.hpp"
#include "xivrender/preview.hpp"
#include "xivrender/render_status.hpp"
#include "xivrender/rest_phase.hpp"
#include "xivrender/settings.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace xivrender::overlay_ui {

// Shown in both headers and at the top of "Copy rendering status".
inline constexpr const char *menu_version = XIVRENDER_VERSION; // the project version in CMakeLists.txt

// ---------------------------------------------------------------------------
// UI scale

inline float auto_ui_scale(reshade::api::effect_runtime *runtime) {
    float height = ImGui::GetIO().DisplaySize.y;
    if (runtime) {
        uint32_t w = 0, h = 0;
        runtime->get_screenshot_width_and_height(&w, &h);
        if (h >= 360)
            height = static_cast<float>(h);
    }
    if (height <= 0.0f)
        return 1.0f;
    // 1080p -> 1.00x, 1440p -> 1.25x, 2160p (4K) -> 1.75x.
    if (height < 1080.0f)
        return std::clamp(0.85f + 0.15f * (height / 1080.0f), 0.85f, 1.0f);
    return std::clamp(1.0f + (height - 1080.0f) / 1440.0f, 1.0f, 2.0f);
}

inline float resolve_ui_scale(const Settings &settings, reshade::api::effect_runtime *runtime) {
    if (settings.ui_scale >= 0.75f && settings.ui_scale <= 2.0f)
        return settings.ui_scale;
    return auto_ui_scale(runtime);
}

// The UI scale dropdown. label: ImGui label, with "##" for an invisible one.
inline bool ui_scale_combo(Settings &settings, reshade::api::effect_runtime *runtime, const char *label, float width) {
    static constexpr float options[]{0.0f, 0.75f, 0.90f, 1.00f, 1.15f, 1.25f, 1.50f, 1.75f, 2.00f};
    const auto text = [&](float value) {
        char buf[32]{};
        if (value <= 0.0f)
            std::snprintf(buf, sizeof(buf), "Auto (%.0f%%)", double(auto_ui_scale(runtime) * 100.0f));
        else
            std::snprintf(buf, sizeof(buf), "%.0f%%", double(value * 100.0f));
        return std::string(buf);
    };
    bool changed = false;
    ImGui::SetNextItemWidth(width);
    if (ImGui::BeginCombo(label, text(settings.ui_scale).c_str())) {
        for (const float value : options) {
            const bool selected = value == 0.0f ? settings.ui_scale <= 0.0f
                                                : std::abs(settings.ui_scale - value) < 0.02f;
            if (ImGui::Selectable(text(value).c_str(), selected)) {
                settings.ui_scale = value;
                changed = true;
            }
            if (selected)
                ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return changed;
}

// ---------------------------------------------------------------------------
// Problems that need attention

inline bool fg_wanted(const Settings &s) {
    return s.fg.enabled && s.fg.backend != FrameGeneration::Off;
}

// True while frame generation has a problem to report. A failed frame only leaves an error text behind,
// which nothing clears when the next frames work again, so that text counts as old once frames have been
// generated after it. Call once per frame: it remembers which error was recovered from.
inline bool fg_has_error(const fg::Status &s) {
    static std::uint64_t recovered_failures = 0;
    static std::string recovered_error;
    if (s.failure_category != FailureCategory::None)
        return true;
    if (s.last_error.empty())
        return false;
    if (s.active) {
        recovered_failures = s.failures;
        recovered_error = s.last_error;
        return false;
    }
    return s.failures != recovered_failures || s.last_error != recovered_error;
}

inline const std::string &fg_error_text(const fg::Status &s) {
    return s.last_error.empty() ? s.transition : s.last_error;
}

struct Issues {
    bool conflict = false, permissions = false, phase_missing = false, phase_inverted = false;
    bool fg_error = false; // reported even when frame generation is switched off
    bool fg = false, fg_vsync = false, nr = false, hdr = false, preview = false;
    bool lw_rest = false, lw_tonemap_hdr = false, lw_post_before_ui = false;
    bool lw_follow_scene_size = false, lw_jitter = false, lw_nr_hdr_output = false;
    bool any() const {
        return conflict || permissions || phase_missing || phase_inverted || fg || fg_vsync || nr || hdr || preview ||
               lw_rest || lw_tonemap_hdr || lw_post_before_ui || lw_follow_scene_size || lw_jitter || lw_nr_hdr_output;
    }
};

inline Issues find_issues(const Settings &settings, const Status &status, const fg::Status &fg_state,
                          const nr::PipelineStatus &nr_status, const FailureDiagnosis &hdr_health,
                          const preview::PreviewStatus &preview_health) {
    Issues i;
    i.conflict = status.conflict;
    i.permissions = !status.folder_writable;
    i.phase_missing = !rest::phase_module() && !lightwarden::present();
    i.phase_inverted = !i.phase_missing && !lightwarden::present() &&
        (GetModuleHandleW(L"ReshadeEffectShaderToggler.addon64") ||
         GetModuleHandleW(L"ReshadeEffectShaderToggler.addon")) &&
        !rest::bridge_ready();
    i.fg_error = fg_has_error(fg_state);
    i.fg = fg_wanted(settings) && i.fg_error;
    i.fg_vsync = fg_wanted(settings) && fg_state.vsync_pacing_conflict;
    i.nr = settings.nr.enabled && (nr_status.failed || nr_status.failure_category != FailureCategory::None);
    i.hdr = bool(hdr_health);
    i.preview = settings.preview.dlss && preview_health.failed;
    if (lightwarden::present()) {
        i.lw_rest = lightwarden::rest_blocking_lightwarden();
        i.lw_tonemap_hdr = lightwarden::tonemap_conflict_with_hdr(hdr::active());
        i.lw_post_before_ui = fg_wanted(settings) && lightwarden::post_before_ui_disabled();
        const bool scaled = status.render_width && status.output_width && status.render_width < status.output_width;
        i.lw_follow_scene_size = scaled && lightwarden::follow_scene_size_disabled();
        i.lw_jitter = settings.dlss.enabled && !settings.dlss.native_jitter && ffxiv::lightwarden_jitter_detected();
        i.lw_nr_hdr_output = settings.nr.enabled && lightwarden::hdr_output_active();
    }
    return i;
}

// ---------------------------------------------------------------------------
// One line per subsystem (Modern's status tiles, Classic's pills)

enum class Health { Idle, Ok, Warn, Error };

struct StatusItem {
    std::string value;  // main text
    std::string detail; // second line; Modern only
    Health health = Health::Idle;
    std::string rate;   // frame generation's measured output, e.g. "165 FPS"
};

inline StatusItem dlss_item(const Settings &settings, const Status &status) {
    static constexpr const char *quality[]{"Native / DLAA", "Ultra Quality", "Quality", "Balanced",
                                           "Performance", "Ultra Performance", "Game / native DRS"};
    if (status.conflict)
        return {"Conflict", "See Attention needed", Health::Error};
    if (rendering_status::dlss_recent(status, GetTickCount64()))
        return {std::to_string(status.render_width) + "x" + std::to_string(status.render_height) + " -> " +
                    std::to_string(status.output_width) + "x" + std::to_string(status.output_height),
                quality[std::clamp(int(settings.dlss.quality), 0, 6)], Health::Ok};
    if (status.native_dlss_hooks)
        return {"Ready", status.evaluated_resolution ? "No recent DLSS frames" : "Waiting for DLSS", Health::Warn};
    return {"Waiting", "Waiting for DLSS", Health::Idle};
}

// "2.4X" while the provider picks the factor itself, otherwise "2X".
inline std::string fg_factor_text(const fg::Status &s) {
    char buf[32]{};
    if (s.native_dynamic && s.observed_ratio >= 1.0)
        std::snprintf(buf, sizeof(buf), "%.1fX", s.observed_ratio);
    else
        std::snprintf(buf, sizeof(buf), "%uX", s.factor);
    return buf;
}

inline StatusItem fg_item(const Settings &settings, const Issues &issues, const fg::Status &s) {
    if (issues.fg)
        return {s.retries_exhausted ? "Failed" : "Retrying", "See Attention needed",
                s.retries_exhausted ? Health::Error : Health::Warn};
    if (!fg_wanted(settings))
        return {"Off", "Frame generation off", Health::Idle};
    if (!s.available)
        return {"Starting", "Waiting for presentation", Health::Warn};
    if (s.window_pause != fg::WindowPause::None) // intended, so not a warning
        return {"Paused", s.window_pause == fg::WindowPause::Minimized ? "Game minimized" : "Game in background",
                Health::Idle};
    if (!s.rate_measured)
        return {std::to_string(s.factor) + "X", "Measuring output rate", Health::Ok};
    char real[48]{}, rate[48]{};
    std::snprintf(real, sizeof(real), "Real %.0f FPS", s.real_fps);
    std::snprintf(rate, sizeof(rate), "%.0f FPS", s.displayed_fps);
    StatusItem item{fg_factor_text(s), real, Health::Ok, rate};
    if (!s.latency_name.empty())
        item.detail += "  -  " + s.latency_name;
    return item;
}

inline StatusItem nr_item(const Settings &settings, const Issues &issues, const nr::PipelineStatus &s) {
    if (issues.nr)
        return {s.retries_exhausted ? "Failed" : "Retrying", "", s.retries_exhausted ? Health::Error : Health::Warn};
    if (!settings.nr.enabled)
        return {"Off", "", Health::Idle};
    if (s.paused)
        return {"Paused", "", Health::Warn};
    if (!s.active)
        return {"Loading", "", Health::Warn};
    std::string passes = std::to_string(s.passes) + (s.passes == 1 ? " pass" : " passes");
    if (s.gpu_timing_valid) {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), " (+%.1f ms)", double(s.effective_ms));
        passes += buf;
    }
    return {passes, "", Health::Ok};
}

inline StatusItem hdr_item(const Settings &settings, const Issues &issues) {
    if (issues.hdr)
        return {"Failed", "See Attention needed", Health::Error};
    if (lightwarden::hdr_deferred() || hdr::external_passthrough())
        return {lightwarden::present() ? "Lightwarden" : "External HDR", "Passthrough active", Health::Ok};
    if (hdr::active()) {
        const auto opt = hdr::options();
        char buf[64]{};
        std::snprintf(buf, sizeof(buf), "%.0f nits peak  -  %.0f paper white", double(opt.peak_nits),
                      double(opt.paper_white_nits));
        return {opt.output == HdrOutput::ScRgb16Float ? "scRGB" : "HDR10 PQ", buf, Health::Ok};
    }
    if (settings.hdr.enabled)
        return {"Pending", "Waiting for HDR output", Health::Warn};
    return {"Off", "Scene HDR off", Health::Idle};
}

// ---------------------------------------------------------------------------
// Frame rates and GPU

struct LiveFps {
    double real = 0.0;      // 0 = unknown
    bool fg_active = false; // frame generation's output rate is measured
};
inline LiveFps live_fps(const Settings &settings, const Status &status, const fg::Status &s) {
    const bool measured = s.available && s.rate_measured;
    return {measured && s.real_fps > 0.0 ? s.real_fps : double(status.real_fps),
            fg_wanted(settings) && measured && s.displayed_fps > 0.0};
}

inline Health gpu_health(const gpu_telemetry::Snapshot &gpu) {
    if ((gpu.has_temperature && gpu.temperature_c >= 85.0f) || (gpu.has_vram && gpu.vram_pressure >= 0.96f))
        return Health::Error;
    if ((gpu.has_temperature && gpu.temperature_c >= 75.0f) || (gpu.has_vram && gpu.vram_pressure >= 0.85f))
        return Health::Warn;
    return Health::Ok;
}

// ---------------------------------------------------------------------------
// Settings rules both layouts need

// Highest multiplier the selected provider offers.
inline int fg_factor_limit(const Settings &settings, const fg::Status &s) {
    if (s.available && s.provider == settings.fg.backend && s.maximum >= 2)
        return std::clamp(int(s.maximum), 2, 6);
    if (settings.fg.backend == FrameGeneration::FsrFG)
        return settings.fg.fsr_mfg ? 6 : 2;
    if (settings.fg.backend == FrameGeneration::XeFG)
        return settings.fg.xefg_unlock ? 6 : 4;
    return 6;
}

// ---------------------------------------------------------------------------
// "Copy rendering status"

inline std::string copy_status_text(const Settings &settings, const Issues &issues, const Status &status,
                                    const fg::Status &fg_state, const nr::PipelineStatus &nr_status,
                                    const FailureDiagnosis &hdr_health) {
    std::string details = std::string("XIVRender ") + menu_version + "\n" +
        rendering_status::summary(status, nr_status, settings.nr.enabled, fg_state.message, GetTickCount64()) +
        "\nRuntime policy: " + local_dlss::status() + "\nHDR: " + hdr::status() + "\nPreview: " + preview::status();
    if (nr_status.gpu_timing_valid) {
        char buf[96]{};
        std::snprintf(buf, sizeof(buf), "\nNR render latency: +%.2f ms/frame avg (model %.2f ms GPU, %.2f ms CPU)",
                      double(nr_status.effective_ms), double(nr_status.gpu_ms), double(nr_status.cpu_ms));
        details += buf;
    }
    const auto diagnosis = [&](const char *name, FailureCategory category, const std::string &text) {
        details += std::string("\n") + name + " diagnosis: [" + failure_category_name(category) + "] " + text;
    };
    if (issues.permissions)
        details += "\nPermissions: " + (status.folder_permission_error.empty()
                                            ? std::string("Game folder is not writable")
                                            : status.folder_permission_error);
    if (issues.fg)
        diagnosis("FG", fg_state.failure_category, fg_error_text(fg_state));
    if (issues.fg_vsync)
        details += "\nFG pacing: In-game VSync/FPS cap active while FG is on (override disabled or exclusive fullscreen)";
    else if (fg_state.vsync_overridden)
        details += "\nFG pacing: In-game VSync detected and automatically overridden during FG";
    {
        const auto p = pacing::snapshot();
        if (p.count >= 10) {
            char pbuf[160]{};
            std::snprintf(pbuf, sizeof(pbuf),
                          "\nPacing (%s): avg %.2f ms (%.1f FPS), 1%% low %.1f FPS (P99 %.2f ms), jitter %.2f ms, max %.2f ms, stutters %u",
                          pacing::grade_name(p.grade), double(p.avg_ms), double(p.avg_fps),
                          double(p.low_1pct_fps), double(p.p99_ms), double(p.jitter_ms), double(p.max_ms),
                          p.stutters);
            details += pbuf;
        }
    }
    if (issues.nr)
        diagnosis("NR", nr_status.failure_category, nr_status.message);
    if (issues.hdr)
        diagnosis("HDR", hdr_health.category, hdr_health.detail);
    if (lightwarden::present()) {
        const auto lw = lightwarden::live();
        details += "\nLightwarden: present";
        if (lw.dof_bridge_valid)
            details += std::string("; follow_scene=") + (lw.follow_scene_size ? "1" : "0") +
                       " post_before_ui=" + (lw.post_before_ui ? "1" : "0") +
                       " post_scene=" + (lw.post_scene ? "1" : "0") +
                       " tonemap=" + (lw.tonemap_active ? "1" : "0") +
                       " post_st=" + std::to_string(lw.post_status & 0xFFu) +
                       " scene_st=" + std::to_string(lw.scene_status & 0xFFu);
        if (lw.atmos_valid)
            details += std::string("; lw_hdr_out=") + (lw.hdr_output ? "1" : "0") +
                       " lw_hdr_own_hdr10=" + (lw.hdr_own_hdr10 ? "1" : "0") +
                       " lw_dlss=" + (lw.dlss_installed ? "1" : "0") +
                       " lw_stack=" + std::to_string(lw.stack_state);
        if (issues.lw_rest)
            details += "; CONFLICT=REST DLL loaded";
        if (issues.lw_tonemap_hdr)
            details += "; CONFLICT=RenoDX HDR vs Lightwarden Tonemap";
        if (issues.lw_post_before_ui)
            details += "; WARN=PostBeforeUi disabled";
        if (issues.lw_follow_scene_size)
            details += "; WARN=FollowSceneSize disabled";
        if (issues.lw_jitter)
            details += "; WARN=DlssJitterMatch detected";
        if (issues.lw_nr_hdr_output)
            details += "; WARN=NR active with Lightwarden HDR output";
        if (fg_state.lightwarden_hdr_own_hudless_bypassed)
            details += "; NOTE=FG HUDless bypassed for Lightwarden HdrOwn";
        if (fg_state.lightwarden_lens_stack_paused)
            details += "; NOTE=FG paused for Lightwarden Stacked DoF";
    }
    return details;
}

} // namespace xivrender::overlay_ui
