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
inline FrameGeneration latency_provider(const FrameGenerationSettings &settings,
                                        std::uint32_t vendor_id = 0) {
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
    case LatencyReduction::Reflex: return FrameGeneration::DlssG;
    default:
        // Automatic: match the GPU vendor's native low-latency SDK.
        if (vendor_id == 0x1002u) return FrameGeneration::FsrFG; // AMD -> Anti-Lag 2
        if (vendor_id == 0x8086u) return FrameGeneration::XeFG;  // Intel -> XeLL
        return FrameGeneration::DlssG;                           // NVIDIA / unknown -> Reflex
    }
}
inline bool presentation_requested(const FrameGenerationSettings &settings,
                                   std::uint32_t vendor_id = 0) {
    return (settings.enabled && settings.backend != FrameGeneration::Off) ||
           latency_provider(settings, vendor_id) != FrameGeneration::Off;
}
// NVIDIA DLSS-G refuses to interpolate unfocused windows (0/2797 background
// samples) while keeping eBlockPresentingClientQueue and shared-resource tags
// active if left in eOn. Suspending DLSS-G with eRetainResourcesWhenOff when
// unfocused—and any provider when minimized—avoids wasted D3D11/D3D12 work and
// cross-device fence contention while keeping XeFG/FSR active unfocused.
inline bool allow_interpolation_for_window(FrameGeneration provider, bool focused, bool minimized) {
    if (provider == FrameGeneration::Off || minimized)
        return false;
    if (provider == FrameGeneration::DlssG && !focused)
        return false;
    return true;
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
inline bool use_native_dynamic_fg(bool dynamic_enabled, bool native_supported,
                                  unsigned dyn_min, unsigned dyn_max, unsigned backend_max) {
    return dynamic_enabled && native_supported && backend_max >= 2 && dyn_min < dyn_max;
}

// Shapes Streamline's dynamicTargetFrameRate so NVIDIA's native fractional
// DLSSGMode::eDynamic obeys custom [minimum, maximum] multiplier bounds while
// avoiding per-frame option churn and Reflex/VRR min-clamp oscillation.
class BoundedFractionalTarget {
    double average_ms_ = 0;
    unsigned active_target_ = 0;
    unsigned base_target_ = 0;
    unsigned min_factor_ = 2;
    unsigned max_factor_ = 6;
    std::uint64_t last_update_ = 0;
    bool initialized_ = false;
    bool min_clamped_ = false;
    bool max_clamped_ = false;
  public:
    void reset() {
        average_ms_ = 0;
        active_target_ = 0;
        initialized_ = false;
        min_clamped_ = max_clamped_ = false;
    }
    unsigned update(double ms, unsigned target, unsigned minimum, unsigned maximum,
                    unsigned backend_max, std::uint64_t now,
                    double observed_ratio = 0.0, bool ratio_valid = false) {
        const unsigned ceiling = std::max(2u, backend_max);
        const unsigned hi = std::clamp(maximum, 2u, ceiling);
        const unsigned lo = std::clamp(minimum, 2u, hi);
        const unsigned clamped_target = std::clamp(target, 30u, 1000u);
        if (!initialized_ || base_target_ != clamped_target ||
            min_factor_ != lo || max_factor_ != hi || now < last_update_) {
            base_target_ = clamped_target;
            min_factor_ = lo;
            max_factor_ = hi;
            active_target_ = clamped_target;
            average_ms_ = (std::isfinite(ms) && ms >= 1.0 && ms <= 250.0) ? ms : 0.0;
            last_update_ = now;
            initialized_ = true;
            min_clamped_ = max_clamped_ = false;
            return active_target_;
        }
        if (lo == 2u && hi == ceiling) {
            active_target_ = clamped_target;
            min_clamped_ = max_clamped_ = false;
            return active_target_;
        }
        if (!std::isfinite(ms) || ms < 1.0 || ms > 250.0)
            return active_target_;
        // Calm 1000 ms EMA of real-frame interval so brief jitter does not churn options.
        average_ms_ += average_ms_ ? (ms - average_ms_) * (1.0 - std::exp(-ms / 1000.0)) : ms;
        const double real_fps = 1000.0 / average_ms_;
        const bool enforce_min = lo > 2u;
        const bool enforce_max = hi < ceiling;
        double desired = double(clamped_target);
        bool want_min = false;
        bool want_max = false;
        if (enforce_max) {
            // Slight 2% margin under hi so fractional cadence stays <= max.
            const double max_fps = real_fps * (double(hi) - 0.02);
            if (desired > max_fps) {
                desired = max_fps;
                want_max = true;
            }
        }
        if (enforce_min) {
            const double min_fps = real_fps * double(lo);
            if (desired < min_fps) {
                desired = min_fps;
                want_min = true;
            }
        }
        // Reflex/VRR anti-oscillation: while min-clamped, do not lower the elevated
        // target while Reflex is pacing real FPS down right at the floor
        // (observed_ratio near lo). Only release downward once ratio rises above lo
        // or the max ceiling takes over.
        if (min_clamped_ && !want_max && desired < double(active_target_) &&
            ratio_valid && observed_ratio <= double(lo) + 0.15) {
            return active_target_;
        }
        // Symmetric max-clamp anti-oscillation to avoid ~500 ms target pulsing
        // during camera pans when real FPS fluctuates slightly under the ceiling.
        if (max_clamped_ && !want_min && desired < double(active_target_) &&
            ratio_valid && observed_ratio <= double(hi) + 0.05 &&
            double(active_target_) - desired < std::max(10.0, double(active_target_) * 0.10)) {
            return active_target_;
        }
        const unsigned rounded = std::clamp(unsigned(std::lround(desired)), 30u, 1000u);
        const bool entering_or_leaving = (want_min != min_clamped_) || (want_max != max_clamped_);
        const double delta = std::abs(double(rounded) - double(active_target_));
        const double deadband = std::max(6.0, double(active_target_) * 0.06);
        const bool ratio_breach = ratio_valid &&
                                  ((enforce_max && observed_ratio > double(hi) + 0.20) ||
                                   (lo > 2u && observed_ratio < double(lo) - 0.20));
        const unsigned cooldown = ratio_breach ? 600u : 1500u;
        if ((delta >= deadband || (entering_or_leaving && rounded == clamped_target && delta >= 1.0)) &&
            now - last_update_ >= cooldown) {
            active_target_ = rounded;
            last_update_ = now;
            min_clamped_ = want_min;
            max_clamped_ = want_max;
        }
        return active_target_;
    }
};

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
