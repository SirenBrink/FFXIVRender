#include "xivrender/nr_pipeline.hpp"
#include "xivrender/nr_engine.hpp"
#include "xivrender/dx11_dx12_bridge.hpp"
#include <windows.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <tuple>

namespace xivrender::nr {
namespace {
using Microsoft::WRL::ComPtr;
struct Key {
    std::string runtime;
    unsigned width = 0, height = 0;
    ID3D11Device *device = nullptr;
    unsigned passes = 1;
    std::array<unsigned, 8> styles{}, presets{};
    bool linear_hdr = false, hdr_input = false, color_jittered = false, keep_faces = false;
    NrVramBuffering vram_buffering = NrVramBuffering::Full;
    bool operator==(const Key &) const = default;
};
unsigned model_extent(unsigned output, float scale) {
    const double n = std::round(double(output) * scale);
    return unsigned(std::clamp(n, 64.0, 16384.0));
}
bool runtime_id(const std::string &id) {
    return !id.empty() && id.size() <= 64 && id != "." && id != ".." &&
           std::all_of(id.begin(), id.end(), [](unsigned char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      c == '-' || c == '_' || c == '.';
           });
}
void transition(ID3D12GraphicsCommandList *commands, interop::Frame &frame, bool to_model) {
    const std::array<ID3D12Resource *, 4> images{frame.colour_in.texture12.Get(), frame.depth.texture12.Get(),
                                                 frame.motion.texture12.Get(),
                                                 frame.colour_out.texture12.Get()};
    std::array<D3D12_RESOURCE_BARRIER, 4> barriers{};
    for (unsigned i = 0; i < images.size(); ++i) {
        auto &b = barriers[i];
        const auto model_state =
            i == 3 ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {images[i], D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                        to_model ? D3D12_RESOURCE_STATE_COMMON : model_state,
                        to_model ? model_state : D3D12_RESOURCE_STATE_COMMON};
    }
    if (!to_model) {
        D3D12_RESOURCE_BARRIER output{};
        output.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        output.UAV.pResource = frame.colour_out.texture12.Get();
        commands->ResourceBarrier(1, &output);
    }
    commands->ResourceBarrier(unsigned(barriers.size()), barriers.data());
}
bool available_memory(ID3D11Device *device, std::uint64_t &available) {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIAdapter3> budget;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter)) ||
        FAILED(adapter.As(&budget)))
        return false;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (FAILED(budget->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)) || !info.Budget)
        return false;
    available = info.Budget > info.CurrentUsage ? info.Budget - info.CurrentUsage : 0;
    return true;
}
std::uint64_t required_memory(const Key &key, const SourceFrame &f) {
    // Exact transfer/composite storage plus a conservative model/headroom
    // estimate. This is admission control, not a claim of model memory size.
    constexpr std::uint64_t mib = 1024ull * 1024;
    const auto pixels = std::uint64_t(key.width) * key.height;
    const unsigned total_features = key.passes + (key.keep_faces ? 1u : 0u);
    const bool single_buffered = key.vram_buffering != NrVramBuffering::Full;
    const std::uint64_t headroom = key.vram_buffering == NrVramBuffering::Minimal ? 512 * mib
                                 : key.vram_buffering == NrVramBuffering::Reduced ? 640 * mib
                                                                                  : 768 * mib;
    const auto storage =
        pixels * (single_buffered ? 16 : (total_features > 1 ? 32 : 24)) +
        std::uint64_t(f.output_width) * f.output_height * 8;
    return storage + pixels * 128 * total_features + headroom;
}
} // namespace
struct Pipeline::Impl {
    ComPtr<ID3D11Device> attached;
    std::filesystem::path root;
    interop::Bridge bridge;
    Engine engine;
    Images images;
    PipelineStatus status;
    Key running, pending;
    ComPtr<ID3D12Fence> pending_completion;
    std::uint64_t pending_completion_value = 0;
    ULONGLONG pending_since = 0, budget_checked = 0, retry_at = 0, budget_needed = 0, d3d12_stall_since = 0;
    bool was_enabled = false, was_paused = false, reset_next = true, failed = false, recreate = false;
    const void *previous_sr = nullptr;
    unsigned previous_guide_width = 0, previous_guide_height = 0;
    std::uint64_t previous_frame = 0;
    bool frame_seen = false;
    float previous_jitter_x = 0, previous_jitter_y = 0;
    bool have_previous_jitter = false;
    float previous_feedback = 1;
    NeuralRenderingSettings previous_settings;

    BudgetQuery query_budget = available_memory;
    unsigned retry_delay = 1;
    BoundedRetry transient_retry;
    bool memory_retry = false;
    struct InFlight {
        interop::Frame *frame = nullptr;
        FrameInput input;
        SourceFrame source;
        Key target;
        NeuralRenderingSettings cfg;
        bool reset = false;
    };
    InFlight inflight;
    unsigned cadence_remaining = 0;
    ComPtr<ID3D12QueryHeap> timestamp_heap;
    ComPtr<ID3D12Resource> timestamp_readback;
    std::uint64_t timestamp_freq = 0;
    std::array<bool, 3> slot_timed{};
    float pending_cpu_ms = 0.0f;

    static float qpc_elapsed_ms(LARGE_INTEGER start) {
        LARGE_INTEGER now{}, freq{};
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&freq);
        if (freq.QuadPart <= 0 || now.QuadPart < start.QuadPart)
            return 0.0f;
        return static_cast<float>(double(now.QuadPart - start.QuadPart) * 1000.0 / double(freq.QuadPart));
    }
    void init_timestamps() {
        reset_timestamps();
        auto *dev = bridge.device12();
        auto *q = bridge.queue12();
        if (!dev || !q)
            return;
        if (FAILED(q->GetTimestampFrequency(&timestamp_freq)) || !timestamp_freq) {
            timestamp_freq = 0;
            return;
        }
        D3D12_QUERY_HEAP_DESC hd{};
        hd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        hd.Count = 6; // 2 timestamps (start/end) x up to 3 bridge slots.
        if (FAILED(dev->CreateQueryHeap(&hd, IID_PPV_ARGS(&timestamp_heap)))) {
            timestamp_freq = 0;
            return;
        }
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = sizeof(std::uint64_t) * 6;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                nullptr, IID_PPV_ARGS(&timestamp_readback)))) {
            timestamp_heap.Reset();
            timestamp_freq = 0;
        }
    }
    void reset_timestamps() {
        timestamp_heap.Reset();
        timestamp_readback.Reset();
        timestamp_freq = 0;
        slot_timed = {};
        pending_cpu_ms = 0.0f;
        status.gpu_ms = 0.0f;
        status.effective_ms = 0.0f;
        status.cpu_ms = 0.0f;
        status.gpu_timing_valid = false;
    }
    void harvest_timestamp(unsigned slot_index, unsigned cadence) {
        if (slot_index >= slot_timed.size() || !slot_timed[slot_index])
            return;
        slot_timed[slot_index] = false;
        if (!timestamp_readback || !timestamp_freq)
            return;
        D3D12_RANGE read_range{slot_index * 2 * sizeof(std::uint64_t), (slot_index * 2 + 2) * sizeof(std::uint64_t)};
        void *mapped = nullptr;
        if (FAILED(timestamp_readback->Map(0, &read_range, &mapped)) || !mapped)
            return;
        const auto *values = reinterpret_cast<const std::uint64_t *>(mapped) + slot_index * 2;
        const auto t0 = values[0], t1 = values[1];
        const D3D12_RANGE written{0, 0};
        timestamp_readback->Unmap(0, &written);
        if (t1 > t0) {
            const float ms = static_cast<float>(double(t1 - t0) * 1000.0 / double(timestamp_freq));
            if (std::isfinite(ms) && ms >= 0.0f && ms < 5000.0f) {
                status.gpu_ms = status.gpu_timing_valid ? (status.gpu_ms * 0.85f + ms * 0.15f) : ms;
                status.gpu_timing_valid = true;
                const float denom = static_cast<float>(std::clamp(cadence, 1u, 4u));
                status.effective_ms = status.gpu_ms / denom;
            }
        }
    }
    void note_cpu_ms(float ms) {
        if (std::isfinite(ms) && ms >= 0.0f && ms < 5000.0f)
            status.cpu_ms = status.cpu_ms > 0.0f ? (status.cpu_ms * 0.85f + ms * 0.15f) : ms;
    }
    void cancel_inflight() {
        if (inflight.frame) {
            std::string ignored;
            bridge.EndFrame(*inflight.frame, ignored);
            inflight = {};
        }
    }
    void clear_failure_state() {
        transient_retry.reset();
        memory_retry = false;
        retry_at = 0;
        retry_delay = 1;
        d3d12_stall_since = 0;
        status.failure_category = FailureCategory::None;
        status.failure_remediation.clear();
        status.retry_attempts = 0;
        status.max_retries = transient_retry.max_attempts;
        status.retries_exhausted = false;
    }
    bool memory_failure(const std::string &message) {
        const auto diagnosis = diagnose_failure(message, 0xbad0000du);
        failed = status.failed = true;
        status.active = false;
        memory_retry = true;
        status.failure_category = FailureCategory::MemoryPressure;
        status.failure_remediation = diagnosis.remediation;
        status.retries_exhausted = false;
        status.message = message + "; waiting to retry automatically";
        reset_next = true;
        recreate = true;
        retry_at = GetTickCount64() + 1000ull * retry_delay;
        retry_delay = std::min(30u, retry_delay * 2);
        ++status.failures;
        return false;
    }
    bool fail(const std::string &message) {
        // The model API returns NVSDK_NGX_Result_FAIL_OutOfGPUMemory,
        // whereas D3D image/bridge errors carry an HRESULT.
        const auto diagnosis = diagnose_failure(message, engine.Status().result);
        if (diagnosis.category == FailureCategory::MemoryPressure)
            return memory_failure(message);
        memory_retry = false;
        failed = true;
        reset_next = true;
        status.active = false;
        status.failed = true;
        status.failure_category = diagnosis.category;
        status.failure_remediation = diagnosis.remediation;
        const bool will_retry = transient_retry.record_failure(GetTickCount64(), diagnosis.retryable);
        status.retry_attempts = std::min(transient_retry.attempts, transient_retry.max_attempts);
        status.max_retries = transient_retry.max_attempts;
        status.retries_exhausted = transient_retry.exhausted();
        if (will_retry) {
            recreate = true;
            retry_at = transient_retry.next_tick;
            status.message = message + "; automatic retry " + std::to_string(transient_retry.attempts) + "/" +
                             std::to_string(transient_retry.max_attempts) + " in " +
                             std::to_string(transient_retry.delay_seconds) + " s";
        } else {
            retry_at = 0;
            status.message = diagnosis.retryable
                                 ? message + " (stopped after " +
                                       std::to_string(transient_retry.max_attempts) + " automatic attempts)"
                                 : message;
        }
        ++status.failures;
        return false;
    }
    bool retire(std::string &error) {
        cancel_inflight();
        cadence_remaining = 0;
        // Submit can succeed before engine bookkeeping rejects the token.
        // Preserve and retry that exact GPU signal; never discard the native
        // recording or replace completion with a CPU-signalled fence.
        if (pending_completion) {
            if (engine.HasPendingSubmission() &&
                !engine.MarkSubmitted(pending_completion.Get(), pending_completion_value, error))
                return false;
            pending_completion.Reset();
            pending_completion_value = 0;
        }
        if (!engine.TryClose(error))
            return false;
        // Drop cached views before the bridge's final D3D11 flush/drain.
        // Otherwise they keep shared inputs and the last native crop alive.
        images.Reset();
        reset_timestamps();
        if (!bridge.Shutdown(0, error))
            return false;
        running = {};
        status.active_runtime.clear();
        status.width = status.height = status.passes = 0;
        reset_next = true;
        d3d12_stall_since = 0;
        previous_sr = nullptr;
        frame_seen = false;
        have_previous_jitter = false;
        return true;
    }
    bool publish(interop::Frame &frame, std::string &error) {
        if (!bridge.Submit(frame, error)) {
            if (!frame.executed && !frame.completion_value && engine.HasPendingSubmission())
                engine.DiscardUnsubmitted();
            return fail(error);
        }
        if (engine.HasPendingSubmission()) {
            pending_completion = bridge.completion_fence();
            pending_completion_value = frame.completion_value;
            if (!engine.MarkSubmitted(pending_completion.Get(), pending_completion_value, error)) {
                std::string retired;
                bridge.EndFrame(frame, retired);
                return fail(error);
            }
            pending_completion.Reset();
            pending_completion_value = 0;
        }
        return true;
    }
};
Pipeline::Pipeline(BudgetQuery query) : impl_(std::make_unique<Impl>()) {
    if (query) impl_->query_budget = query;
}
Pipeline::~Pipeline() {
    try {
        std::string error;
        if (Shutdown(0, error))
            return;
    } catch (...) {
    }
    (void)impl_.release();
}
void Pipeline::Attach(ID3D11Device *device, const std::filesystem::path &root) {
    impl_->attached = device;
    impl_->root = root;
}
void Pipeline::Retry() {
    auto &s = *impl_;
    s.failed = false;
    s.status.failed = false;
    s.reset_next = true;
    s.recreate = true;
    // A failed model generation must retire before a fresh Open.
    s.pending = {};
    s.clear_failure_state();
}
bool Pipeline::NeedsService() const {
    return impl_->engine.Status().phase != EnginePhase::Closed || impl_->bridge.device12();
}
void Pipeline::Fault(const std::string &error) {
    impl_->fail(error);
}
void Pipeline::Service(bool enabled) {
    auto &s = *impl_;
    if (enabled && !s.failed)
        return;
    const auto failure = s.status.message;
    std::string error;
    const bool done = !NeedsService() || s.retire(error);
    s.status.active = false;
    s.reset_next = true;
    if (enabled) {
        s.status.message = failure;
        if (done && s.retry_at && GetTickCount64() >= s.retry_at && s.attached &&
            SUCCEEDED(s.attached->GetDeviceRemovedReason())) {
            if (s.memory_retry) {
                std::uint64_t available = 0;
                if (!s.query_budget(s.attached.Get(), available) || available >= s.budget_needed) {
                    s.retry_at = 0;
                    s.memory_retry = false;
                    s.failed = s.status.failed = false;
                    s.status.message = "NR memory available; restarting on the next scene frame";
                } else {
                    s.retry_at = GetTickCount64() + 1000;
                }
            } else {
                s.retry_at = 0;
                s.failed = s.status.failed = false;
                s.recreate = true;
                s.status.message = "NR restarting automatically (attempt " +
                                   std::to_string(s.transient_retry.attempts) + "/" +
                                   std::to_string(s.transient_retry.max_attempts) + ")";
            }
        }
    }
    else {
        s.was_enabled = false;
        s.clear_failure_state();
        s.failed = false;
        s.status.failed = false;
        s.status.paused = false;
        s.status.message = done ? "NR is disabled" : "NR is disabled; retiring GPU work";
    }
}
bool Pipeline::BeginAsync(const FrameInput &input, const NeuralRenderingSettings &cfg, bool focused) {
    LARGE_INTEGER cpu_start{};
    QueryPerformanceCounter(&cpu_start);
    auto &s = *impl_;
    s.cancel_inflight();
    auto &report = s.status;
    report.active = false;
    report.paused = false;
    report.requested_runtime = cfg.runtime_id;
    std::string error;
    if (!cfg.enabled) {
        Service(false);
        return false;
    }
    if (!s.was_enabled) {
        s.was_enabled = true;
        s.failed = false;
        report.failed = false;
        s.reset_next = true;
        s.cadence_remaining = 0;
    }
    if (cfg.pause_on_focus_loss && !focused) {
        s.was_paused = true;
        s.reset_next = true;
        s.cadence_remaining = 0;
        report.paused = true;
        report.message = "NR paused while the game is unfocused";
        return false;
    }
    if (s.was_paused) {
        s.was_paused = false;
        s.reset_next = true;
        s.cadence_remaining = 0;
    }
    auto f = input.images;
    f.linear_hdr = input.hdr;
    if (!s.attached || !s.root.is_absolute()) {
        report.message = "NR is waiting for the native game device";
        return false;
    }
    // Future-proof jittered MV support (NGX guide 3.6/3.7 & GITC-Uplift):
    // jittered current->previous MVs carry (prev_jitter - cur_jitter); add
    // (cur_jitter - prev_jitter) / guide_size to unjitter them.
    if (input.motion_jittered && !f.color_jittered && f.guide_width && f.guide_height) {
        if (s.have_previous_jitter && s.frame_seen && input.frame_id == s.previous_frame + 1 &&
            input.sr_feature == s.previous_sr && !input.reset &&
            std::isfinite(f.jitter_x) && std::isfinite(f.jitter_y)) {
            f.motion_jitter_uv_x += (f.jitter_x - s.previous_jitter_x) / float(f.guide_width);
            f.motion_jitter_uv_y += (f.jitter_y - s.previous_jitter_y) / float(f.guide_height);
        }
    }
    if (!runtime_id(cfg.runtime_id) || !std::isfinite(cfg.model_scale) || !f.output_width ||
        !f.output_height || f.output_width > 16384 || f.output_height > 16384 || !f.guide_width ||
        !f.guide_height || !std::isfinite(f.jitter_x) || !std::isfinite(f.jitter_y) ||
        std::abs(f.jitter_x) > 2 || std::abs(f.jitter_y) > 2)
        return s.fail("NR received invalid native frame metadata");
    if (cfg.foveated && (!std::isfinite(cfg.central_fraction) || !std::isfinite(cfg.work_fraction) ||
                         cfg.central_fraction < .1f || cfg.central_fraction > .95f ||
                         cfg.work_fraction <= cfg.central_fraction || cfg.work_fraction > 1))
        return s.fail("Invalid NR peripheral compression grid");
    const auto scale = std::clamp(cfg.model_scale, .25f, 2.f);
    const unsigned model_width = input.model_reference_width ? input.model_reference_width : f.output_width;
    const unsigned model_height = input.model_reference_height ? input.model_reference_height : f.output_height;
    if (model_width > 16384 || model_height > 16384) return s.fail("Invalid NR model reference extent");
    Key target{cfg.runtime_id, model_extent(model_width, scale * (cfg.foveated ? cfg.work_fraction : 1)),
               model_extent(model_height, scale * (cfg.foveated ? cfg.work_fraction : 1)),
               s.attached.Get()};
    target.linear_hdr = input.hdr;
    target.color_jittered = f.color_jittered;
    target.hdr_input = cfg.hdr_input;
    target.keep_faces = cfg.keep_faces;
    target.vram_buffering = cfg.vram_buffering;
    target.passes = std::clamp(cfg.passes, 1u, 8u);
    std::array<NrPassProfile, 8> profiles{};
    bool tuning_changed = false;
    for (unsigned i = 0; i < target.passes; ++i) {
        profiles[i] = nr_pass_profile(cfg, i);
        target.styles[i] = profiles[i].style;
        target.presets[i] = profiles[i].preset;
        tuning_changed |= profiles[i] != nr_pass_profile(s.previous_settings, i);
    }
    if (!(target == s.pending)) {
        s.pending = target;
        s.pending_since = GetTickCount64();
        s.clear_failure_state();
        s.failed = false;
        report.failed = false;
    }
    if (s.failed) {
        Service(true);
        return false;
    }
    const auto engine_state = s.engine.Status();
    // Keep rendering on the current grid during a drag. Retire it once the
    // requested geometry settles, even if the mouse button is still held.
    const bool keep_current_grid = !s.recreate && target != s.running &&
        engine_state.phase == EnginePhase::Ready && GetTickCount64() - s.pending_since < 200 &&
        target.device == s.running.device && target.runtime == s.running.runtime &&
        target.linear_hdr == s.running.linear_hdr && target.hdr_input == s.running.hdr_input &&
        target.color_jittered == s.running.color_jittered && target.keep_faces == s.running.keep_faces &&
        target.vram_buffering == s.running.vram_buffering;
    if (keep_current_grid)
        target = s.running;
    if (s.recreate || !(target == s.running) || engine_state.phase == EnginePhase::Closed ||
        engine_state.phase == EnginePhase::Failed || engine_state.phase == EnginePhase::DeviceLost) {
        s.reset_next = true;
        s.cadence_remaining = 0;
        if (s.running.device && GetTickCount64() - s.pending_since < 200) {
            report.message = "Applying NR runtime/resolution change";
            return false;
        }
        if (!s.retire(error)) {
            report.message = "NR change pending GPU retirement: " + error;
            return false;
        }
        s.budget_needed = required_memory(target, f);
        std::uint64_t available = 0;
        const bool budget_ok = s.query_budget(s.attached.Get(), available);
        if (budget_ok && available < s.budget_needed)
            return s.memory_failure("Insufficient NR VRAM: " + std::to_string(available >> 20) +
                                    " MiB available, " + std::to_string(s.budget_needed >> 20) + " MiB estimated");
        // Use 2 independent shared surface slots when VRAM headroom permits in
        // Full buffering mode. Reduced/Minimal force single-buffered shared
        // transfer surfaces to cut D3D11/D3D12 interop VRAM in half.
        const bool force_single = target.vram_buffering != NrVramBuffering::Full;
        const bool double_buffer =
            !force_single && (!budget_ok || available >= s.budget_needed + 256ull * 1024 * 1024);
        if (!s.bridge.Initialize(s.attached.Get(), target.width, target.height, double_buffer ? 2u : 3u, error,
                                 !double_buffer))
            return s.fail(error);
        const auto runtime = s.root / L"XIVRender/runtime";
        auto nr_dll = runtime / L"nr" / std::filesystem::path(cfg.runtime_id) / L"nvngx_dlssnr.dll";
        {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(nr_dll, ec)) {
                const wchar_t *fallbacks[] = {
                    L"310.9.16-compat",
                    L"310.9.16",
                };
                for (const wchar_t *dir : fallbacks) {
                    const auto candidate = runtime / L"nr" / dir / L"nvngx_dlssnr.dll";
                    if (std::filesystem::is_regular_file(candidate, ec) && !ec) {
                        nr_dll = candidate;
                        break;
                    }
                }
            }
        }
        EngineConfig options{runtime / L"XIVRender_nvngx.dll_nr.dll",
                             nr_dll,
                             s.root / L"XIVRender/cache/nr", target.width, target.height};
        options.passes = target.passes;
        options.profiles = profiles;
        options.keep_faces = target.keep_faces;
        if (!s.engine.Open(s.bridge.device12(), options, error))
            return s.fail(error);
        if (!s.engine.ValidateCompletionFence(s.bridge.completion_fence(), error))
            return s.fail(error);
        s.init_timestamps();
        s.recreate = false;
        s.running = target;
        s.budget_checked = 0;
        report.active_runtime = target.runtime;
        report.width = target.width;
        report.height = target.height;
        report.passes = target.passes;
        report.precision = s.engine.Status().precision;
    }
    if (s.frame_seen && input.frame_id <= s.previous_frame) {
        ++report.skipped;
        report.message = "NR ignored a repeated real-frame identifier";
        return false;
    }
    if (s.engine.Status().phase == EnginePhase::Creating && !s.engine.Ready()) {
        report.message = "NR model initialization is completing on the GPU";
        return false;
    }
    // Serialize NVSDK_NGX_D3D12_EvaluateFeature against previous D3D12 completion.
    // With 2-3 bridge slots, TryBegin only checks whether the reused slot retired,
    // which otherwise lets frame N+1 evaluate the same stateful nvngx_dlssnr.dll
    // handle while frame N is still executing on queue12 (nvlddmkm 153 / 1100000f).
    // Wait up to 200 ms per frame so <50 FPS / multi-pass / Keep Faces scenes do
    // not alternate NR-on and raw frames, while bounding hangs to kStallTeardownMs.
    constexpr unsigned kFrameWaitMs = 200;
    constexpr ULONGLONG kStallTeardownMs = 5000;
    if (s.engine.Status().phase == EnginePhase::Ready) {
        auto idle = s.bridge.WaitForD3D12Idle(0, error);
        if (idle == interop::BeginResult::Busy) {
            ++report.paced;
            idle = s.bridge.WaitForD3D12Idle(kFrameWaitMs, error);
            if (idle == interop::BeginResult::Busy) {
                const auto now = GetTickCount64();
                if (!s.d3d12_stall_since)
                    s.d3d12_stall_since = now;
                if (now - s.d3d12_stall_since >= kStallTeardownMs) {
                    s.d3d12_stall_since = 0;
                    return s.memory_failure("NR D3D12 evaluation stalled: " + error);
                }
                ++report.skipped;
                report.message = "NR skipped frame while previous D3D12 evaluation finishes";
                return false;
            }
        }
        if (idle != interop::BeginResult::Ready)
            return s.fail(error);
    }
    interop::Frame *frame = nullptr;
    auto begin = s.bridge.TryBegin(frame, error);
    if (begin == interop::BeginResult::Busy) {
        ++report.paced;
        begin = s.bridge.Begin(frame, kFrameWaitMs, error);
        if (begin == interop::BeginResult::Busy) {
            const auto now = GetTickCount64();
            if (!s.d3d12_stall_since)
                s.d3d12_stall_since = now;
            if (now - s.d3d12_stall_since >= kStallTeardownMs) {
                s.d3d12_stall_since = 0;
                return s.memory_failure("NR waiting for command retirement: " + error);
            }
            ++report.skipped;
            report.message = "NR skipped frame while D3D11 output retires";
            return false;
        }
    }
    if (begin != interop::BeginResult::Ready || !frame)
        return s.fail(error);
    s.d3d12_stall_since = 0;
    s.harvest_timestamp(frame->index, cfg.edit_cadence);
    if (s.engine.Status().phase == EnginePhase::Open) {
        const bool created = s.engine.RecordCreate(frame->commands, error);
        const auto model_error = error;
        if (!s.engine.HasPendingSubmission()) {
            std::string ignored;
            s.bridge.Abandon(*frame, ignored);
            return s.fail(model_error);
        }
        if (!s.publish(*frame, error))
            return false;
        if (!s.bridge.EndFrame(*frame, error))
            return s.fail(error);
        if (!created)
            return s.fail(model_error);
        ++report.creations;
        report.message = "NR model initialization is completing on the GPU";
        return false;
    }
    if (!s.engine.Ready()) {
        std::string ignored;
        s.bridge.Abandon(*frame, ignored);
        report.message = "NR model initialization is completing on the GPU";
        return false;
    }
    if (!s.budget_checked || GetTickCount64() - s.budget_checked >= 1000) {
        s.budget_checked = GetTickCount64();
        std::uint64_t available = 0;
        if (s.query_budget(s.attached.Get(), available) && available < 256ull * 1024 * 1024) {
            std::string ignored;
            s.bridge.Abandon(*frame, ignored);
            s.memory_failure("NR paused to release VRAM");
            Service(true);
            return false;
        }
    }
    if (!s.images.Prepare(s.attached.Get(), f, target.width, target.height, frame->colour_in.uav11.Get(),
                          frame->depth.uav11.Get(), frame->motion.uav11.Get(), error, &cfg)) {
        std::string ignored;
        s.bridge.Abandon(*frame, ignored);
        return s.fail(error);
    }
    // Detect a successful no-op or partial model write per pixel. This clear
    // is GPU ordered with the producer fence; never CPU-map shared surfaces.
    const float unwritten[4]{std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN(),
                             std::numeric_limits<float>::quiet_NaN(), 0};
    s.bridge.context11()->ClearUnorderedAccessViewFloat(frame->colour_out.uav11.Get(), unwritten);
    const bool grid_changed = cfg.foveated != s.previous_settings.foveated ||
        (cfg.foveated && (cfg.central_fraction != s.previous_settings.central_fraction ||
                          cfg.work_fraction != s.previous_settings.work_fraction));
    const bool reset = input.reset || s.reset_next || tuning_changed || grid_changed || cfg.feedback != s.previous_feedback ||
                       cfg.bottleneck_interval != s.previous_settings.bottleneck_interval ||
                       cfg.first_pass_reuse_only != s.previous_settings.first_pass_reuse_only ||
                       (s.frame_seen && input.frame_id != s.previous_frame + 1) ||
                       input.sr_feature != s.previous_sr || f.guide_width != s.previous_guide_width ||
                       f.guide_height != s.previous_guide_height;
    transition(frame->commands, *frame, true);
    Evaluation evaluation{frame->colour_in.texture12.Get(),
                          frame->depth.texture12.Get(),
                          frame->motion.texture12.Get(),
                          frame->colour_out.texture12.Get(),
                          reset,
                          f.depth_inverted,
                          1.0f,
                          1.0f,
                          cfg.feedback};
    evaluation.live_profiles = keep_current_grid ? nullptr : &profiles;
    evaluation.bottleneck_interval = cfg.bottleneck_interval;
    evaluation.first_pass_reuse_only = cfg.first_pass_reuse_only;
    const bool record_ts = s.timestamp_heap && s.timestamp_readback && frame->index < s.slot_timed.size();
    if (record_ts)
        frame->commands->EndQuery(s.timestamp_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, frame->index * 2);
    const bool evaluated = s.engine.RecordEvaluate(frame->commands, evaluation, error);
    const auto model_error = error;
    if (record_ts && evaluated) {
        frame->commands->EndQuery(s.timestamp_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, frame->index * 2 + 1);
        frame->commands->ResolveQueryData(s.timestamp_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, frame->index * 2, 2,
                                          s.timestamp_readback.Get(), frame->index * 2 * sizeof(std::uint64_t));
        s.slot_timed[frame->index] = true;
    }
    transition(frame->commands, *frame, false);
    if (!s.engine.HasPendingSubmission()) {
        // Preparation has already queued GPU writes on D3D11. Even a native
        // argument rejection must publish/retire those writes before teardown.
        if (!s.publish(*frame, error))
            return false;
        if (!s.bridge.EndFrame(*frame, error))
            return s.fail(error);
        return s.fail(model_error);
    }
    if (!s.publish(*frame, error))
        return false;
    if (!evaluated) {
        std::string ignored;
        s.bridge.EndFrame(*frame, ignored);
        return s.fail(model_error);
    }
    ++report.evaluations;
    report.bottleneck_computed = s.engine.Status().bottleneck_computed;
    report.bottleneck_reused = s.engine.Status().bottleneck_reused;
    report.reuse_disabled = s.engine.Status().reuse_disabled;
    s.inflight = {frame, input, f, target, cfg, reset};
    s.pending_cpu_ms = Impl::qpc_elapsed_ms(cpu_start);
    return true;
}
bool Pipeline::FinishAsync() {
    LARGE_INTEGER cpu_start{};
    QueryPerformanceCounter(&cpu_start);
    auto &s = *impl_;
    if (!s.inflight.frame)
        return false;
    auto flight = s.inflight;
    s.inflight = {};
    auto &report = s.status;
    std::string error;
    if (!s.bridge.WaitForOutput(*flight.frame, error))
        return s.fail(error);
    auto f = flight.source;
    const auto &cfg = flight.cfg;
    const bool use_post_sr_filter = !f.color_jittered && cfg.post_sr_temporal_filter &&
                                    cfg.residual_history > 0 &&
                                    cfg.vram_buffering != NrVramBuffering::Minimal;
    const bool use_edit_cache = !f.color_jittered && cfg.edit_cadence > 1;
    f.temporal_residual = use_post_sr_filter || use_edit_cache;
    f.history_weight = use_post_sr_filter ? cfg.residual_history : 0.0f;
    auto prev_cmp = s.previous_settings;
    prev_cmp.view_mode = cfg.view_mode;
    f.reset_residual = flight.reset || cfg != prev_cmp;
    auto compose_cfg = cfg;
    if (f.color_jittered) {
        // PreSR applies sharpening, Match Game Tones, and view modes once at
        // full output resolution in PreSr::Apply().
        compose_cfg.rcas_sharpening = 0.0f;
        compose_cfg.match_game_tones = NrMatchTones::Off;
        compose_cfg.view_mode = NrViewMode::Nr;
    }
    const bool applied =
        s.images.Composite(s.attached.Get(), f, flight.target.width, flight.target.height,
                           flight.frame->colour_in.srv11.Get(), flight.frame->colour_out.srv11.Get(), error, &compose_cfg);
    const auto composition_error = error;
    if (!s.bridge.EndFrame(*flight.frame, error))
        return s.fail(error);
    if (!applied)
        return s.fail(composition_error);
    s.previous_feedback = cfg.feedback;
    s.previous_settings = cfg;
    s.reset_next = false;
    s.previous_sr = flight.input.sr_feature;
    s.previous_guide_width = f.guide_width;
    s.previous_guide_height = f.guide_height;
    s.previous_frame = flight.input.frame_id;
    s.frame_seen = true;
    s.previous_jitter_x = f.jitter_x;
    s.previous_jitter_y = f.jitter_y;
    s.have_previous_jitter = std::isfinite(f.jitter_x) && std::isfinite(f.jitter_y);
    s.cadence_remaining = use_edit_cache ? (cfg.edit_cadence - 1) : 0;
    s.note_cpu_ms(s.pending_cpu_ms + Impl::qpc_elapsed_ms(cpu_start));
    s.pending_cpu_ms = 0.0f;
    s.clear_failure_state();
    report.active = true;
    report.failed = false;
    ++report.applied;
    report.message = "NR active: " + std::to_string(flight.target.passes) +
                     (flight.target.passes == 1 ? " pass" : " passes") + " after DLSS";
    return true;
}
void Pipeline::CancelAsync() {
    impl_->cancel_inflight();
}
void Pipeline::NoteCachedFrame(unsigned edit_cadence, std::uint64_t frame_id) {
    auto &s = *impl_;
    auto &report = s.status;
    if (report.gpu_timing_valid)
        report.effective_ms = report.gpu_ms / static_cast<float>(std::clamp(edit_cadence, 1u, 4u));
    if (frame_id)
        s.previous_frame = frame_id;
    report.active = true;
    report.paused = false;
    report.failed = false;
    ++report.cached_frames;
    ++report.applied;
    report.message = "NR active: " + std::to_string(s.running.passes ? s.running.passes : 1u) +
                     ((s.running.passes == 1 || !s.running.passes) ? " pass" : " passes") +
                     " (Edit Cache " + std::to_string(std::max(1u, edit_cadence)) + "x)";
}
bool Pipeline::Process(const FrameInput &input, const NeuralRenderingSettings &cfg, bool focused) {
    auto &s = *impl_;
    auto &report = s.status;
    // Fast path: Temporal Edit Cache reprojection in Post-SR mode skips D3D12
    // interop and nvngx_dlssnr.dll completely on intermediate cadence frames.
    // Disable when FineTune spatial frequency/halo controls are active so
    // cached frames never strobe against full NR frames.
    const bool ft_spatial = cfg.fine_tune.enabled &&
                            (cfg.fine_tune.texture != 1.0f || cfg.fine_tune.clarity != 1.0f ||
                             cfg.fine_tune.large_scale_tone != 1.0f || cfg.fine_tune.halo_removal > 0.0f ||
                             cfg.fine_tune.dark_halos > 0.0f);
    auto prev_cmp = s.previous_settings;
    prev_cmp.view_mode = cfg.view_mode;
    if (cfg.enabled && (!cfg.pause_on_focus_loss || focused) && !s.failed && !s.recreate && !s.reset_next &&
        !input.reset && !input.images.color_jittered && !ft_spatial && cfg.edit_cadence > 1 &&
        s.cadence_remaining > 0 && s.images.HasHistory() && s.frame_seen &&
        input.frame_id == s.previous_frame + 1 && input.sr_feature == s.previous_sr &&
        input.images.guide_width == s.previous_guide_width &&
        input.images.guide_height == s.previous_guide_height && cfg == prev_cmp &&
        s.engine.Ready() && s.attached && s.running.width && s.running.height) {
        LARGE_INTEGER cpu_start{};
        QueryPerformanceCounter(&cpu_start);
        auto f = input.images;
        f.linear_hdr = input.hdr;
        f.temporal_residual = true;
        f.reproject_only = true;
        f.reset_residual = false;
        std::string error;
        if (s.images.Composite(s.attached.Get(), f, s.running.width, s.running.height, nullptr, nullptr, error,
                               &cfg)) {
            s.note_cpu_ms(Impl::qpc_elapsed_ms(cpu_start));
            if (report.gpu_timing_valid)
                report.effective_ms = report.gpu_ms / static_cast<float>(std::clamp(cfg.edit_cadence, 1u, 4u));
            --s.cadence_remaining;
            s.previous_frame = input.frame_id;
            s.previous_jitter_x = f.jitter_x;
            s.previous_jitter_y = f.jitter_y;
            s.have_previous_jitter = std::isfinite(f.jitter_x) && std::isfinite(f.jitter_y);
            report.active = true;
            report.paused = false;
            report.failed = false;
            ++report.cached_frames;
            ++report.applied;
            report.message = "NR active: " + std::to_string(s.running.passes) +
                             (s.running.passes == 1 ? " pass" : " passes") + " (Edit Cache " +
                             std::to_string(cfg.edit_cadence) + "x)";
            return true;
        }
        s.cadence_remaining = 0;
    }
    return BeginAsync(input, cfg, focused) && FinishAsync();
}
bool Pipeline::Shutdown(unsigned timeout_ms, std::string &error) {
    if (!impl_)
        return true;
    const auto deadline = GetTickCount64() + timeout_ms;
    do {
        if (impl_->retire(error)) {
            impl_->images.Shutdown();
            impl_->attached.Reset();
            return true;
        }
        if (!timeout_ms || GetTickCount64() >= deadline)
            return false;
        Sleep(1);
    } while (true);
}
PipelineStatus Pipeline::Status() const {
    return impl_->status;
}
} // namespace xivrender::nr
