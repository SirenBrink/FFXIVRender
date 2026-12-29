#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace xivrender {

enum class FailureCategory {
    None,
    IncompatibleHardware,
    UnsupportedDriver,
    MissingOrCorruptFile,
    ConfigurationConflict,
    MemoryPressure,
    TransientRuntime,
};

struct FailureDiagnosis {
    FailureCategory category = FailureCategory::None;
    bool retryable = false;
    std::string detail;
    std::string remediation;

    explicit operator bool() const noexcept {
        return category != FailureCategory::None;
    }
};

inline const char *failure_category_name(FailureCategory category) noexcept {
    switch (category) {
    case FailureCategory::IncompatibleHardware:
        return "Incompatible hardware";
    case FailureCategory::UnsupportedDriver:
        return "Unsupported driver or OS";
    case FailureCategory::MissingOrCorruptFile:
        return "Missing or corrupted file";
    case FailureCategory::ConfigurationConflict:
        return "Configuration or addon conflict";
    case FailureCategory::MemoryPressure:
        return "Insufficient GPU memory";
    case FailureCategory::TransientRuntime:
        return "Runtime error";
    default:
        return "None";
    }
}

namespace detail {
inline std::string to_lower_ascii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text)
        out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

inline bool contains_any(std::string_view haystack, std::initializer_list<std::string_view> needles) {
    for (const auto needle : needles)
        if (haystack.find(needle) != std::string_view::npos)
            return true;
    return false;
}
} // namespace detail

// Classify a technical failure message (and optional NGX/HRESULT code) into a
// user-facing root-cause category, retryability policy, and actionable hint.
// Permanent causes (hardware, driver, corrupt/missing files, config conflicts)
// must not thrash the GPU/swapchain with futile restart loops.
inline FailureDiagnosis diagnose_failure(std::string_view raw_message, std::uint32_t error_code = 0) {
    FailureDiagnosis result;
    result.detail = std::string(raw_message);
    if (raw_message.empty() && !error_code)
        return result;

    const auto lower = detail::to_lower_ascii(raw_message);

    // 1. GPU memory pressure (always monitored/retryable as VRAM frees up).
    if (error_code == 0xbad0000du || error_code == 0x8007000eu ||
        detail::contains_any(lower, {"0xbad0000d", "0x8007000e", "-2147024882", "outofgpumemory",
                                     "out of memory", "insufficient nr vram", "release vram", "paused for vram",
                                     "memory budget", "exceeds capture memory"})) {
        result.category = FailureCategory::MemoryPressure;
        result.retryable = true;
        result.remediation = "Close GPU-heavy apps or lower model resolution / pass count; XIVRender will retry when VRAM frees up.";
        return result;
    }

    // 2. Missing, tampered, unsigned, or corrupted files.
    if (error_code == 0x80070002u || error_code == 0x8007007eu || error_code == 0x800700c1u ||
        detail::contains_any(lower, {"cannot load", "missing ", "not found", "signature validation failed",
                                     "sha256", "differs from the pinned", "invalid dlss-g provider pe",
                                     "invalid dlss-g provider nt", "prepare-sm86-runtime", "prepare-d3d12-runtime",
                                     "private runtime", "could not be loaded", "runtime file",
                                     "compatibility runtime in xivrender/runtime", "export unavailable",
                                     "missing fg runtime api", "exports are unavailable", "unreadable"})) {
        result.category = FailureCategory::MissingOrCorruptFile;
        result.retryable = false;
        result.remediation = "Reinstall or verify XIVRender/runtime files and ensure antivirus did not quarantine any DLL.";
        return result;
    }

    // 3. Configuration or addon/environment conflicts.
    if (detail::contains_any(lower, {"does not support this output format", "needs 10-bit hdr",
                                     "require 10-bit pq", "another upscaler controller", "conflict",
                                     "invalid nr peripheral", "invalid nr model", "invalid native frame metadata",
                                     "another window already owns", "00_xivrenderphase", "rest isolation guard",
                                     "load order", "game layout needs verification",
                                     "native ffxiv validation failed", "unsupported executable"})) {
        result.category = FailureCategory::ConfigurationConflict;
        result.retryable = false;
        result.remediation = "Adjust the conflicting setting (such as 10-bit PQ HDR) or remove conflicting upscaler/HDR addons.";
        return result;
    }

    // 4. Incompatible hardware / GPU architecture.
    if (error_code == 0xbad00001u || error_code == 0x887a0004u ||
        detail::contains_any(lower, {"featurenotsupported", "not supported on this", "unsupported gpu",
                                     "unsupported adapter", "requires nvidia", "requires rtx",
                                     "cannot match the nvidia rendering adapter", "cuda architecture",
                                     "hardware scheduling", "hags", "hardware is not supported",
                                     "mfg unlock unavailable for this", "does not support",
                                     "adapter identity unavailable", "dxgi_error_unsupported"})) {
        result.category = FailureCategory::IncompatibleHardware;
        result.retryable = false;
        result.remediation = "This feature is not supported on the current GPU or Windows Hardware-Accelerated GPU Scheduling (HAGS) is off.";
        return result;
    }

    // 4b. Explicit transient device-removed / TDR / reset errors must retry
    // before Rule 5 checks driver keywords.
    if (error_code == 0x887a0005u || error_code == 0x887a0006u || error_code == 0x887a0007u ||
        detail::contains_any(lower, {"device removed", "device_removed", "device reset", "device_reset",
                                     "device hung", "device_hung", "driver reset"})) {
        result.category = FailureCategory::TransientRuntime;
        result.retryable = true;
        result.remediation = "GPU device reset or TDR occurred. XIVRender will retry automatically; if it persists, lower GPU load or overclock.";
        return result;
    }

    // 5. Unsupported / outdated driver or OS component.
    // 0xBAD0000C = NVSDK_NGX_Result_FAIL_OutOfDate.
    if (error_code == 0xbad0000cu ||
        detail::contains_any(lower, {"outofdate", "out of date", "d3d11.5", "d3d11.4",
                                     "private factory", "agility", "ngx core",
                                     "slinit", "interposer"})) {
        result.category = FailureCategory::UnsupportedDriver;
        result.retryable = false;
        result.remediation = "Update your GPU driver and Windows version, then restart the game.";
        return result;
    }

    // 6. Default: transient runtime / GPU / interop error — eligible for bounded auto-restart.
    result.category = FailureCategory::TransientRuntime;
    result.retryable = true;
    result.remediation = "XIVRender will attempt an automatic restart; if it persists, click Retry or lower GPU load.";
    return result;
}

// Bounded retry tracker with exponential backoff (2s, 4s, 8s by default).
// Permanent failures immediately mark retries exhausted without wasting GPU/swapchain cycles.
struct BoundedRetry {
    unsigned max_attempts = 3;
    unsigned attempts = 0;
    unsigned delay_seconds = 0;
    std::uint64_t next_tick = 0;
    bool permanent = false;

    void reset() noexcept {
        attempts = 0;
        delay_seconds = 0;
        next_tick = 0;
        permanent = false;
    }

    // Returns true if another automatic retry is scheduled, false if exhausted or permanent.
    bool record_failure(std::uint64_t now, bool retryable) noexcept {
        if (!retryable) {
            permanent = true;
            delay_seconds = 0;
            next_tick = 0;
            return false;
        }
        ++attempts;
        if (attempts > max_attempts) {
            delay_seconds = 0;
            next_tick = 0;
            return false;
        }
        delay_seconds = delay_seconds ? std::min(16u, delay_seconds * 2u) : 2u;
        next_tick = now + std::uint64_t(delay_seconds) * 1000ull;
        return true;
    }

    bool exhausted() const noexcept {
        return permanent || attempts > max_attempts;
    }

    bool ready(std::uint64_t now) const noexcept {
        return !exhausted() && next_tick != 0 && now >= next_tick;
    }

    bool waiting(std::uint64_t now) const noexcept {
        return !exhausted() && next_tick != 0 && now < next_tick;
    }

    unsigned remaining_seconds(std::uint64_t now) const noexcept {
        if (!waiting(now))
            return 0;
        return unsigned((next_tick - now + 999ull) / 1000ull);
    }
};

} // namespace xivrender
