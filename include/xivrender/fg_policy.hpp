#pragma once
#include "settings.hpp"
#include <dxgiformat.h>
#include <dxgi.h>
#include <algorithm>
#include <cmath>
namespace xivrender::fg {
inline unsigned presentation_flags(FrameGeneration, unsigned interval, unsigned flags,
                                   bool windowed_tearing_supported) {
    flags &= ~DXGI_PRESENT_DO_NOT_WAIT;
    if (interval) return flags & ~DXGI_PRESENT_ALLOW_TEARING;
    if (windowed_tearing_supported)
        flags |= DXGI_PRESENT_ALLOW_TEARING;
    else flags &= ~DXGI_PRESENT_ALLOW_TEARING;
    return flags;
}
// Latency reduction also benefits ordinary real frames. The legacy INI key
// `reflex` enables the separately selected controller with interpolation off.
// DLSS-G/XeFG retain their required native latency integration.
inline FrameGeneration latency_provider(const FrameGenerationSettings &settings) {
    // These SDKs require their own latency integration. Do not stack a
    // second controller and two independent CPU sleeps on the same frame.
    if (settings.enabled && (settings.backend == FrameGeneration::DlssG ||
                             settings.backend == FrameGeneration::XeFG))
        return settings.backend;
    if (((!settings.enabled || settings.backend == FrameGeneration::Off) && !settings.reflex) ||
        settings.latency == LatencyReduction::Off)
        return FrameGeneration::Off;
    switch (settings.latency) {
    case LatencyReduction::XeLL: return FrameGeneration::XeFG;
    case LatencyReduction::AntiLag2: return FrameGeneration::FsrFG;
    default: return FrameGeneration::DlssG;
    }
}
inline bool presentation_requested(const FrameGenerationSettings &settings) {
    return (settings.enabled && settings.backend != FrameGeneration::Off) ||
           latency_provider(settings) != FrameGeneration::Off;
}
inline unsigned maximum_factor(FrameGeneration backend, unsigned runtime_max, bool unlock, bool fsr_mfg = false) {
    if (backend == FrameGeneration::Off)
        return 1;
    if (backend == FrameGeneration::FsrFG)
        return std::min(fsr_mfg ? 6u : 2u, runtime_max);
    if (backend == FrameGeneration::XeFG)
        return std::min(unlock ? 6u : runtime_max, std::max(2u, runtime_max));
    return std::min(6u, runtime_max);
}
inline bool supported_format(FrameGeneration backend, DXGI_FORMAT format, bool hdr) {
    if (!hdr)
        return format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM;
    return format == DXGI_FORMAT_R10G10B10A2_UNORM ||
           ((backend == FrameGeneration::FsrFG || backend == FrameGeneration::Off) &&
            format == DXGI_FORMAT_R16G16B16A16_FLOAT);
}
inline DXGI_FORMAT requested_output_format(const HdrSettings &settings) {
    if (!settings.enabled)
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    return settings.output == HdrOutput::ScRgb16Float ? DXGI_FORMAT_R16G16B16A16_FLOAT
                                                     : DXGI_FORMAT_R10G10B10A2_UNORM;
}
inline HdrSettings committed_output_settings(HdrSettings requested, DXGI_FORMAT format) {
    // A failed handoff retains the old output. Tone mapping must follow the
    // committed swapchain, even while the user request remains pending.
    requested.enabled = format == DXGI_FORMAT_R10G10B10A2_UNORM ||
                        format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    requested.output = format == DXGI_FORMAT_R16G16B16A16_FLOAT ? HdrOutput::ScRgb16Float
                       : requested.enabled ? HdrOutput::Pq10 : HdrOutput::Sdr8;
    return requested;
}
// Manual dMFG fallback uses base-frame time, never the generated Present rate.
// Changes require a sustained decision and never mutate an in-flight packet.
class DynamicFactor {
    double average_ = 0;
    std::uint64_t changed_ = 0, candidate_since_ = 0;
    unsigned candidate_ = 0, current_ = 2, target_ = 0;
    bool tracking_ = false, probing_ = false;
    std::uint64_t probe_after_ = 0, at_cap_since_ = 0;
  public:
    unsigned update(double ms, unsigned target, unsigned maximum, bool enabled, unsigned fixed,
                    std::uint64_t now, bool fast_downshift = false, bool output_limited = false) {
        const auto ceiling = std::max(2u, maximum);
        const auto bounded = std::clamp(current_, 2u, ceiling);
        if (!enabled) {
            current_ = std::clamp(fixed, 2u, ceiling);
            tracking_ = probing_ = false; average_ = 0; candidate_ = 0;
            return current_;
        }
        if (!tracking_ || bounded != current_ || target != target_) {
            current_ = bounded; target_ = target; changed_ = now;
            average_ = 0; candidate_ = 0; tracking_ = true; probing_ = false; at_cap_since_ = 0; probe_after_ = now + 4000;
        }
        if (!std::isfinite(ms) || ms < 1 || ms > 250 || !target || now < changed_) {
            average_ = 0; candidate_ = 0; changed_ = now;
            return current_;
        }
        // Port the locally tested OptiScaler policy: elapsed-time smoothing,
        // asymmetric headroom and dwell, one step at a time, 3s between changes.
        average_ += average_ ? (ms - average_) * (1.0 - std::exp(-ms / 500.0)) : ms;
        const auto fps = 1000.0 / average_;
        // At the cap, wall time includes the limiter. Try one lower factor
        // after stable delivery; promptly restore it if the target is missed.
        const bool at_cap = fast_downshift && output_limited &&
                            std::abs(fps * current_ - target) <= target * .025;
        if (!at_cap) at_cap_since_ = 0;
        else if (!at_cap_since_) at_cap_since_ = now;
        if (at_cap && current_ > 2 && !probing_ && now - at_cap_since_ >= 2000 && now >= probe_after_ &&
            now - changed_ >= 4000) {
            --current_; probing_ = true; at_cap_since_ = 0; changed_ = now; candidate_ = 0; average_ = 0;
            return current_;
        }
        if (probing_ && now - changed_ >= 500) {
            probing_ = false;
            if (fps * current_ < target * .93) {
                current_ = std::min(ceiling, current_ + 1);
                probe_after_ = now + 30000; changed_ = now; candidate_ = 0; average_ = 0;
                return current_;
            }
        }
        unsigned wanted = current_;
        if (current_ < ceiling && fps * current_ < target * .93) ++wanted;
        else {
            const double headroom = fast_downshift ? 1.05 : 1.10;
            while (wanted > 2 && fps * (wanted - 1) > target * headroom) {
                --wanted;
                if (!fast_downshift) break;
            }
        }
        if (wanted == current_) { candidate_ = 0; return current_; }
        if (candidate_ != wanted) { candidate_ = wanted; candidate_since_ = now; return current_; }
        const bool quick = fast_downshift && wanted < current_;
        const auto dwell = wanted > current_ ? 1000u : quick ? 350u : 2000u;
        if (now - changed_ >= (quick ? 500u : 3000u) && now - candidate_since_ >= dwell) {
            current_ = wanted; changed_ = now; candidate_ = 0; average_ = 0;
        }
        return current_;
    }
};
} // namespace xivrender::fg
