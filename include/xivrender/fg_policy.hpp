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
inline bool supported_format(FrameGeneration backend, DXGI_FORMAT format, bool hdr, bool fsr_mfg = false) {
    if (!hdr)
        return format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM;
    return format == DXGI_FORMAT_R10G10B10A2_UNORM ||
           ((backend == FrameGeneration::Off || (backend == FrameGeneration::FsrFG && !fsr_mfg)) &&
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
    std::uint64_t probe_after_ = 0;
    unsigned retry_ms_ = 8000;
    bool skip_switch_sample_ = false;
    double probe_reference_ = 0, learned_target_ = 0, failed_output_ = 0;
  public:
    unsigned update(double ms, unsigned target, unsigned maximum, bool enabled, unsigned fixed,
                    std::uint64_t now, bool fast_downshift = false, unsigned minimum = 2) {
        const auto ceiling = std::max(2u, maximum);
        const auto floor = std::clamp(minimum, 2u, ceiling);
        const auto bounded = std::clamp(current_, floor, ceiling);
        if (!enabled) {
            current_ = std::clamp(fixed, 2u, ceiling);
            tracking_ = probing_ = false; average_ = 0; candidate_ = 0;
            return current_;
        }
        if (!tracking_ || bounded != current_ || target != target_) {
            retry_ms_ = 8000;
            failed_output_ = 0;
            skip_switch_sample_ = false;
            current_ = bounded; target_ = target; changed_ = now;
            average_ = 0; candidate_ = 0; tracking_ = true; probing_ = false; learned_target_ = 0; probe_after_ = now + 4000;
        }
        // The first source interval after changing Intel's count contains
        // reconfiguration time. It cannot predict throughput at the new factor.
        if (skip_switch_sample_) {
            skip_switch_sample_ = false;
            return current_;
        }
        if (!std::isfinite(ms) || ms < 1 || ms > 250 || !target || now < changed_) {
            average_ = 0; candidate_ = 0; changed_ = now;
            if (probing_) current_ = std::min(ceiling, current_ + 1);
            probing_ = false; learned_target_ = 0; probe_after_ = now + 4000;
            return current_;
        }
        // Port the locally tested OptiScaler policy: elapsed-time smoothing,
        // asymmetric headroom and dwell, one step at a time, 3s between changes.
        average_ += average_ ? (ms - average_) * (1.0 - std::exp(-ms / 500.0)) : ms;
        const auto fps = 1000.0 / average_;
        const double output = fps * current_;
        // A driver, the game, XeLL or VRR can pace the real frames. Try a lower
        // factor against the throughput we actually delivered, including when an
        // external limit is below the requested target.
        if (probing_) {
            if (now - changed_ < 500) return current_;
            probing_ = false;
            if (output < std::min<double>(probe_reference_, target) * .96) {
                current_ = std::min(ceiling, current_ + 1);
                changed_ = now;
                failed_output_ = probe_reference_;
                probe_after_ = now + retry_ms_;
                retry_ms_ = std::min(120000u, retry_ms_ * 2);
                skip_switch_sample_ = true;
                candidate_ = 0;
                average_ = 0;
                return current_;
            }
            learned_target_ = std::min<double>(probe_reference_, target);
            failed_output_ = 0;
            retry_ms_ = 8000;
        }
        if (failed_output_ && now - changed_ >= 2000 &&
            std::abs(output - failed_output_) > failed_output_ * .20) {
            failed_output_ = 0;
            retry_ms_ = 8000;
            probe_after_ = std::min(probe_after_, now + 2000);
        }
        if (fast_downshift && current_ > floor && now >= probe_after_ && now - changed_ >= 4000 &&
            (current_ == ceiling || output >= (learned_target_ ? learned_target_ : target) * .93)) {
            probe_reference_ = output;
            --current_;
            skip_switch_sample_ = true;
            changed_ = now;
            candidate_ = 0;
            average_ = 0;
            probing_ = true;
            return current_;
        }
        // A higher rate can signal that a background or driver cap was lifted.
        // Resume seeking the configured target, even when 2X currently falls short.
        if (learned_target_ && output > learned_target_ * 1.08) learned_target_ = 0;
        const double delivery_target = learned_target_ ? learned_target_ : target;
        unsigned wanted = current_;
        if (current_ < ceiling && output < delivery_target * .93) {
            ++wanted;
            if (fast_downshift) {
                while (wanted < ceiling && fps * wanted < delivery_target * .93) ++wanted;
            }
        }
        else {
            const double headroom = fast_downshift ? 1.05 : 1.10;
            while (wanted > floor && fps * (wanted - 1) > target * headroom) {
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
            skip_switch_sample_ = fast_downshift;
            failed_output_ = 0;
            retry_ms_ = 8000;
            probe_after_ = now + 4000;
        }
        return current_;
    }
};
} // namespace xivrender::fg
