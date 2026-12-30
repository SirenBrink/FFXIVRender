#include "xivrender/settings.hpp"
#include "xivrender/failure_diagnosis.hpp"
#include "xivrender/ffxiv_config.hpp"
#include "xivrender/frame_pacing.hpp"
#include "xivrender/lightwarden_compat.hpp"
#include "xivrender/nr_shortcut.hpp"
#include "xivrender/pointer_lease.hpp"
#include "xivrender/policies.hpp"
#include "xivrender/process_shutdown.hpp"
#include "xivrender/system_audit.hpp"
#include "xivrender/utf8_path.hpp"

#include <cmath>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
void check(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}
std::string read(const std::filesystem::path &path) {
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), {}};
}
void write(const std::filesystem::path &path, std::string_view text) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << text;
    check(bool(stream), "Could not write test fixture");
}
void save(const std::filesystem::path &path, const xivrender::Settings &settings, std::string &error) {
    if (!xivrender::save_settings(path, settings, error))
        throw std::runtime_error("Save failed: " + error);
}
void check_shortcut() {
    struct Input {
        std::array<bool, 256> down{};
        unsigned pressed = 0;
        bool is_key_down(unsigned key) const { return down.at(key); }
        bool is_key_pressed(unsigned key) const { return key == pressed; }
    } input;
    xivrender::NrShortcut shortcut;
    constexpr unsigned f5 = 0x74;
    input.pressed = f5;
    input.down[f5] = input.down[0x11] = true;
    check(!shortcut.poll(input, 0, 1, true), "Unbound shortcut toggled");
    check(shortcut.poll(input, f5, 1, true), "Ctrl+F5 press missed");
    check(!shortcut.poll(input, f5, 1, true), "Repeated key toggled twice");
    input.down[f5] = false; input.pressed = 0;
    shortcut.poll(input, f5, 1, true);
    input.down[f5] = input.down[0x12] = true; input.pressed = f5;
    check(!shortcut.poll(input, f5, 1, true), "Extra modifier accepted");
    input.down[f5] = false; input.pressed = 0;
    shortcut.poll(input, f5, 1, true);
    input.down[0x12] = false; input.down[f5] = true; input.pressed = f5;
    check(!shortcut.poll(input, f5, 1, false) && !shortcut.poll(input, f5, 1, true), "Focus regain toggled held shortcut");
    input.down[f5] = false; input.pressed = 0;
    shortcut.poll(input, f5, 1, true);
    input.down[f5] = true; input.pressed = f5;
    check(shortcut.poll(input, f5, 1, true), "Second press missed");
}
void check_settings(const std::filesystem::path &folder) {
    using namespace xivrender;
    const auto path = folder / "XIVRender.ini";
    const auto missing = load_settings(path);
    check(!missing.found && missing.settings == Settings{}, "Missing settings must retain defaults");
    Settings changed;
    check(changed.logging, "Existing installations must retain logging by default");
    changed.logging = false;
    changed.nr_toggle_key = 0x74;
    changed.nr_toggle_modifiers = 5;
    check(changed.nr.runtime_id == "310.9.16-compat", "Patched 310.9.16 must remain the default");
    changed.vram_emergency_mip_cap = true;
    changed.dlss.quality = DlssQuality::Performance;
    changed.dlss.model_preset = DlssModelPreset::L;
    changed.dlss.hdr_input = true;
    changed.dlss.automatic_mip_bias = false;
    changed.dlss.native_jitter = true;
    changed.fg.backend = FrameGeneration::XeFG;
    changed.fg.factor = 6;
    changed.fg.dynamic = true;
    changed.fg.fsr_mfg = true;
    changed.fg.target_fps = 165;
    changed.fg.dynamic_min_factor = 3;
    changed.fg.dynamic_max_factor = 5;
    changed.fg.model_preset = FgModelPreset::C;
    changed.fg.hdr_input = true;
    changed.fg.experimental_xefg_5x_6x = true;
    changed.fg.override_game_vsync = false;
    changed.fg.reflex = false;
    changed.fg.latency = LatencyReduction::XeLL;
    Settings invalid_runtime;
    invalid_runtime.nr.runtime_id = "../outside";
    check(!normalize_settings(invalid_runtime).empty(), "Runtime traversal was accepted");
    check(invalid_runtime.nr.runtime_id == Settings{}.nr.runtime_id,
          "Invalid runtime id did not restore default");
    Settings legacy_310_8;
    legacy_310_8.nr.runtime_id = "310.8-compat";
    normalize_settings(legacy_310_8);
    check(legacy_310_8.nr.runtime_id == "310.9.16-compat" && legacy_310_8.nr.profile.preset == 1,
          "Legacy 310.8 runtime did not migrate to 310.9.16 Preset A");
    changed.nr.runtime_id = "310.9.16-compat";
    changed.nr.enabled = true;
    changed.nr.passes = 3;
    changed.nr.profile = {3, 2, .7f, .8f, .9f, .3f, false};
    for (unsigned i = 0; i < 7; ++i) {
        changed.nr.later_passes[i].inherit = false;
        changed.nr.later_passes[i].profile = {i % 4, i % 3, .3f + i * .1f, .6f, .1f, -.5f, i % 2 == 0};
    }
    changed.nr.feedback = .42f;
    changed.nr.apply_model = false;
    changed.nr.detail_strength = 1.5f;
    changed.nr.colour_strength = 2.4f;
    changed.nr.separate_skin = true;
    changed.nr.skin_colour = false;
    changed.nr.skin_detail = .6f;
    changed.nr.skin_colour_strength = .4f;
    changed.nr.environment_detail = .7f;
    changed.nr.environment_colour = .8f;
    changed.nr.rcas_sharpening = 0.35f;
    changed.nr.match_game_tones = NrMatchTones::Balanced;
    changed.nr.vram_buffering = NrVramBuffering::Reduced;
    changed.nr.fine_tune.enabled = true;
    changed.nr.fine_tune.edit_strength = 1.15f;
    changed.nr.fine_tune.brightening = 0.85f;
    changed.nr.fine_tune.darkening = 1.25f;
    changed.nr.fine_tune.max_brightening = 0.4f;
    changed.nr.fine_tune.max_darkening = 0.35f;
    changed.nr.fine_tune.shadows = 0.9f;
    changed.nr.fine_tune.midtones = 1.1f;
    changed.nr.fine_tune.highlights = 0.7f;
    changed.nr.fine_tune.color_change = 0.5f;
    changed.nr.fine_tune.hue_shift = 0.3f;
    changed.nr.fine_tune.max_color_change = 0.25f;
    changed.nr.fine_tune.halo_removal = 0.4f;
    changed.nr.fine_tune.dark_halos = 0.2f;
    changed.nr.fine_tune.texture = 1.2f;
    changed.nr.fine_tune.clarity = 0.8f;
    changed.nr.fine_tune.large_scale_tone = 0.25f;
    changed.nr.model_scale = .73f;
    changed.nr.pause_on_focus_loss = false;
    changed.nr.foveated = true;
    changed.nr.central_fraction = .63f;
    changed.nr.work_fraction = .81f;
    changed.nr.bottleneck_interval = 4;
    changed.nr.first_pass_reuse_only = false;
    changed.nr.unverified_kernels = true;
    changed.nr.generate_before_sr_apply_after = true;
    changed.nr.residual_history = .21f;
    changed.nr.edit_cadence = 3;
    changed.nr.post_sr_temporal_filter = true;
    changed.nr.hdr_input = true;
    changed.nr.keep_faces = true;
    changed.hdr.enabled = true;
    changed.hdr.output = HdrOutput::ScRgb16Float;
    changed.hdr.peak_nits = 1400;
    changed.hdr.automatic_display = true;
    changed.fg.max_output_fps=138.0f;changed.fg.vrr_presentation=true;
    changed.hdr.paper_white_nits = 220;
    changed.hdr.ui_white_nits = 120;
    changed.hdr.bloom_radius = 0.35f;
    changed.hdr.vignette_strength = 0.25f;
    changed.hdr.video_boost = false;
    changed.hdr.video_peak_nits = 1500;
    changed.hdr.black_nits = .005f;
    changed.hdr.saturation = 1.13f;
    changed.hdr.vibrance = .28f;
    changed.hdr.contrast = 1.2f;
    changed.hdr.preserve_reshade_highlights = false;
    changed.hdr.screenshot_enabled = false;
    changed.hdr.screenshot_profile = ScreenshotProfile::StandardsPq;
    changed.hdr.screenshot_key = 0x78;
    changed.hdr.upgrade_game_screenshots = false;
    changed.reshade.automatic_depth = false;
    changed.preview.dlss = true;
    changed.preview.nr = true;
    changed.preview.nr_instance_limit = 4;
    std::string error;
    save(path, changed, error);
    const auto loaded = load_settings(path);
    const auto full = load_settings(path, true);
    check(full.found && full.warnings.empty() && full.settings == changed, "Whole-settings profile round trip failed");
    const auto partial = folder / "partial-profile.ini";
    write(partial, "[xivrender]\nschema=1\n[general]\nlogging=0\n");
    check(!load_settings(partial, true).warnings.empty(), "Partial profile accepted");
    check(loaded.found && loaded.warnings.empty() && loaded.settings == changed,
          "All persistent controls must round-trip exactly");
    check(read(path).find("every_second_frame") == std::string::npos,
          "Alternating NR must not reappear in saved controls");
    check(read(path).find("approximate") == std::string::npos,
          "Approximate FG guides must not reappear in saved controls");
    write(path,read(path)+"\n[reshade]\nrest_hud_isolation=false\n");
    check(load_settings(path).settings==changed,"Legacy HUD isolation false must be inert");
    Settings another = changed;
    another.hdr.output = HdrOutput::Pq12Requested;
    save(path, another, error);
    check(load_settings(path).settings == another,
          "Saving must replace the old file and retain a pending 12-bit request");
    Settings clamped_fps = another;
    clamped_fps.fg.max_output_fps = 12.0f;
    save(path, clamped_fps, error);
    check(read(path).find("max_output_fps=30") != std::string::npos &&
              load_settings(path).settings.fg.max_output_fps == 30.0f,
          "Sub-30 nonzero max_output_fps must persist normalized 30 FPS");
    const std::filesystem::path unicode_sample(u8"C:/XIVRender/\u30c6\u30b9\u30c8-\u65e5\u672c\u8a9e-\u0424/XIVRender.ini");
    const auto encoded_unicode = utf8_path(unicode_sample);
    check(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t *>(encoded_unicode.data()),
                                              encoded_unicode.size())) == unicode_sample,
          "UTF-8 path helper must round-trip non-ACP Unicode paths without throwing");
    save(path, another, error);
    const auto previous = read(path);
    auto invalid = another;
    invalid.hdr.peak_nits = std::numeric_limits<float>::quiet_NaN();
    check(!save_settings(path, invalid, error) && !error.empty(), "Nonfinite save must be rejected");
    check(read(path) == previous, "Rejected save must preserve the existing file");
    check(!save_settings(folder, changed, error), "Cannot replace a directory with a settings file");
    check(std::filesystem::is_directory(folder), "Failed replacement must preserve the target directory");
    for (const auto &file : std::filesystem::directory_iterator(folder))
        check(utf8_path(file.path().filename()).find(".tmp-") == std::string::npos,
              "Temporary writes must be cleaned after failure");

    write(path, "[dlss]\nquality=99\nmodel_preset=-1\n[frame_generation]\nfactor=-4\ntarget_fps=10000\n"
                "[neural_rendering]\nenabled=true\nmodel_scale=NaN\npasses=0\nbottleneck_interval=5\n"
                "central_fraction=0.9\nwork_fraction=0.8\n[hdr]\npeak_nits=inf\npaper_white_nits=hello\n"
                "contrast=1.5\nvibrance=0.25junk\n[preview]\nnr_instance_limit=100\n");
    const auto malformed = load_settings(path);
    check(!malformed.warnings.empty(), "Malformed fields must report validation failures");
    check(malformed.settings.nr.enabled && malformed.settings.hdr.contrast == 1.5f,
          "Valid fields must survive independently");
    check(malformed.settings.nr.model_scale == Settings{}.nr.model_scale && malformed.settings.nr.passes == 1,
          "Invalid model dimensions/pass count must fall back");
    check(malformed.settings.nr.bottleneck_interval == 1 && malformed.settings.preview.nr_instance_limit == 1,
          "Invalid reuse and preview admission bounds must fall back");
    check(malformed.settings.nr.central_fraction < malformed.settings.nr.work_fraction,
          "Invalid compression ordering must be repaired");
    check(malformed.settings.dlss.quality == Settings{}.dlss.quality && malformed.settings.fg.factor == 2,
          "Invalid enumeration and signed factors must fall back");
    write(path, "[neural_rendering]\nfeedback=4\ndetail_strength=NaN\ncolour_strength=-1\n[nr_pass_1]\nstyle="
                "3\nintensity=0.75\n[nr_pass_8]\nskin=-4\ntone=0.25\n");
    const auto bad_profile = load_settings(path);
    check(!bad_profile.warnings.empty() && bad_profile.settings.nr.profile.style == 0 &&
              bad_profile.settings.nr.profile.intensity == .75f && bad_profile.settings.nr.feedback == 1 &&
              bad_profile.settings.nr.later_passes[6].profile.skin == -1 &&
              bad_profile.settings.nr.later_passes[6].profile.tone == .25f,
          "Invalid NR profile fields must restore independently without losing valid neighbours");
    NeuralRenderingSettings inherit;
    inherit.profile = {2, 1, .6f, .7f, 1.4f, -.2f, false};
    auto derived = nr_pass_profile(inherit, 1);
    check(derived == inherit.profile,
          "Inherited later passes must preserve full pass 1 profile (including local tone and skin)");
    inherit.later_passes[0].inherit = false;
    inherit.later_passes[0].profile.tone = .4f;
    check(nr_pass_profile(inherit, 1).tone == .4f, "Explicit later-pass tone must apply");
    const auto profile_path = folder / "NR-1.ini";
    check(save_nr_profile(profile_path, changed.nr, error), "NR profile save failed");
    const auto profile_text = read(profile_path);
    check(profile_text.find("[dlss]") == std::string::npos &&
              profile_text.find("runtime_id") == std::string::npos &&
              profile_text.find("pause_on_focus_loss") == std::string::npos,
          "NR profiles leaked unrelated settings");
    auto profile = changed.nr;
    profile.runtime_id = "310.9.16-compat";
    profile.enabled = false;
    profile.pause_on_focus_loss = true;
    profile.profile.style = 0;
    profile.passes = 1;
    check(load_nr_profile(profile_path, profile, error), "NR profile load failed");
    auto expected = changed.nr;
    expected.runtime_id = profile.runtime_id;
    expected.enabled = false;
    expected.pause_on_focus_loss = true;
    check(profile == expected, "NR profile lost tuning or changed runtime/focus/enabled state");
    const auto keep_profile = profile;
    write(profile_path, "[nr_profile]\nschema=1\n[nr_pass_1]\nintensity=NaN\n");
    check(!load_nr_profile(profile_path, profile, error) && profile == keep_profile,
          "Bad NR profile partially applied");
    write(profile_path, "[nr_profile]\nschema=999\n");
    check(!load_nr_profile(profile_path, profile, error) && profile == keep_profile,
          "Future NR profile was accepted");
    write(profile_path, "[neural_rendering]\npasses=2\n");
    check(!load_nr_profile(profile_path, profile, error) && profile == keep_profile,
          "Unrelated INI reset NR");
    write(path, "[xivrender]\nschema=999\n[neural_rendering]\nenabled=true\n");
    check(load_settings(path).settings == Settings{},
          "An unknown schema cannot partially apply future controls");
    write(path, "\xef\xbb\xbf[HDR]\ncontrast=1.25 ; user comment\n");
    check(load_settings(path).settings.hdr.contrast == 1.25f,
          "UTF-8 BOM and INI section case must be accepted");
    write(path, "[hdr]\ncontrast=1.25\ncontrast=broken\n");
    check(load_settings(path).settings.hdr.contrast == Settings{}.hdr.contrast,
          "An invalid duplicate must restore its field default");
}

void check_temporal() {
    using namespace xivrender;
    check(jitter_phase_count(2560, 3840) == 18, "Quality must receive 18 phases");
    check(jitter_phase_count(2258, 3840) == 24, "Balanced must receive 24 phases");
    check(jitter_phase_count(1920, 3840) == 32, "Performance must receive 32 phases");
    check(jitter_phase_count(3840, 3840) == 8, "DLAA must retain a temporal phase sequence");
    check(jitter_phase_count(0, 3840) == 0 && jitter_phase_count(1, 0) == 0,
          "Missing extents cannot invent phases");
    check(halton(1, 0) == 0.0f && halton(1, 1) == 0.0f, "Invalid Halton bases cannot loop or divide by zero");
    check(!mip_bias(0, 3840), "Missing render size cannot overwrite a sampler bias");
    check(std::abs(*mip_bias(1920, 3840) + 1.0f) < .00001f, "Performance automatic bias must be -1");
    check(*mip_bias(3840, 3840) == 0.0f, "DLAA automatic bias must be zero");
    TemporalSequence sequence;
    const auto first = sequence.sample(2560, 3840);
    check(first.phase == 0 && first.x >= -.5f && first.x <= .5f && first.y >= -.5f && first.y <= .5f,
          "Jitter must be in render-pixel units");
    check(sequence.sample(2560, 3840).phase == first.phase,
          "Sampling without an accepted render frame cannot advance jitter");
    check(sequence.commit(12) && !sequence.commit(12) && !sequence.commit(11),
          "Generated/repeated/out-of-order frames cannot advance phases");
    check(sequence.accepted_frames() == 1 && sequence.sample(2560, 3840).phase == 1,
          "Exactly one accepted frame must advance exactly one phase");
    for (unsigned i = 1; i < 18; ++i)
        check(sequence.commit(12 + i), "Distinct real frames must be accepted");
    check(sequence.sample(2560, 3840).phase == 0, "The full Quality sequence must wrap after 18 real frames");
    sequence.reset();
    check(sequence.commit(0) && sequence.accepted_frames() == 1, "Restart must allow a fresh frame-ID epoch");
}

void check_runtime_policies() {
    using namespace xivrender;
    Settings settings;
    settings.nr.enabled = true;
    check(nr_active(settings.nr, true) && !nr_active(settings.nr, false),
          "Focus loss must suppress requested NR");
    check(settings.nr.enabled, "Focus loss cannot mutate the saved NR enable preference");
    check(nr_active(settings.nr, true), "Focus recovery must restore the prior NR request");
    settings.nr.enabled = false;
    check(!nr_active(settings.nr, true), "Focus recovery cannot enable NR disabled by the user");
    settings.fg.factor = 6;
    MfgController controller;
    controller.request(settings.fg);
    check(controller.state().requested == 6 && !controller.state().active,
          "A 6X request is not proof of active MFG");
    controller.observe(6, true);
    check(controller.state().active && controller.state().observed == 6,
          "Actual accepted output must establish MFG factor");
    settings.fg.factor = 3;
    controller.request(settings.fg);
    check(!controller.state().active && controller.state().observed == 1,
          "Factor transitions must invalidate stale output telemetry");
    controller.observe(6, true);
    check(!controller.state().active, "Old-factor telemetry cannot revive stale factor state");
    controller.observe(3, true);
    settings.fg.backend = FrameGeneration::XeFG;
    controller.request(settings.fg);
    check(!controller.state().active,
          "Provider changes at the same factor must invalidate old-provider telemetry");
    settings.fg.factor = 6;
    controller.request(settings.fg);
    check(controller.state().requested == 4, "XeFG 5X/6X must remain explicitly experimental");
    settings.fg.experimental_xefg_5x_6x = true;
    controller.request(settings.fg);
    check(controller.state().requested == 6, "Experimental XeFG request must retain the requested 6X factor");
    controller.observe(4, false);
    check(!controller.state().active && controller.state().observed == 1,
          "Failed submission cannot claim pacing ownership");
    settings.fg.backend = FrameGeneration::Off;
    controller.request(settings.fg);
    check(controller.state().requested == 1 && !controller.state().active,
          "FG off must retain the full-rate ordinary path");
    check(output_buffer_bits(HdrOutput::Pq10) == 10 && output_buffer_bits(HdrOutput::ScRgb16Float) == 16,
          "Implemented output formats must report actual buffer precision");
    check(output_buffer_bits(HdrOutput::Pq12Requested) == 0,
          "A pending 12-bit display request must not masquerade as an implemented DXGI buffer");
}
} // namespace

int main() {
    const auto folder =
        std::filesystem::temp_directory_path() /
        ("xivrender-core-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        std::filesystem::create_directories(folder);
        check_shortcut();
        check_settings(folder);
        check_temporal();
        check_runtime_policies();
        {
            xivrender::pacing::Tracker tracker;
            for (unsigned i = 0; i < 60; ++i)
                tracker.record_ms(16.6667f);
            const auto smooth = tracker.snapshot();
            check(smooth.count == 60 && smooth.grade == xivrender::pacing::Snapshot::Grade::Smooth,
                  "Steady 60 FPS pacing should grade Smooth");
            check(smooth.jitter_ms < 0.01f && smooth.stutters == 0 && smooth.low_1pct_fps > 59.5f &&
                      smooth.low_1pct_fps < 60.5f,
                  "Steady 60 FPS pacing stats mismatch");
            tracker.record_ms(50.0f);
            tracker.record_ms(800.0f); // ignored pause
            const auto spiked = tracker.snapshot();
            check(spiked.count == 61 && spiked.stutters == 1 && spiked.max_ms == 50.0f && spiked.p99_ms == 50.0f,
                  "Injected spike/pause handling failed in pacing::Tracker");
        }
        {
            const auto put_u32 = [](std::vector<std::uint8_t> &b, std::size_t off, std::uint32_t v) {
                std::memcpy(b.data() + off, &v, sizeof(v));
            };
            std::vector<std::uint8_t> dof(4096, 0), atmos(4096, 0);
            // Wrong magic must be rejected cleanly.
            const auto invalid = xivrender::lightwarden::detail::parse_blocks(
                dof.data(), dof.size(), atmos.data(), atmos.size());
            check(!invalid.dof_bridge_valid && !invalid.atmos_valid, "Bad Lightwarden magics must be rejected");
            put_u32(dof, 256, 0x4853574Cu); // 'LWSH'
            put_u32(dof, 256 + 1244, 207);
            put_u32(dof, 256 + 2716, 1u); // FollowSceneSize
            put_u32(dof, 256 + 3744, 1u | 8u); // PostBeforeUi | PostScene
            put_u32(dof, 256 + 3748, 3u); // PostStatus = REST blocking
            put_u32(dof, 256 + 3768, 11u); // SceneStatus = second runtime blocked
            put_u32(dof, 256 + 3784, 1u); // Tonemap active
            put_u32(atmos, 0, 0x5441574Cu); // 'LWAT'
            put_u32(atmos, 588, 1u | 8u); // HdrOutput | HdrOwn
            put_u32(atmos, 680, 512u | 64u); // own active + PQ
            put_u32(atmos, 740, 1u); // DLSS installed
            put_u32(atmos, 756, (1u << 7) | 2u); // HDR10 active
            put_u32(atmos, 784, 1u); // LensStack accumulating
            const auto parsed = xivrender::lightwarden::detail::parse_blocks(
                dof.data(), dof.size(), atmos.data(), atmos.size());
            check(parsed.dof_bridge_valid && parsed.atmos_valid && parsed.addon_minor == 207 &&
                      parsed.follow_scene_size && parsed.post_before_ui && parsed.post_scene &&
                      parsed.rest_blocking && parsed.second_runtime_blocked && parsed.tonemap_active &&
                      parsed.hdr_output && parsed.hdr_own_flag && parsed.hdr_own_active &&
                      parsed.hdr_own_hdr10 && parsed.hdr_signal_pq && parsed.dlss_installed &&
                      parsed.lens_stack_accumulating,
                  "Lightwarden shared-memory parser mismatch");
            const auto marker_on = folder / "lw_on.txt";
            const auto marker_off = folder / "lw_off.txt";
            const auto marker_kv = folder / "lw_kv.txt";
            write(marker_on, "1\n");
            write(marker_off, "pending\n");
            write(marker_kv, "hdr_own=0\n");
            check(xivrender::lightwarden::marker_enabled(marker_on) &&
                      !xivrender::lightwarden::marker_enabled(marker_off) &&
                      !xivrender::lightwarden::marker_enabled(marker_kv),
                  "Lightwarden marker parser mismatch");
        }
        {
            const std::string cfg_text =
                "<FINAL FANTASY XIV Config File>\r\n"
                "<Display Settings>\r\n"
                "ScreenMode 2\r\n"
                "Fps 0\r\n"
                "FPSInActive 1\r\n"
                "<Graphics Settings>\r\n"
                "GraphicsRezoUpscaleType\t1\r\n"
                "DynamicRezoType 1\r\n"
                "DynamicRezoThreshold 60\r\n"
                "DynamicRezoEnableCutScene 0\r\n"
                "Gamma 50\r\n"
                "TextureFilterQuality_DX11 2\r\n"
                "TextureAnisotropicQuality_DX11 4\r\n"
                "LodType_DX11 0\r\n";
            const auto parsed = xivrender::ffxiv_config::parse_string(cfg_text);
            check(parsed.loaded && parsed.has_screen_mode && parsed.screen_mode == 2 &&
                      parsed.has_fps && parsed.fps == 0 && parsed.has_fps_inactive &&
                      parsed.fps_inactive == 1 && parsed.has_upscale_type &&
                      parsed.upscale_type == 1 && parsed.has_drs_type && parsed.drs_type == 1 &&
                      parsed.has_drs_threshold && parsed.drs_threshold == 60 &&
                      parsed.has_drs_cutscene && parsed.drs_cutscene == 0 &&
                      parsed.has_gamma && parsed.gamma == 50 &&
                      parsed.has_tex_filter && parsed.tex_filter == 2 &&
                      parsed.has_tex_aniso && parsed.tex_aniso == 4 &&
                      parsed.has_lod_type && parsed.lod_type == 0,
                  "FFXIV.cfg parser mismatch");
            const auto empty = xivrender::ffxiv_config::parse_string("# empty\n<Section>\n");
            check(!empty.loaded, "Empty FFXIV.cfg should not report loaded");
        }
        {
            const auto out_of_date = xivrender::diagnose_failure("NGX init failed", 0xbad0000cu);
            check(out_of_date.category == xivrender::FailureCategory::UnsupportedDriver && !out_of_date.retryable,
                  "0xBAD0000C should classify as non-retryable UnsupportedDriver");
            const auto invalid_param = xivrender::diagnose_failure("NGX error", 0xbad00005u);
            check(invalid_param.category != xivrender::FailureCategory::UnsupportedDriver,
                  "0xBAD00005 (InvalidParameter) must not classify as UnsupportedDriver");
            const auto dev_removed = xivrender::diagnose_failure("D3D12 device removed during reset", 0x887a0005u);
            check(dev_removed.category == xivrender::FailureCategory::TransientRuntime && dev_removed.retryable,
                  "Device removed / reset should classify as retryable TransientRuntime");
        }
        {
            void *orig_fn = reinterpret_cast<void *>(0x1111);
            void *ours_fn = reinterpret_cast<void *>(0x2222);
            void *foreign_fn = reinterpret_cast<void *>(0x3333);
            void *slot = orig_fn;
            xivrender::PointerLease lease;
            check(lease.acquire(&slot, orig_fn, ours_fn) && slot == ours_fn,
                  "PointerLease::acquire failed");
            // Simulate a foreign addon chaining over our slot.
            slot = foreign_fn;
            check(!lease.release() && lease.slot == &slot && slot == foreign_fn,
                  "PointerLease::release must retain slot and return false when foreign hook is present");
            // Once foreign hook unloads, release restores orig_fn and clears slot.
            slot = ours_fn;
            check(lease.release() && lease.slot == nullptr && slot == orig_fn,
                  "PointerLease::release must restore original when uncontested");
        }
        {
            // Complete settings profile omitting the 5 newly optional keys must load cleanly.
            const auto legacy_path = folder / "legacy_profile.ini";
            std::string error;
            check(xivrender::save_settings(legacy_path, xivrender::Settings{}, error),
                  "Failed to save baseline settings profile");
            std::string text = read(legacy_path);
            for (const char *drop : {"ui_scale=", "native_jitter=", "dynamic_min_factor=",
                                     "dynamic_max_factor=", "ui_white_nits="}) {
                auto pos = text.find(drop);
                while (pos != std::string::npos) {
                    auto end = text.find('\n', pos);
                    text.erase(pos, end == std::string::npos ? text.size() - pos : end - pos + 1);
                    pos = text.find(drop, pos);
                }
            }
            write(legacy_path, text);
            const auto loaded = xivrender::load_settings(legacy_path, true);
            for (const auto &w : loaded.warnings)
                check(w.find("Incomplete settings profile") == std::string::npos,
                      "Legacy profile missing optional keys was rejected as incomplete");
        }
        {
            check(!xivrender::process_shutting_down(),
                  "process_shutting_down() must return false during normal execution");
            bool hags_supported = false, hags_enabled = false;
            const bool hags_ok = xivrender::system_audit::detail::query_live_hags(0, hags_supported, hags_enabled);
            if (hags_ok && hags_enabled)
                check(hags_supported, "HAGS enabled must imply HAGS supported");
            xivrender::system_audit::AuditContext actx{};
            actx.vendor_id = 0x10DEu;
            const auto report = xivrender::system_audit::detail::run_audit_sync(actx);
            for (const auto &c : report.checks) {
                check(c.name != "Windows Game Mode", "Windows Game Mode check should be removed");
                check(c.value != "Default / Unavailable", "Unavailable HAGS row should be omitted");
            }
        }
        check(std::filesystem::weakly_canonical(folder).parent_path() ==
                  std::filesystem::weakly_canonical(std::filesystem::temp_directory_path()),
              "Test cleanup escaped its temporary parent");
        std::filesystem::remove_all(folder);
        std::cout << "PASS: settings round-trip/validation/atomic replacement, temporal phases, focus and "
                     "requested/observed MFG policies\n";
        return 0;
    } catch (const std::exception &error) {
        // Leave fixtures on failure so a failed atomic-replacement check can be inspected.
        std::cerr << "FAIL: " << error.what() << " (fixtures: " << xivrender::utf8_path(folder) << ")\n";
        return 1;
    }
}
