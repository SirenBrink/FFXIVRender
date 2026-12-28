#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace xivrender {

// Append new values: existing INI quality IDs must retain their meaning.
enum class DlssQuality { Dlaa, UltraQuality, Quality, Balanced, Performance, UltraPerformance, Game };
// A saved request is not a declaration that the installed runtime supports it.
enum class DlssModelPreset { Automatic, A, B, C, D, E, F, G, H, I, J, K, L, M };
enum class FrameGeneration { Off, DlssG, XeFG, FsrFG };
enum class LatencyReduction { Automatic, Off, Reflex, XeLL, AntiLag2 };
enum class FgModelPreset { Automatic, A, B, C };
enum class NrPrecision { Fp8 };
enum class NrVramBuffering : unsigned { Full = 0, Reduced = 1, Minimal = 2 };
enum class NrMatchTones : unsigned { Off = 0, Subtle = 1, Balanced = 2, Strong = 3 };
enum class NrViewMode : unsigned { Nr = 0, Raw = 1, Motion = 2, Depth = 3 };
enum class HdrOutput { Sdr8, Pq10, Pq12Requested, ScRgb16Float };
enum class ScreenshotProfile { StandardsPq, IccOnlyPq };

struct DlssSettings {
    bool enabled = true;
    DlssQuality quality = DlssQuality::Game;
    DlssModelPreset model_preset = DlssModelPreset::Automatic;
    bool hdr_input = false;
    bool automatic_mip_bias = false;
    bool native_jitter = false;
    bool operator==(const DlssSettings &) const = default;
};

// Model hints and optional texture detail do not require ownership of the
// game's resolution policy. Native DRS must retain its ranges and jitter.
inline bool fixed_dlss_resolution(const DlssSettings &s) {
    return s.enabled && s.quality != DlssQuality::Game;
}

struct FrameGenerationSettings {
    bool enabled = false;
    FrameGeneration backend = FrameGeneration::DlssG;
    unsigned factor = 2;
    bool dynamic = false;
    unsigned target_fps = 120;
    unsigned dynamic_min_factor = 2;
    unsigned dynamic_max_factor = 6;
    float max_output_fps = 0;
    bool vrr_presentation = false;
    bool override_game_vsync = true;
    FgModelPreset model_preset = FgModelPreset::Automatic;
    bool hdr_input = false;
    bool experimental_xefg_5x_6x = false;
    // Saved as `reflex` for compatibility; keep the selected provider's
    // latency reduction active independently when frame generation is off.
    bool reflex = true;
    LatencyReduction latency = LatencyReduction::Automatic;
    bool xefg_unlock = true;
    bool dlssg_hud_interpolation = false;
    bool xefg_hud_interpolation = false;
    bool fsr_hud_interpolation = false;
    bool force_borderless = false;
    bool fsr_mfg = false;
    bool operator==(const FrameGenerationSettings &) const = default;
};

struct NrPassProfile {
    unsigned preset = 0, style = 0;
    float intensity = 1, structure = 1, tone = 1, skin = -1;
    bool auto_mask = false;
    bool operator==(const NrPassProfile &) const = default;
};
struct NrPassOverride {
    bool inherit = true;
    NrPassProfile profile{0, 0, 1, 1, 1, -1, false};
    bool operator==(const NrPassOverride &) const = default;
};

struct NrFineTuneSettings {
    bool enabled = false;
    float edit_strength = 1.0f;
    float brightening = 1.0f;
    float darkening = 1.0f;
    float max_brightening = 0.0f;
    float max_darkening = 0.0f;
    float shadows = 1.0f;
    float midtones = 1.0f;
    float highlights = 1.0f;
    float color_change = 1.0f;
    float hue_shift = 1.0f;
    float max_color_change = 0.0f;
    float halo_removal = 0.0f;
    float dark_halos = 0.0f;
    float texture = 1.0f;
    float clarity = 1.0f;
    float large_scale_tone = 1.0f;
    bool operator==(const NrFineTuneSettings &) const = default;
};

struct NeuralRenderingSettings {
    std::string runtime_id = "310.9.16-compat";
    bool enabled = false;
    unsigned passes = 1;
    NrPassProfile profile;
    std::array<NrPassOverride, 7> later_passes;
    NrFineTuneSettings fine_tune;
    float feedback = 1;
    float detail_strength = 1, colour_strength = 1;
    bool apply_model = true;
    bool separate_skin = false, skin_colour = true;
    float skin_detail = 1, skin_colour_strength = 1;
    float environment_detail = 1, environment_colour = 1;
    float model_scale = 1.0f;
    bool pause_on_focus_loss = true;
    bool foveated = false;
    float central_fraction = 0.8f;
    float work_fraction = 0.9f;
    NrPrecision precision = NrPrecision::Fp8;
    // 1 computes every bottleneck. 2-4 request cache reuse, never skipped NR frames.
    unsigned bottleneck_interval = 1;
    bool first_pass_reuse_only = true;
    bool unverified_kernels = false;
    bool generate_before_sr_apply_after = false;
    float residual_history = .85f;
    // 1 = run NR every frame; 2-4 = Temporal Edit Cache (reproject cached NR edit on skipped frames).
    unsigned edit_cadence = 1;
    // Post-SR NR already has internal temporal accumulation; off avoids double-EMA blur.
    bool post_sr_temporal_filter = false;
    bool hdr_input = false;
    bool keep_faces = false;
    float rcas_sharpening = 0.0f;
    NrMatchTones match_game_tones = NrMatchTones::Off;
    NrVramBuffering vram_buffering = NrVramBuffering::Full;
    // Transient live diagnostic view (always starts on Nr at launch; not persisted to INI).
    NrViewMode view_mode = NrViewMode::Nr;
    bool operator==(const NeuralRenderingSettings &) const = default;
};

inline NrPassProfile nr_pass_profile(const NeuralRenderingSettings &s, unsigned pass) {
    if (!pass)
        return s.profile;
    if (pass <= s.later_passes.size() && !s.later_passes[pass - 1].inherit)
        return s.later_passes[pass - 1].profile;
    return s.profile;
}

struct HdrSettings {
    bool enabled = false;
    bool automatic_display = false;
    HdrOutput output = HdrOutput::Pq10;
    float peak_nits = 1000.0f;
    float paper_white_nits = 203.0f;
    float ui_white_nits = 203.0f;
    float black_nits = 0.0f;
    float saturation = 1.0f;
    float vibrance = 0.0f;
    float contrast = 1.0f;
    float bloom_radius = 1.0f;
    float vignette_strength = 1.0f;
    bool video_boost = true;
    float video_peak_nits = 600.0f;
    bool renodx_grade = true;
    bool preserve_reshade_highlights = true;
    bool screenshot_enabled = true;
    ScreenshotProfile screenshot_profile = ScreenshotProfile::IccOnlyPq;
    unsigned screenshot_key = 0x2c; // Print Screen; capture ownership is negotiated at runtime.
    bool upgrade_game_screenshots = true;
    bool operator==(const HdrSettings &) const = default;
};

struct ReShadeSettings {
    bool native_guides = false;
    bool automatic_depth = true;
    bool automatic_rtgi_scale = true;
    bool operator==(const ReShadeSettings &) const = default;
};

struct PreviewSettings {
    bool dlss = false;
    bool effects = false;
    bool nr = false;
    unsigned nr_instance_limit = 1;
    // The output is always twice each native extent, not a fixed 576x960 target.
    bool operator==(const PreviewSettings &) const = default;
};

struct Settings {
    bool logging = true;
    // Last-resort VRAM guard (opt-in): caps mip 0 on newly loaded 2K/4K+ static
    // BCn textures ONLY when DXGI local VRAM usage exceeds 96% of budget.
    bool vram_emergency_mip_cap = false;
    // 0.0 = automatic resolution-based scaling; otherwise explicit multiplier [0.75, 2.0].
    float ui_scale = 0.0f;
    // Menu accent color as 0xRRGGBB (Appearance tab). Default NVIDIA green.
    unsigned ui_accent = 0x76B900u;
    // Menu font: 0 = ReShade's font, 1 = bundled Inter (loaded through ReShade's editor font slot).
    unsigned ui_font = 0;
    unsigned ui_layout = 0; // 0 = Classic (original layout, default), 1 = Modern (redesign)
    unsigned nr_toggle_key = 0;
    unsigned nr_toggle_modifiers = 0; // Ctrl = 1, Shift = 2, Alt = 4.
    DlssSettings dlss;
    FrameGenerationSettings fg;
    NeuralRenderingSettings nr;
    HdrSettings hdr;
    ReShadeSettings reshade;
    PreviewSettings preview;
    bool operator==(const Settings &) const = default;
};

struct LoadResult {
    Settings settings;
    std::vector<std::string> warnings;
    bool found = false;
};

// Invalid fields are restored independently to their defaults. No runtime
// request is applied here: adapters must still validate their capabilities.
std::vector<std::string> normalize_settings(Settings &settings);
// base: start from these values instead of defaults (keys missing from the file keep them).
LoadResult load_settings(const std::filesystem::path &path, bool require_complete = false,
                         const Settings *base = nullptr);
// Rejects invalid settings; a failed write leaves the previous file intact.
bool save_settings(const std::filesystem::path &path, const Settings &settings, std::string &error);

// NR-only profiles never change runtime selection, enabled state, focus pause,
// or another feature's settings. Loading is transactional.
bool save_nr_profile(const std::filesystem::path &, const NeuralRenderingSettings &, std::string &error);
bool load_nr_profile(const std::filesystem::path &, NeuralRenderingSettings &, std::string &error);

} // namespace xivrender
