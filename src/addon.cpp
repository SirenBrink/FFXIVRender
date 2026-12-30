#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>
#include <MinHook.h>
#include "xivrender/video_hdr.hpp"
#include "xivrender/app.hpp"
#include "xivrender/render_status.hpp"
#include "xivrender/process_modules.hpp"
#include "xivrender/local_dlss.hpp"
#include "xivrender/native_nr.hpp"
#include "xivrender/nr_shortcut.hpp"
#include "xivrender/hdr.hpp"
#include "xivrender/screenshots.hpp"
#include "xivrender/screenshot_trigger.hpp"
#include "xivrender/preview.hpp"
#include "xivrender/preview_effects.hpp"
#include "xivrender/ngx_lifecycle.hpp"
#include "xivrender/frame_generation.hpp"
#include "xivrender/rest_phase.hpp"
#include "xivrender/fg_diagnostics.hpp"
#include "xivrender/fg_policy.hpp"
#include "xivrender/gpu_telemetry.hpp"
#include "xivrender/lightwarden_compat.hpp"
#include "xivrender/vram_guard.hpp"
#include "xivrender/overlay.hpp"
#include "xivrender/native_dlss.hpp"
#include "xivrender/ffxiv_signatures.hpp"
#include "xivrender/ffxiv_hooks.hpp"
#include "xivrender/runtime_bundle.hpp"
#include "xivrender/depth.hpp"
#include "xivrender/mip_bias.hpp"
#include "xivrender/trace.hpp"
#include "xivrender/utf8_path.hpp"
#include "xivrender/frame_pacing.hpp"
#include "xivrender/system_audit.hpp"
#include "xivrender/process_shutdown.hpp"
#include <windows.h>
#include <psapi.h>
#include <wrl/client.h>
#include <mutex>
#include <fstream>
#include <vector>
#include <atomic>
#include <filesystem>
#include <algorithm>
#include <array>
#include <cctype>
#include <bcrypt.h>
namespace xivrender {
namespace {
struct Application {
    std::mutex mutex, log_mutex;
    Settings settings;
    Status status;
    std::filesystem::path root, config;
    std::atomic<bool> rescan{false}, stopping{false};
    std::atomic<std::uint64_t> epoch{1};
    std::ofstream logfile;
    ULONGLONG heartbeat = 0;
    bool native_allowed = false;
    bool preview_allowed = false;
    HWND main_window = nullptr;
    reshade::api::swapchain *main_chain = nullptr;
};
Application &app() {
    static auto *value = new Application;
    return *value;
}
void configure_logging(bool enabled) {
    std::lock_guard lock(app().log_mutex);
    fg::diagnostics::set_enabled(enabled);
    if (!enabled && app().logfile.is_open()) app().logfile.close();
}
std::filesystem::path module_path(HMODULE module) {
    std::wstring result(32768, L'\0');
    const auto n = GetModuleFileNameW(module, result.data(), DWORD(result.size()));
    if (!n || n >= result.size())
        return {};
    result.resize(n);
    return result;
}
bool conflicting_addon() {
    std::vector<HMODULE> modules;
    DWORD error = 0;
    if (!process_modules(modules, error))
        return true;
    for (auto module : modules) {
        if (GetProcAddress(module, "OptiScaler_ExternalHudlessVersion") ||
            GetProcAddress(module, "OptiScaler_GetHudlessAPI"))
            return true;
        const auto name = module_path(module).filename().wstring();
        if (_wcsicmp(name.c_str(), L"FFXIVOptiScalerCompanion.dll") == 0)
            return true;
        if (name.size() >= 6 && _wcsnicmp(name.c_str(), L"renodx", 6) == 0 &&
            (_wcsicmp(module_path(module).extension().c_str(), L".addon64") == 0 ||
             _wcsicmp(module_path(module).extension().c_str(), L".addon") == 0))
            return true;
    }
    return false;
}
void discover() {
    auto &a = app();
    if (a.stopping)
        return;
    const auto exe = module_path(nullptr);
    std::vector<std::uint8_t> bytes;
    {
        std::ifstream input(exe, std::ios::binary | std::ios::ate);
        if (input) {
            const auto pos = input.tellg();
            if (pos > 0) {
                bytes.resize(static_cast<std::size_t>(pos));
                input.seekg(0, std::ios::beg);
                if (!input.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
                    bytes.clear();
            }
        }
    }
    const auto report = ffxiv::inspect_executable(bytes);
    // Gate character previews on the verified CharaView accessor signature
    // (which encodes the exact +0x2C8 RenderTargetManager offset and validates
    // the writable global pointer) rather than a single hardcoded EXE SHA-256.
    a.preview_allowed = report.previews;
    if (!a.preview_allowed)
        preview::set_blocked_reason("Preview processing disabled: game layout needs verification");
    log_message(a.preview_allowed ? "Preview layout verified via CharaView accessor signature"
                                  : "Preview processing disabled: game layout needs verification");
    auto status = status_snapshot();
    status.signatures = report.quality && report.jitter ? "Quality and jitter signatures verified"
                                                        : "Required native signatures are unavailable";
    for (const auto &line : report.evidence)
        log_message(line);
    for (const auto &line : report.errors)
        log_message(line);
    const auto bundle = runtime::InspectBundle(a.root / L"XIVRender" / L"runtime");
    status.runtime = bundle.summary;
    // Manifest presence does not activate Streamline. Its owned presentation
    // bridge is a separate milestone and cannot be inferred from DLL versions.
    status.phase = "Native DLSS adapter";
    if (conflicting_addon()) {
        status.conflict = true;
        status.message = "Another upscaler controller is active; restart with one controller";
        a.native_allowed = false;
    } else if (report.quality && report.jitter) {
        std::string error;
        if (ffxiv::install_hooks(report, bytes, error)) {
            a.native_allowed = true;
            status.native_quality = true;
            status.message = "FFXIV native quality and jitter adapter ready";
        } else {
            a.native_allowed = false;
            status.conflict = true;
            status.message = error;
        }
    } else {
        a.native_allowed = false;
        status.message = "Native DLSS retained; addon controls disabled for this executable";
    }
    if (!a.native_allowed) status.dlss_startup = status.message;
    update_status(status);
    log_message(status.message);
}
void on_pipeline(reshade::api::device *device, reshade::api::pipeline_layout, uint32_t count,
                 const reshade::api::pipeline_subobject *objects, reshade::api::pipeline pipeline) {
    if (!app().native_allowed || device->get_api() != reshade::api::device_api::d3d11)
        return;
    for (unsigned i = 0; i < count; ++i) {
        if (objects[i].type == reshade::api::pipeline_subobject_type::pixel_shader && objects[i].count) {
            const auto &shader = *static_cast<const reshade::api::shader_desc *>(objects[i].data);
            hdr::tag(reinterpret_cast<ID3D11PixelShader *>(pipeline.handle), shader.code, shader.code_size);
        } else if (objects[i].type == reshade::api::pipeline_subobject_type::vertex_shader && objects[i].count) {
            const auto &shader = *static_cast<const reshade::api::shader_desc *>(objects[i].data);
            hdr::tag_vertex(reinterpret_cast<ID3D11VertexShader *>(pipeline.handle), shader.code, shader.code_size);
        }
    }
}
void on_command_list(reshade::api::command_list *list) {
    if (app().stopping || !app().native_allowed ||
        list->get_device()->get_api() != reshade::api::device_api::d3d11)
        return;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    auto *native = reinterpret_cast<IUnknown *>(list->get_native());
    if (native && SUCCEEDED(native->QueryInterface(IID_PPV_ARGS(&context)))) {
        std::string error;
        if (!hdr::attach(context.Get(), error) && error != "HDR context belongs to another native device")
            log_message(error);
    }
}
void on_device(reshade::api::device *device) {
    if (app().stopping || !app().native_allowed || device->get_api() != reshade::api::device_api::d3d11)
        return;
    native_dlss::poll();
}
void on_swapchain(reshade::api::swapchain *chain, bool) {
    if (chain->get_device()->get_api() != reshade::api::device_api::d3d11)
        return;
    auto &a = app();
    const auto window = static_cast<HWND>(chain->get_hwnd());
    DWORD pid = 0;
    if (a.main_window && !IsWindow(a.main_window))
        a.main_window = nullptr;
    RECT client{};
    if (!hdr::matches_output_window(window) || !GetClientRect(window, &client) || client.right - client.left < 640 ||
        client.bottom - client.top < 360)
        return;
    if (!window || !IsWindow(window) || !GetWindowThreadProcessId(window, &pid) ||
        pid != GetCurrentProcessId() || (a.main_window && a.main_window != window))
        return;
    a.main_window = window;
    {
        std::lock_guard lock(a.mutex);
        a.main_chain = chain;
    }
    auto *d3d11_device = reinterpret_cast<ID3D11Device *>(chain->get_device()->get_native());
    gpu_telemetry::attach(d3d11_device);
    if (settings_snapshot().vram_emergency_mip_cap)
        vram_guard::attach(d3d11_device);
    if (a.native_allowed) {
        auto *device = reinterpret_cast<ID3D11Device *>(chain->get_device()->get_native());
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
        device->GetImmediateContext(&context);
        std::string error;
        if (!hdr::attach(context.Get(), error) && error != "HDR context belongs to another native device")
            log_message(error);
    }
    if (a.native_allowed)
        native_nr::attach_device(reinterpret_cast<ID3D11Device *>(chain->get_device()->get_native()));
    if (a.native_allowed && !mip::is_attached())
        native_dlss::attach_device(reinterpret_cast<ID3D11Device *>(chain->get_device()->get_native()));
    const auto desc = chain->get_device()->get_resource_desc(chain->get_back_buffer(0));
    modify_status([&](Status &status) {
        status.display_width = desc.texture.width;
        status.display_height = desc.texture.height;
    });
}
void log_summary(const char *reason) {
    if (!fg::diagnostics::enabled()) return;
    const auto s = status_snapshot();
    const auto nr = native_nr::snapshot();
    log_message(std::string("Session summary (") + reason + "): creates=" + std::to_string(s.creates) +
                ", evaluations=" + std::to_string(s.evaluations) +
                ", failures=" + std::to_string(s.failures) + ", presents=" + std::to_string(s.real_presents) +
                ", input=" + std::to_string(s.render_width) + "x" + std::to_string(s.render_height) +
                ", output=" + std::to_string(s.output_width) + "x" + std::to_string(s.output_height) +
                ", target jitter phases=" + std::to_string(s.jitter_phases) +
                ", mip bias=" + std::to_string(s.mip_bias) +
                ", sampler variants=" + std::to_string(mip::sampler_creations()) +
                ", depth=" + depth::status() + ", NR runtime=" + nr.active_runtime +
                ", NR applied=" + std::to_string(nr.applied) + ", NR skipped=" + std::to_string(nr.skipped) +
                ", NR paced=" + std::to_string(nr.paced) + ", NR failures=" + std::to_string(nr.failures));
    if (settings_snapshot().hdr.enabled)
        log_message("HDR summary: " + hdr::status());
    const auto fg_status = fg::status();
    const auto fg_config = settings_snapshot().fg;
    log_message("Rendering status (XIVRender 0.5.9; process=" + std::to_string(GetCurrentProcessId()) +
                "): " + rendering_status::summary(s, nr, settings_snapshot().nr.enabled,
                                                  fg_status.message, GetTickCount64()));
    log_message("DLSS runtime policy: " + local_dlss::status());
    if (fg::output_requested())
        log_message("FG summary: " + fg_status.message + ", active=" + std::to_string(fg_status.active) +
                    ", factor=" + std::to_string(fg_status.factor) +
                    ", real=" + std::to_string(fg_status.real_frames) + ", displayed=" +
                    std::to_string(fg_status.displayed) + ", failures=" + std::to_string(fg_status.failures) +
                    ", latency=" + fg_status.latency_name +
                    ", dynamic requested=" + std::to_string(fg_config.dynamic) +
                    ", target fps=" + std::to_string(fg_config.target_fps) +
                    ", output cap=" + std::to_string(fg_config.max_output_fps) +
                    ", REST captures=" + std::to_string(fg_status.rest_captures) +
                    ", native dynamic=" + std::to_string(fg_status.native_dynamic) +
                    ", provider=" + std::to_string(unsigned(fg_status.provider)) +
                    ", live changes=" + std::to_string(fg_status.provider_changes) +
                    ", transition=" + fg_status.transition + ", last error=" + fg_status.last_error);
    if (fg::output_requested()) {
        const auto memory = fg::memory_usage();
        log_message("FG memory: gpu_available=" + std::to_string(memory.gpu_available) +
                    ", local_bytes=" + std::to_string(memory.local_bytes) +
                    ", local_budget=" + std::to_string(memory.local_budget) +
                    ", nonlocal_bytes=" + std::to_string(memory.nonlocal_bytes) +
                    ", nonlocal_budget=" + std::to_string(memory.nonlocal_budget) +
                    ", process_available=" + std::to_string(memory.process_available) +
                    ", process_private=" + std::to_string(memory.process_private) + ", working_set=" +
                    std::to_string(memory.working_set) + ", handles=" + std::to_string(memory.handles));
        const auto timing = fg::take_performance();
        constexpr const char *names[]{"output preparation", "capture lock",   "present lock",
                                      "transport",          "SDK Present",    "input retirement",
                                      "simulation sleep",   "native SR lock", "native SR evaluate",
                                      "NR transaction"};
        for (unsigned index = 0; index < timing.stages.size(); ++index) {
            const auto &stage = timing.stages[index];
            if (stage.samples)
                log_message(std::string("FG CPU (") + names[index] +
                            "): samples=" + std::to_string(stage.samples) +
                            ", mean_ms=" + std::to_string(stage.total_ms / double(stage.samples)) +
                            ", maximum_ms=" + std::to_string(stage.maximum_ms) +
                            ", over_100_ms=" + std::to_string(stage.over_100_ms));
        }
        log_message(
            "FG application latency queries: set_max=" + std::to_string(timing.presentation_queries[0]) +
            ", get_max=" + std::to_string(timing.presentation_queries[1]) +
            ", waitable_handle=" + std::to_string(timing.presentation_queries[2]) +
            ", frame_statistics=" + std::to_string(timing.presentation_queries[3]) +
            ", present_count=" + std::to_string(timing.presentation_queries[4]));
        const auto &requests = timing.present_requests;
        if (requests.copy_ready + requests.copy_pending)
            log_message("FG Present requests: interval_0=" + std::to_string(requests.intervals[0]) +
                        ", interval_1=" + std::to_string(requests.intervals[1]) +
                        ", interval_2=" + std::to_string(requests.intervals[2]) +
                        ", interval_3=" + std::to_string(requests.intervals[3]) +
                        ", interval_4=" + std::to_string(requests.intervals[4]) +
                        ", interval_other=" + std::to_string(requests.intervals[5]) +
                        ", flags_or=" + std::to_string(requests.flags_any) +
                        ", flags_and=" + std::to_string(requests.flags_all) +
                        ", copy_ready_at_entry=" + std::to_string(requests.copy_ready) +
                        ", copy_pending_at_entry=" + std::to_string(requests.copy_pending) +
                        ", slow_threshold_ms=" + std::to_string(fg::PresentRequests::slow_threshold_ms) +
                        ", slow=" + std::to_string(requests.slow) +
                        ", slow_with_copy_ready=" + std::to_string(requests.slow_copy_ready));
        if (fg_status.rate_measured)
            log_message("FG observed rate: ratio=" + std::to_string(fg_status.observed_ratio) +
                        ", real_fps=" + std::to_string(fg_status.real_fps) +
                        ", displayed_fps=" + std::to_string(fg_status.displayed_fps));
    }
    if (fg::output_requested())
        log_message("FG input summary: " + fg_status.input_status +
                    ", simulation=" + std::to_string(fg_status.simulation_frames) +
                    ", cameras=" + std::to_string(fg_status.camera_samples) +
                    ", valid cameras=" + std::to_string(fg_status.valid_cameras) +
                    ", captures=" + std::to_string(fg_status.captured_frames) +
                    ", missing=" + std::to_string(fg_status.missing_cameras) +
                    ", invalid=" + std::to_string(fg_status.invalid_cameras) +
                    ", overflow=" + std::to_string(fg_status.camera_overflows) +
                    ", stale=" + std::to_string(fg_status.stale_inputs) +
                    ", overwritten=" + std::to_string(fg_status.overwritten_inputs) +
                    ", resets=" + std::to_string(fg_status.history_resets) +
                    ", age=" + std::to_string(fg_status.input_age));
}
void destroy_swapchain(reshade::api::swapchain *chain, bool resize) {
    auto &a = app();
    {
        std::lock_guard lock(a.mutex);
        if (chain != a.main_chain)
            return;
        if (!resize)
            a.main_chain = nullptr;
    }
    fg::diagnostics::Scope phase(resize ? "reshade.resize" : "shutdown.reshade_swapchain");
    ffxiv::finish_frame();
    preview::tick();
    log_summary(resize ? "swapchain resize" : "main swapchain destroyed");
    if (!resize) {
        // Release our retained immediate context before ReShade releases its
        // last device/manager reference. Otherwise unload can be held in a cycle.
        {
            fg::diagnostics::Scope nr_phase("shutdown.native_nr");
            native_nr::shutdown();
        }
        mip::detach();
        depth::reset();
    }
}
void on_present(reshade::api::command_queue *, reshade::api::swapchain *chain, const reshade::api::rect *,
                const reshade::api::rect *, uint32_t, const reshade::api::rect *) {
    auto &a = app();
    if (a.stopping)
        return;
    bool matches_main = false;
    {
        std::lock_guard lock(a.mutex);
        matches_main = (a.main_chain == chain);
    }
    if (!matches_main) {
        on_swapchain(chain, false);
        std::lock_guard lock(a.mutex);
        if (a.main_chain != chain)
            return;
    }
    fg::diagnostics::Scope phase("reshade.present_callback");
    if (hdr::video::in_frame() && chain->get_device()->get_api() == reshade::api::device_api::d3d11)
        hdr::before_overlay(reinterpret_cast<ID3D11Texture2D *>(chain->get_current_back_buffer().handle));
    gpu_telemetry::sample();
    ffxiv::finish_frame();
    // Redetection does not replace installed hooks while the renderer is live.
    native_nr::service();
    if (a.rescan.exchange(false)) {
        const auto bundle = runtime::InspectBundle(a.root / L"XIVRender" / L"runtime");
        modify_status([&](Status &status) {
            status.runtime = bundle.summary + "; file check complete (no runtime reload)";
        });
        log_message("Runtime file check complete; no DLL reload, quality request or hook change");
    }
    if (a.native_allowed)
        native_dlss::poll();
    static LARGE_INTEGER fps_freq{};
    static LARGE_INTEGER fps_window_start{};
    static std::uint64_t fps_window_frames = 0;
    static float fps_smoothed = 0.0f;
    if (fps_freq.QuadPart == 0)
        QueryPerformanceFrequency(&fps_freq);
    LARGE_INTEGER fps_now{};
    QueryPerformanceCounter(&fps_now);
    if (fps_window_start.QuadPart == 0) {
        fps_window_start = fps_now;
        fps_window_frames = 0;
    } else {
        ++fps_window_frames;
        const double elapsed_s = double(fps_now.QuadPart - fps_window_start.QuadPart) / double(fps_freq.QuadPart);
        if (elapsed_s >= 0.5) {
            const float instant = float(double(fps_window_frames) / elapsed_s);
            fps_smoothed = fps_smoothed > 0.0f ? (fps_smoothed * 0.4f + instant * 0.6f) : instant;
            fps_window_start = fps_now;
            fps_window_frames = 0;
        }
    }
    modify_status([&](Status &status) {
        ++status.real_presents;
        if (fps_smoothed > 0.0f)
            status.real_fps = fps_smoothed;
    });
    pacing::record_present();
    lightwarden::poll_live();
    const auto now = GetTickCount64();
    if (now - a.heartbeat >= 15000) {
        a.heartbeat = now;
        log_summary("periodic");
    }
}
bool game_effects(reshade::api::effect_runtime *runtime) {
    return !preview::effects::private_call() &&
        runtime->get_device()->get_api() == reshade::api::device_api::d3d11 &&
        hdr::matches_output_window(static_cast<HWND>(runtime->get_hwnd()));
}
void rest_technique(reshade::api::effect_runtime *r, reshade::api::effect_technique technique,
                    reshade::api::command_list *c, reshade::api::resource_view target,
                    reshade::api::resource_view) {
    if (!game_effects(r)) return;
    const auto frame = rest::frame();
    if (!frame || r->get_device()->get_api() != reshade::api::device_api::d3d11) return;
    char name[128]{};
    r->get_technique_name(technique, name);
    if (std::string_view(name) != "OptiScaler_Hudless" && std::string_view(name) != "XIVRender_Hudless") return;
    auto context = reinterpret_cast<ID3D11DeviceContext *>(c->get_native());
    // A deferred recording has not executed yet; copying it on the immediate
    // context would capture an unrelated frame. Leave native isolation active.
    if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
    const auto resource = r->get_device()->get_resource_from_view(target);
    fg::rest_capture(reinterpret_cast<ID3D11Texture2D *>(resource.handle), frame);
}
void reload_effects(reshade::api::effect_runtime *r) {
    if (!game_effects(r)) return;
    rest::begin(0);
    depth::reload_runtime(r);
}
void init_effects(reshade::api::effect_runtime *r){if (game_effects(r)) depth::initialize_runtime(r);}
void destroy_effects(reshade::api::effect_runtime *r){if (game_effects(r)) depth::forget_runtime(r);}
void begin_effects(reshade::api::effect_runtime *r, reshade::api::command_list *c,
                   reshade::api::resource_view v, reshade::api::resource_view s) {
    if (!game_effects(r)) return;
    mip::update(false, 0, 0);
    if (hdr::active() || fg::output_requested()) {
        const auto resource = r->get_device()->get_resource_from_view(v);
        auto *texture = reinterpret_cast<ID3D11Texture2D *>(resource.handle);
        bool skip_pre_tonemap = false;
        if (lightwarden::present() && texture) {
            D3D11_TEXTURE2D_DESC desc{};
            texture->GetDesc(&desc);
            // Lightwarden Pass 1 runs pre-tonemap on the linear float light buffer.
            // Ignore it for post-tonemap HDR/FG effect capture; Pass 2 targets UNORM.
            if (!lightwarden::is_display_unorm_format(desc.Format))
                skip_pre_tonemap = true;
        }
        if (!skip_pre_tonemap) {
            hdr::begin_effects(texture, rest::frame() != 0);
            fg::before_effects(texture);
        }
    }
    depth::begin_effects(r, c, v, s);
    fg::diagnostics::event("reshade.effects.begin");
}
void end_effects(reshade::api::effect_runtime *r, reshade::api::command_list *c,
                 reshade::api::resource_view v, reshade::api::resource_view s) {
    if (!game_effects(r)) return;
    hdr::end_effects();
    // Effects that run at present time belong to the video's picture; ReShade's menu does not.
    if (hdr::video::in_frame())
        hdr::before_overlay(
            reinterpret_cast<ID3D11Texture2D *>(r->get_device()->get_resource_from_view(v).handle));
    // When Lightwarden replaces REST ("Draw ReShade's effects before the game's UI"),
    // end_effects on the display UNORM target before full-screen UI draws IS the finished HUDless frame.
    // Guard with !hdr::ui_drawn_this_frame(desc.Width, desc.Height) so offscreen portrait draws
    // never block capture, while post-UI Present-time effects never pollute FG's HUDless texture.
    if (lightwarden::present() && fg::output_requested()) {
        // Never fall back to a Present counter when 00_XIVRenderPhase is loaded
        // (it intentionally zeroes rest::frame() at Present to reject post-UI captures).
        const auto rest_f = rest::frame();
        const auto frame = rest_f ? rest_f : (!rest::phase_module() ? fg::active_rest_frame() : 0u);
        if (frame && r->get_device()->get_api() == reshade::api::device_api::d3d11) {
            auto *context = reinterpret_cast<ID3D11DeviceContext *>(c->get_native());
            if (context && context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
                const auto resource = r->get_device()->get_resource_from_view(v);
                auto *texture = reinterpret_cast<ID3D11Texture2D *>(resource.handle);
                if (texture) {
                    D3D11_TEXTURE2D_DESC desc{};
                    texture->GetDesc(&desc);
                    if (lightwarden::is_display_unorm_format(desc.Format) &&
                        !hdr::ui_drawn_this_frame(desc.Width, desc.Height))
                        fg::rest_capture(texture, frame);
                }
            }
        }
    }
    fg::diagnostics::event("reshade.effects.end");
    fg::diagnostics::SlowScope phase("reshade.effects_restore");
    depth::end_effects(r, c, v, s);
    const auto cfg = settings_snapshot();
    const auto state = status_snapshot();
    mip::update(app().native_allowed && cfg.dlss.enabled && cfg.dlss.automatic_mip_bias, state.render_width,
                state.display_width);
}
} // namespace
Settings settings_snapshot() {
    std::lock_guard lock(app().mutex);
    return app().settings;
}
void enforce_fg_priority(Settings &s) {
    if (!s.fg.enabled || s.fg.backend == FrameGeneration::Off)
        return;
    // FG takes priority: automatically switch incompatible 16-bit scRGB HDR to 10-bit PQ.
    if (s.hdr.enabled && s.hdr.output == HdrOutput::ScRgb16Float &&
        !fg::supported_format(s.fg.backend, DXGI_FORMAT_R16G16B16A16_FLOAT, true, s.fg.fsr_mfg)) {
        s.hdr.output = HdrOutput::Pq10;
    }
}
bool preview_preset_conflict(const Settings &s) {
    return s.dlss.enabled &&
           (s.dlss.model_preset == DlssModelPreset::L || s.dlss.model_preset == DlssModelPreset::M);
}
void apply_preview_settings(const Settings &s) {
    const bool conflict = preview_preset_conflict(s);
    const bool allow = app().native_allowed && app().preview_allowed && s.preview.dlss;
    preview::set_taau_fallback(allow && conflict,
                               "Preview 2X TAAU active (DLSS Preset L/M compatibility)");
    preview::configure(allow, s.preview.nr_instance_limit);
    preview::effects::configure(allow && s.preview.effects);
}
Settings effective_hdr_settings(Settings s) {
    if (lightwarden::hdr_deferred() || hdr::external_passthrough())
        s.hdr.enabled = false;
    return s;
}
void request_settings(const Settings &desired) {
    auto normalized = desired;
    normalize_settings(normalized);
    enforce_fg_priority(normalized);
    Settings previous;
    {
        std::lock_guard lock(app().mutex);
        previous = app().settings;
        app().settings = normalized;
    }
    const auto effective = effective_hdr_settings(normalized);
    if (previous.logging != normalized.logging) configure_logging(normalized.logging);
    if (previous.vram_emergency_mip_cap != normalized.vram_emergency_mip_cap) {
        vram_guard::set_enabled(normalized.vram_emergency_mip_cap);
        if (normalized.vram_emergency_mip_cap) {
            reshade::api::swapchain *chain = nullptr;
            {
                std::lock_guard lock(app().mutex);
                chain = app().main_chain;
            }
            if (chain) {
                auto *d3d11_device = reinterpret_cast<ID3D11Device *>(chain->get_device()->get_native());
                vram_guard::attach(d3d11_device);
            }
        }
    }
    // Re-emit the current blocker even if logging was off during discovery.
    // This is a snapshot only: logging changes must not reset rendering.
    if (normalized.logging && !previous.logging) log_summary("logging enabled");
    if (previous.hdr != normalized.hdr || previous.fg != normalized.fg)
        hdr::configure(effective);
    if (previous.preview != normalized.preview || previous.dlss != normalized.dlss)
        apply_preview_settings(normalized);
    if (previous.hdr.enabled != normalized.hdr.enabled ||
        previous.hdr.screenshot_enabled != normalized.hdr.screenshot_enabled ||
        previous.hdr.screenshot_profile != normalized.hdr.screenshot_profile)
        screenshots::configure(effective.hdr.enabled && effective.hdr.screenshot_enabled,
                               effective.hdr.screenshot_profile == ScreenshotProfile::IccOnlyPq);
    if (previous.fg != normalized.fg || previous.dlss != normalized.dlss || previous.hdr != normalized.hdr)
        fg::configure(effective);
    if (previous.dlss != normalized.dlss) {
        ffxiv::finish_frame();
        const auto epoch = ++app().epoch;
        log_message("DLSS request#" + std::to_string(epoch) +
                    ": enabled=" + std::to_string(normalized.dlss.enabled) +
                    ", quality=" + quality_name(normalized.dlss.quality) +
                    ", model=" + model_name(normalized.dlss.model_preset) +
                    ", automatic mip=" + std::to_string(normalized.dlss.automatic_mip_bias));
        ffxiv::settings_changed();
    }
    if (previous.nr.enabled != normalized.nr.enabled || previous.nr.runtime_id != normalized.nr.runtime_id)
        log_message("NR request: enabled=" + std::to_string(normalized.nr.enabled) + ", runtime=" +
                    normalized.nr.runtime_id + ", model_scale=" + std::to_string(normalized.nr.model_scale) +
                    ", passes=" + std::to_string(normalized.nr.passes) +
                    ", profile=" + std::to_string(normalized.nr.profile.style) +
                    ", feedback=" + std::to_string(normalized.nr.feedback) +
                    ", foveated=" + std::to_string(normalized.nr.foveated) +
                    ", pause_unfocused=" + std::to_string(normalized.nr.pause_on_focus_loss));
    if (previous.nr.enabled != normalized.nr.enabled)
        native_nr::enabled_changed(normalized.nr.enabled);
}
std::uint64_t trace_epoch() {
    return app().epoch.load(std::memory_order_acquire);
}
Status status_snapshot() {
    std::lock_guard lock(app().mutex);
    return app().status;
}
void update_status(const Status &value) {
    std::lock_guard lock(app().mutex);
    app().status = value;
}
Status modify_status(const std::function<void(Status &)> &change) {
    std::lock_guard lock(app().mutex);
    change(app().status);
    return app().status;
}
void log_message(const std::string &text) {
    if (!fg::diagnostics::enabled()) return;
    std::lock_guard lock(app().log_mutex);
    if (!fg::diagnostics::enabled()) return;
    fg::diagnostics::event("application", 0, 0, 0, 0, 0, text.c_str());
    reshade::log::message(reshade::log::level::info, ("XIVRender: " + text).c_str());
    if (!app().root.empty()) {
        if (!app().logfile.is_open())
            app().logfile.open(app().root / L"XIVRender.log", std::ios::app);
        LARGE_INTEGER qpc{};
        QueryPerformanceCounter(&qpc);
        app().logfile << GetTickCount64() << " qpc=" << qpc.QuadPart << " tid=" << GetCurrentThreadId() << " "
                      << text << '\n';
        app().logfile.flush();
    }
}
bool save_nr_slot(unsigned slot, const NeuralRenderingSettings &nr, std::string &error) {
    if (slot < 1 || slot > 8) {
        error = "Invalid NR profile slot";
        return false;
    }
    return save_nr_profile(app().root / L"XIVRender/profiles" / ("NR-" + std::to_string(slot) + ".ini"), nr,
                           error);
}
bool load_nr_slot(unsigned slot, NeuralRenderingSettings &nr, std::string &error) {
    if (slot < 1 || slot > 8) {
        error = "Invalid NR profile slot";
        return false;
    }
    return load_nr_profile(app().root / L"XIVRender/profiles" / ("NR-" + std::to_string(slot) + ".ini"), nr,
                           error);
}
namespace {
constexpr std::array<const char *, 4> kBuiltinNrPresets{
    "Built-in: Balanced 1-Pass",
    "Built-in: Crisp 2-Pass (A + B)",
    "Built-in: Natural Subtle",
    "Built-in: Performance (Pre-SR)",
};
bool valid_preset_name(const std::string &name) {
    if (name.empty() || name.size() > 64)
        return false;
    if (name.front() == ' ' || name.back() == ' ' || name.back() == '.')
        return false;
    if (name == "." || name == "..")
        return false;
    for (unsigned char c : name) {
        if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' ||
            c == '>' || c == '|')
            return false;
    }
    // Reject Windows reserved device names (case-insensitive, with or without extension).
    std::string stem = name.substr(0, name.find('.'));
    for (char &c : stem)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL")
        return false;
    if (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) &&
        stem[3] >= '1' && stem[3] <= '9')
        return false;
    return true;
}
std::filesystem::path preset_path_utf8(const std::string &name) {
    const std::string file = name + ".ini";
    const int n = MultiByteToWideChar(CP_UTF8, 0, file.data(), static_cast<int>(file.size()), nullptr, 0);
    std::wstring wfile;
    if (n > 0) {
        wfile.resize(n);
        MultiByteToWideChar(CP_UTF8, 0, file.data(), static_cast<int>(file.size()), wfile.data(), n);
    }
    return app().root / L"XIVRender/profiles" / wfile;
}
bool apply_builtin_nr_preset(const std::string &name, NeuralRenderingSettings &nr) {
    const auto keep_runtime = nr.runtime_id;
    const auto keep_enabled = nr.enabled;
    const auto keep_pause = nr.pause_on_focus_loss;
    const auto keep_view = nr.view_mode;
    NeuralRenderingSettings p{};
    p.runtime_id = keep_runtime;
    p.enabled = keep_enabled;
    p.pause_on_focus_loss = keep_pause;
    p.view_mode = keep_view;
    if (name == kBuiltinNrPresets[0]) {
        p.passes = 1;
        p.profile.preset = 2; // Preset B (310.9 lightweight)
        p.profile.style = 0;  // Standard
        p.profile.intensity = 1.0f;
        p.profile.structure = 1.0f;
        p.profile.tone = 1.0f;
        nr = p;
        return true;
    }
    if (name == kBuiltinNrPresets[1]) {
        p.passes = 2;
        p.feedback = 0.35f;
        p.profile.preset = 1; // Pass 1: Preset A (310.8 full detail)
        p.profile.style = 0;
        p.profile.intensity = 1.0f;
        p.profile.structure = 1.0f;
        p.profile.tone = 1.0f;
        p.later_passes[0].inherit = false;
        p.later_passes[0].profile = p.profile;
        p.later_passes[0].profile.preset = 2; // Pass 2: Preset B (310.9 lightweight)
        p.later_passes[0].profile.tone = 0.0f;
        p.rcas_sharpening = 0.15f;
        p.fine_tune.enabled = true;
        p.fine_tune.color_change = 0.85f;
        p.fine_tune.hue_shift = 0.65f;
        p.fine_tune.large_scale_tone = 0.65f;
        p.fine_tune.halo_removal = 0.25f;
        nr = p;
        return true;
    }
    if (name == kBuiltinNrPresets[2]) {
        p.passes = 1;
        p.profile.preset = 2;
        p.profile.style = 1; // Natural
        p.profile.intensity = 0.85f;
        p.match_game_tones = NrMatchTones::Balanced;
        p.fine_tune.enabled = true;
        p.fine_tune.color_change = 0.65f;
        p.fine_tune.hue_shift = 0.45f;
        p.fine_tune.large_scale_tone = 0.50f;
        nr = p;
        return true;
    }
    if (name == kBuiltinNrPresets[3]) {
        p.passes = 1;
        p.profile.preset = 2;
        p.generate_before_sr_apply_after = true;
        p.model_scale = 0.75f;
        p.vram_buffering = NrVramBuffering::Reduced;
        nr = p;
        return true;
    }
    return false;
}
} // namespace
bool is_builtin_nr_preset(const std::string &name) {
    return std::find(kBuiltinNrPresets.begin(), kBuiltinNrPresets.end(), name) != kBuiltinNrPresets.end();
}
std::vector<std::string> list_nr_presets() {
    std::vector<std::string> out(kBuiltinNrPresets.begin(), kBuiltinNrPresets.end());
    std::vector<std::string> user;
    std::error_code ec;
    const auto dir = app().root / L"XIVRender/profiles";
    if (std::filesystem::is_directory(dir, ec) && !ec) {
        for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
            if (ec || !entry.is_regular_file(ec)) continue;
            const auto path = entry.path();
            auto ext = utf8_path(path.extension());
            for (auto &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (ext != ".ini") continue;
            const auto stem = utf8_path(path.stem());
            if (stem.starts_with("Settings-")) continue;
            if (!valid_preset_name(stem) || is_builtin_nr_preset(stem)) continue;
            user.push_back(stem);
        }
    }
    std::sort(user.begin(), user.end(), [](const std::string &a, const std::string &b) {
        return _stricmp(a.c_str(), b.c_str()) < 0;
    });
    out.insert(out.end(), user.begin(), user.end());
    return out;
}
bool save_nr_preset(const std::string &name, const NeuralRenderingSettings &nr, std::string &error) {
    if (is_builtin_nr_preset(name)) {
        error = "Built-in presets are read-only; enter a new name to save a copy";
        return false;
    }
    if (!valid_preset_name(name)) {
        error = "Invalid preset name (avoid / \\ : * ? \" < > |)";
        return false;
    }
    return save_nr_profile(preset_path_utf8(name), nr, error);
}
bool load_nr_preset(const std::string &name, NeuralRenderingSettings &nr, std::string &error) {
    if (apply_builtin_nr_preset(name, nr)) {
        error.clear();
        return true;
    }
    if (!valid_preset_name(name)) {
        error = "Invalid preset name";
        return false;
    }
    const auto keep_view = nr.view_mode;
    const bool ok = load_nr_profile(preset_path_utf8(name), nr, error);
    if (ok)
        nr.view_mode = keep_view;
    return ok;
}
bool delete_nr_preset(const std::string &name, std::string &error) {
    if (is_builtin_nr_preset(name)) {
        error = "Built-in presets cannot be deleted";
        return false;
    }
    if (!valid_preset_name(name)) {
        error = "Invalid preset name";
        return false;
    }
    std::error_code ec;
    const auto path = preset_path_utf8(name);
    if (!std::filesystem::remove(path, ec) || ec) {
        error = ec ? ec.message() : "Preset file was not found";
        return false;
    }
    return true;
}
bool save_full_slot(unsigned slot, const Settings &settings, std::string &error) {
    if (slot < 1 || slot > 8) { error = "Invalid settings profile slot"; return false; }
    return save_settings(app().root / L"XIVRender/profiles" / ("Settings-" + std::to_string(slot) + ".ini"), settings, error);
}
bool load_full_slot(unsigned slot, Settings &settings, std::string &error) {
    if (slot < 1 || slot > 8) { error = "Invalid settings profile slot"; return false; }
    const auto profile = load_settings(app().root / L"XIVRender/profiles" / ("Settings-" + std::to_string(slot) + ".ini"), true, &settings);
    if (!profile.found || !profile.warnings.empty()) {
        error = profile.warnings.empty() ? "Settings profile slot is empty" : profile.warnings.front();
        return false;
    }
    // Keep the menu layout the user is in (Classic/Modern); a profile shouldn't switch it.
    const unsigned layout = settings.ui_layout;
    settings = profile.settings;
    settings.ui_layout = layout;
    return true;
}
bool save_requested_settings(std::string &error) {
    return save_settings(app().config, settings_snapshot(), error);
}
void check_folder_permissions() {
    const auto &root = app().root;
    if (root.empty())
        return;
    const auto probe_dir = [](const std::filesystem::path &dir, DWORD &err) -> bool {
        const auto probe = dir / (L"XIVRender_perm_probe_" + std::to_wstring(GetCurrentProcessId()) + L".tmp");
        HANDLE h = CreateFileW(probe.c_str(), GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            err = GetLastError();
            return false;
        }
        const char byte = '1';
        DWORD written = 0;
        const bool ok = WriteFile(h, &byte, 1, &written, nullptr) && written == 1;
        if (!ok)
            err = GetLastError();
        CloseHandle(h);
        return ok;
    };
    DWORD err = 0;
    std::string detail;
    if (!probe_dir(root, err)) {
        detail = "XIVRender cannot write to the game folder (Win32 error " + std::to_string(err) +
                 "; common with Steam installs in Program Files). Settings, logs, and NR caches cannot be saved.";
    } else {
        std::error_code ec;
        const auto ini = app().config;
        if (std::filesystem::is_regular_file(ini, ec) && !ec) {
            HANDLE h = CreateFileW(ini.c_str(), GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                err = GetLastError();
                detail = "XIVRender.ini is read-only or not writable by your Windows account (Win32 error " +
                         std::to_string(err) + "). Settings changes cannot be saved.";
            } else {
                CloseHandle(h);
            }
        }
        if (detail.empty()) {
            const auto subdir = root / L"XIVRender";
            if (std::filesystem::is_directory(subdir, ec) && !ec && !probe_dir(subdir, err)) {
                detail = "The XIVRender subfolder is not writable by your Windows account (Win32 error " +
                         std::to_string(err) + "). NR caches and profiles cannot be saved.";
            }
        }
    }
    const bool writable = detail.empty();
    modify_status([&](Status &s) {
        s.folder_writable = writable;
        s.folder_permission_error = detail;
    });
    if (!writable)
        log_message("Warning: " + detail);
}
void request_rescan() {
    check_folder_permissions();
    app().rescan = true;
}
void on_reshade_present(reshade::api::effect_runtime *runtime) {
    if(app().stopping || !game_effects(runtime))return;
    // Poll only the foreground game runtime; private previews and secondary windows must never toggle NR.
    if (app().main_window && app().main_window == runtime->get_hwnd() && app().native_allowed) {
        auto &state = app();
        unsigned key, modifiers;
        {
            std::lock_guard lock(state.mutex);
            key = state.settings.nr_toggle_key;
            modifiers = state.settings.nr_toggle_modifiers;
        }
        static NrShortcut shortcut;
        if (shortcut.poll(*runtime, key, modifiers, GetForegroundWindow() == state.main_window)) {
            auto settings = settings_snapshot();
            settings.nr.enabled = !settings.nr.enabled;
            request_settings(settings);
        }
    }
    preview::effects::observe(runtime);
    depth::finish_frame(runtime);
    screenshots::poll_key(runtime,[](auto*r,const char*s,const char*k,char*v,size_t*n){return reshade::get_config_value(r,s,k,v,n);},app().root);
}
} // namespace xivrender
extern "C" __declspec(dllexport) const char *NAME = "XIVRender";
extern "C" __declspec(dllexport) const char *DESCRIPTION =
    "FFXIV rendering addon: native DLSS controls and normalized ReShade depth (development build)";
extern "C" __declspec(dllexport) bool AddonInit(HMODULE module, HMODULE reshade_module) {
    using namespace xivrender;
    if (!reshade::register_addon(module, reshade_module))
        return false;
    const auto exe = module_path(nullptr);
    if (_wcsicmp(exe.filename().c_str(), L"ffxiv_dx11.exe") != 0) {
        log_message("Unsupported executable; no hooks installed");
        reshade::unregister_addon(module);
        return false;
    }
    app().stopping = false;
    app().root = module_path(module).parent_path();
    preview::effects::initialize(reshade_module,app().root);
    app().config = app().root / L"XIVRender.ini";
    auto loaded = load_settings(app().config);
    app().settings = loaded.settings;
    enforce_fg_priority(app().settings);
    configure_logging(app().settings.logging);
    vram_guard::set_enabled(app().settings.vram_emergency_mip_cap);
    native_nr::set_root(app().root);
    log_message("0.5.9: Fix 0.5.8 bootup UI-thread stall in borderless check, speed up EXE signature scan (memchr + single pass), fast-path on_present, cache FG transport shader, unify unjittered LH finite-far camera & camera-centered clipToPrevClip across DLSS-G/XeFG/FSR-MFG, and align NR upscaled silhouette depth+motion with reduced fast-motion lag");
    check_folder_permissions();
    if (!rest::phase_module())
        log_message("Warning: 00_XIVRenderPhase.addon64 is not loaded; REST HUD isolation and preview guard require it");
    else if ((GetModuleHandleW(L"ReshadeEffectShaderToggler.addon64") ||
              GetModuleHandleW(L"ReshadeEffectShaderToggler.addon")) &&
             !rest::bridge_ready())
        log_message("Warning: ReshadeEffectShaderToggler loaded before 00_XIVRenderPhase.addon64; check addon load order");
    for (const auto &warning : loaded.warnings)
        log_message(warning);
    const auto mh_init = MH_Initialize();
    if (mh_init != MH_OK && mh_init != MH_ERROR_ALREADY_INITIALIZED) {
        log_message("Hook initialization failed; no rendering changes applied");
        reshade::unregister_addon(module);
        return false;
    }
    discover();
    if (lightwarden::present()) {
        log_message("Lightwarden.addon64 detected: automatic Lightwarden Companion Mode active");
        if (rest::suppressed_for_lightwarden())
            log_message("ReshadeEffectShaderToggler (REST) was automatically disabled for Lightwarden by 00_XIVRenderPhase");
        if (lightwarden::dlss_controls_requested(app().root)) {
            lightwarden::set_dlss_yielded(true);
            app().settings.dlss.enabled = false;
            log_message("Lightwarden DLSS controls active; automatically yielding XIVRender DLSS controls for this session");
        }
    }
    if (app().native_allowed && app().settings.dlss.enabled && !lightwarden::dlss_active_in_lightwarden()) {
        wchar_t data[32768]{};
        const auto length = GetEnvironmentVariableW(L"ProgramData", data, DWORD(std::size(data)));
        std::string error;
        if (length && length < std::size(data)) {
            local_dlss::start(app().root / L"nvngx_dlss.dll",
                std::filesystem::path(data) / L"NVIDIA/NGX/models/dlss/versions", error);
            log_message(local_dlss::status());
        } else log_message("Local DLSS policy unavailable: ProgramData location is missing");
    }
    ngx::before_native_shutdown(&preview::shutdown);
    const bool defer_hdr_to_lightwarden = lightwarden::hdr_swapchain_requested(app().root);
    lightwarden::set_hdr_deferred(defer_hdr_to_lightwarden);
    const auto startup_hdr_cfg = effective_hdr_settings(app().settings);
    if (defer_hdr_to_lightwarden) {
        hdr::configure(startup_hdr_cfg, true);
        hdr::defer("Deferred to Lightwarden HDR output (passthrough active)");
        log_message("Lightwarden HDR swapchain active; automatically deferring XIVRender HDR for this session");
    } else {
        hdr::configure(startup_hdr_cfg, true);
    }
    apply_preview_settings(app().settings);
    screenshots::configure(hdr::active() && startup_hdr_cfg.hdr.screenshot_enabled,
                           startup_hdr_cfg.hdr.screenshot_profile==ScreenshotProfile::IccOnlyPq);
    fg::configure(startup_hdr_cfg, app().root / L"XIVRender" / L"runtime", true);
    if (hdr::active() && !app().native_allowed)
        hdr::disable("HDR unavailable: native FFXIV validation failed");
    // Always install the swapchain output hook when native FFXIV is verified:
    // Frame Generation requires this transport even if HDR is off or deferred.
    if (app().native_allowed) {
        std::string error;
        if (!hdr::install_output(error)) {
            hdr::disable(error.c_str());
            log_message(error);
        }
    }
    if (app().native_allowed) {
        wchar_t game_exe[32768]{};
        const auto length = GetModuleFileNameW(nullptr, game_exe, DWORD(std::size(game_exe)));
        std::string error;
        if (length && length < std::size(game_exe) &&
            !hdr::video::install(std::filesystem::path(game_exe).parent_path() / L"bink2w64.dll", error))
            log_message(error);
    }
    reshade::register_event<reshade::addon_event::init_pipeline>(&on_pipeline);
    reshade::register_event<reshade::addon_event::init_command_list>(&on_command_list);
    reshade::register_event<reshade::addon_event::init_device>(&on_device);
    reshade::register_event<reshade::addon_event::init_swapchain>(&on_swapchain);
    reshade::register_event<reshade::addon_event::destroy_swapchain>(&destroy_swapchain);
    reshade::register_event<reshade::addon_event::present>(&on_present);
    reshade::register_event<reshade::addon_event::reshade_begin_effects>(&begin_effects);
    reshade::register_event<reshade::addon_event::reshade_finish_effects>(&end_effects);
    reshade::register_event<reshade::addon_event::reshade_present>(&on_reshade_present);
    reshade::register_event<reshade::addon_event::reshade_render_technique>(&rest_technique);
    reshade::register_event<reshade::addon_event::init_effect_runtime>(&init_effects);
    reshade::register_event<reshade::addon_event::destroy_effect_runtime>(&destroy_effects);
    reshade::register_event<reshade::addon_event::reshade_reloaded_effects>(&reload_effects);
    reshade::register_overlay("XIVRender", &draw_overlay);
    return TRUE;
}
extern "C" __declspec(dllexport) void AddonUninit(HMODULE module, HMODULE) {
    using namespace xivrender;
    app().stopping = true;
    local_dlss::stop();
    ngx::before_native_shutdown(nullptr);
    const bool shutting_down = process_shutting_down();
    if (!shutting_down) {
        fg::diagnostics::event("addon.shutdown.begin");
        screenshots::shutdown();
        log_summary("addon uninit");
    }
    reshade::unregister_overlay("XIVRender", &draw_overlay);
    reshade::unregister_event<reshade::addon_event::init_pipeline>(&on_pipeline);
    reshade::unregister_event<reshade::addon_event::init_command_list>(&on_command_list);
    reshade::unregister_event<reshade::addon_event::init_device>(&on_device);
    reshade::unregister_event<reshade::addon_event::init_swapchain>(&on_swapchain);
    reshade::unregister_event<reshade::addon_event::destroy_swapchain>(&destroy_swapchain);
    reshade::unregister_event<reshade::addon_event::present>(&on_present);
    reshade::unregister_event<reshade::addon_event::reshade_begin_effects>(&begin_effects);
    reshade::unregister_event<reshade::addon_event::reshade_finish_effects>(&end_effects);
    reshade::unregister_event<reshade::addon_event::reshade_present>(&on_reshade_present);
    reshade::unregister_event<reshade::addon_event::reshade_render_technique>(&rest_technique);
    reshade::unregister_event<reshade::addon_event::init_effect_runtime>(&init_effects);
    reshade::unregister_event<reshade::addon_event::destroy_effect_runtime>(&destroy_effects);
    reshade::unregister_event<reshade::addon_event::reshade_reloaded_effects>(&reload_effects);
    if (shutting_down) {
        // Under ExitProcess / loader lock, joining worker threads, FreeLibrary,
        // or MinHook SuspendThread freezes deadlocks or crashes Dalamud (.NET CLR).
        // All hooked callbacks are pinned and check stopping/active.
        reshade::unregister_addon(module);
        return;
    }
    ffxiv::remove_hooks();
    hdr::remove_output();
    hdr::shutdown();
    preview::shutdown();
    native_dlss::shutdown();
    vram_guard::shutdown();
    gpu_telemetry::shutdown();
    system_audit::shutdown();
    // Do not tear down another addon's hook library or free busy trampolines.
    reshade::unregister_addon(module);
    fg::diagnostics::event("addon.shutdown.end");
    fg::diagnostics::shutdown();
}
BOOL WINAPI DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(module);
    return TRUE;
}
