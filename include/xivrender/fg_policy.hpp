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
    unsigned skip_switch_samples_ = 0;
    double probe_reference_ = 0, learned_target_ = 0, failed_output_ = 0;
    bool upshift_verifying_ = false;
    unsigned upshift_from_ = 2;
    double upshift_baseline_ = 0;
  public:
    unsigned update(double ms, unsigned target, unsigned maximum, bool enabled, unsigned fixed,
                    std::uint64_t now, bool fast_downshift = false, unsigned minimum = 2,
                    bool calm_switching = false) {
        const auto ceiling = std::max(2u, maximum);
        const auto floor = std::clamp(minimum, 2u, ceiling);
        const auto bounded = std::clamp(current_, floor, ceiling);
        const unsigned base_retry = calm_switching ? 15000u : 8000u;
        const unsigned initial_probe_delay = calm_switching ? 8000u : 4000u;
        const unsigned switch_skips = calm_switching ? 3u : (fast_downshift ? 1u : 0u);
        if (!enabled) {
            current_ = std::clamp(fixed, 2u, ceiling);
            tracking_ = probing_ = upshift_verifying_ = false;
            average_ = 0; candidate_ = 0; skip_switch_samples_ = 0;
            return current_;
        }
        if (!tracking_ || bounded != current_ || target != target_) {
            retry_ms_ = base_retry;
            failed_output_ = 0;
            skip_switch_samples_ = 0;
            upshift_verifying_ = false;
            current_ = bounded; target_ = target; changed_ = now;
            average_ = 0; candidate_ = 0; tracking_ = true; probing_ = false; learned_target_ = 0;
            probe_after_ = now + initial_probe_delay;
        }
        // Source intervals right after changing factor contain reconfiguration /
        // swapchain-drain time and cannot predict steady-state throughput.
        if (skip_switch_samples_) {
            --skip_switch_samples_;
            return current_;
        }
        if (!std::isfinite(ms) || ms < 1 || ms > 250 || !target || now < changed_) {
            average_ = 0; candidate_ = 0; changed_ = now;
            if (probing_) current_ = std::min(ceiling, current_ + 1);
            probing_ = false; upshift_verifying_ = false; learned_target_ = 0;
            probe_after_ = now + initial_probe_delay;
            return current_;
        }
        // Elapsed-time smoothing, asymmetric headroom and dwell, plus cap-aware
        // downshift probing. calm_switching (used for DLSS-G / FSR-FG) widens
        // hysteresis and slows probing to avoid factor-change microstuttering.
        const double smooth_ms = calm_switching ? 1000.0 : 500.0;
        average_ += average_ ? (ms - average_) * (1.0 - std::exp(-ms / smooth_ms)) : ms;
        const auto fps = 1000.0 / average_;
        const double output = fps * current_;
        // If an upshift yielded no meaningful displayed-FPS gain (e.g. Reflex/VRR
        // or display cap is below target), learn that ceiling and return to the
        // lower factor once instead of oscillating between them.
        if (upshift_verifying_) {
            const unsigned verify_ms = calm_switching ? 2000u : 1000u;
            if (now - changed_ >= verify_ms) {
                upshift_verifying_ = false;
                if (upshift_from_ >= floor && upshift_from_ < current_ &&
                    upshift_baseline_ > 0 && output <= upshift_baseline_ * 1.04) {
                    learned_target_ = std::min<double>(std::max(output, upshift_baseline_), target);
                    current_ = upshift_from_;
                    changed_ = now;
                    candidate_ = 0;
                    average_ = 0;
                    skip_switch_samples_ = switch_skips;
                    failed_output_ = 0;
                    probe_after_ = now + retry_ms_;
                    retry_ms_ = std::min(120000u, retry_ms_ * 2);
                    return current_;
                }
            }
        }
        // A driver, the game, Reflex, XeLL or VRR can pace the real frames. Try a
        // lower factor against the throughput we actually delivered, including
        // when an external limit is below the requested target.
        if (probing_) {
            const unsigned probe_window = calm_switching ? 1000u : 500u;
            if (now - changed_ < probe_window) return current_;
            probing_ = false;
            if (output < std::min<double>(probe_reference_, target) * .96) {
                current_ = std::min(ceiling, current_ + 1);
                changed_ = now;
                failed_output_ = probe_reference_;
                probe_after_ = now + retry_ms_;
                retry_ms_ = std::min(120000u, retry_ms_ * 2);
                skip_switch_samples_ = switch_skips;
                candidate_ = 0;
                average_ = 0;
                return current_;
            }
            learned_target_ = std::min<double>(probe_reference_, target);
            failed_output_ = 0;
            retry_ms_ = base_retry;
        }
        if (failed_output_ && now - changed_ >= 2000 &&
            std::abs(output - failed_output_) > failed_output_ * .20) {
            failed_output_ = 0;
            retry_ms_ = base_retry;
            probe_after_ = std::min(probe_after_, now + (calm_switching ? 4000u : 2000u));
        }
        if (fast_downshift && current_ > floor && now >= probe_after_ &&
            now - changed_ >= initial_probe_delay &&
            (current_ == ceiling || output >= (learned_target_ ? learned_target_ : target) * .93)) {
            probe_reference_ = output;
            --current_;
            skip_switch_samples_ = switch_skips;
            changed_ = now;
            candidate_ = 0;
            average_ = 0;
            probing_ = true;
            upshift_verifying_ = false;
            return current_;
        }
        // A higher rate can signal that a background or driver cap was lifted.
        // Resume seeking the configured target, even when 2X currently falls short.
        if (learned_target_ && output > learned_target_ * 1.08) learned_target_ = 0;
        const double delivery_target = learned_target_ ? learned_target_ : target;
        const double upshift_ratio = learned_target_ ? .88 : .93;
        unsigned wanted = current_;
        if (current_ < ceiling && output < delivery_target * upshift_ratio) {
            ++wanted;
            if (fast_downshift) {
                while (wanted < ceiling && fps * wanted < delivery_target * upshift_ratio) ++wanted;
            }
        }
        else {
            const double headroom = calm_switching ? 1.12 : (fast_downshift ? 1.05 : 1.10);
            while (wanted > floor && fps * (wanted - 1) > target * headroom) {
                --wanted;
                if (!fast_downshift || calm_switching) break;
            }
        }
        if (wanted == current_) { candidate_ = 0; return current_; }
        if (candidate_ != wanted) { candidate_ = wanted; candidate_since_ = now; return current_; }
        const bool quick = fast_downshift && !calm_switching && wanted < current_;
        const auto dwell = calm_switching ? (wanted > current_ ? 2000u : 2500u)
                                          : (wanted > current_ ? 1000u : quick ? 350u : 2000u);
        const auto cooldown = calm_switching ? 5000u : (quick ? 500u : 3000u);
        if (now - changed_ >= cooldown && now - candidate_since_ >= dwell) {
            const bool upshifting = wanted > current_;
            const unsigned prior = current_;
            const bool recent_change = now - changed_ < 30000u;
            current_ = wanted; changed_ = now; candidate_ = 0; average_ = 0;
            skip_switch_samples_ = switch_skips;
            failed_output_ = 0;
            if (upshifting) {
                upshift_verifying_ = true;
                upshift_from_ = prior;
                upshift_baseline_ = output;
            } else {
                upshift_verifying_ = false;
            }
            if (calm_switching && recent_change)
                retry_ms_ = std::min(120000u, retry_ms_ * 2);
            else
                retry_ms_ = base_retry;
            probe_after_ = now + (calm_switching && recent_change ? retry_ms_ : initial_probe_delay);
        }
        return current_;
    }
};
} // namespace xivrender::fg
