#pragma once
#include "failure_diagnosis.hpp"
#include "nr_images.hpp"
#include "settings.hpp"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace xivrender::nr {
struct FrameInput {
    SourceFrame images;
    // Optional stable model grid reference for PreSR with native DRS.
    unsigned model_reference_width = 0, model_reference_height = 0;
    const void *sr_feature = nullptr;
    std::uint64_t frame_id = 0;
    bool reset = false, hdr = false, motion_jittered = false;
};
struct PipelineStatus {
    std::uint64_t presr_storage_bytes=0;
    bool active = false, paused = false, failed = false;
    unsigned width = 0, height = 0, passes = 0;
    std::string requested_runtime, active_runtime;
    std::string message = "NR is disabled", precision = "Selected runtime defaults";
    std::uint64_t creations = 0, evaluations = 0, applied = 0, skipped = 0, failures = 0, paced = 0;
    std::uint64_t cached_frames = 0;
    // Smoothed live NR processing time (milliseconds):
    // - gpu_ms: D3D12 GPU time of a full NR model evaluation.
    // - effective_ms: average GPU time per displayed frame (reflects Edit Cache savings).
    // - cpu_ms: CPU submission/composition overhead per frame.
    float gpu_ms = 0.0f, effective_ms = 0.0f, cpu_ms = 0.0f;
    bool gpu_timing_valid = false;
    std::uint64_t bottleneck_computed=0, bottleneck_reused=0;
    bool reuse_disabled=false;
    FailureCategory failure_category = FailureCategory::None;
    std::string failure_remediation;
    unsigned retry_attempts = 0, max_retries = 3;
    bool retries_exhausted = false;
};
// Single processing-thread owner. An enabled pipeline edits only successful
// native world-SR outputs. No caller-owned NGX parameters or temporal phases
// are modified. Normal frames use GPU waits. Exhausted command slots apply
// finite backpressure rather than intermittently omitting the NR effect.
class Pipeline {
  public:
    using BudgetQuery = bool (*)(ID3D11Device *, std::uint64_t &available);
    explicit Pipeline(BudgetQuery query = nullptr);
    ~Pipeline();
    Pipeline(const Pipeline &) = delete;
    Pipeline &operator=(const Pipeline &) = delete;
    void Attach(ID3D11Device *native_device, const std::filesystem::path &addon_root);
    bool Process(const FrameInput &, const NeuralRenderingSettings &, bool focused);
    // Split async submission for PreSR so D3D12 NR overlaps with D3D11 DLSS.
    bool BeginAsync(const FrameInput &, const NeuralRenderingSettings &, bool focused);
    bool FinishAsync();
    void CancelAsync();
    void NoteCachedFrame(unsigned edit_cadence, std::uint64_t frame_id);
    void Service(bool enabled);
    bool NeedsService() const;
    void Fault(const std::string &);
    void Retry();
    bool Shutdown(unsigned timeout_ms, std::string &error);
    PipelineStatus Status() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace xivrender::nr
