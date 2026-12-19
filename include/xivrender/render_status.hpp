#pragma once
#include "app.hpp"
#include "nr_pipeline.hpp"

namespace xivrender::rendering_status {
// True while the main scene still gets DLSS frames (evaluated_resolution alone stays set forever).
inline bool dlss_recent(const Status &s, std::uint64_t now) {
    return s.evaluated_resolution && (now < s.last_evaluation_tick || now - s.last_evaluation_tick <= 2000);
}
inline std::string dlss(const Status &s, std::uint64_t now) {
    if (!s.native_dlss_hooks)
        return s.dlss_startup;
    if (!s.dlss_calls)
        return "DLSS hooks are ready; the game has not submitted a DLSS frame yet";
    if (!s.evaluations)
        return "DLSS calls received; no successful main-scene frame accepted yet";
    if (now >= s.last_evaluation_tick && now - s.last_evaluation_tick > 2000)
        return "No recent main-scene DLSS frames; native scene processing is waiting";
    return "Receiving native DLSS frames";
}
inline std::string nr(const nr::PipelineStatus &s, bool enabled) {
    if (enabled && s.requested_runtime.empty() && (s.message.empty() || s.message == "NR is disabled"))
        return "NR has not received a native scene frame; check the DLSS status above";
    return s.message;
}
// Keep the clipboard and periodic logs on the same diagnostic contract. In
// particular, logs enabled after startup must retain the original blocker.
inline std::string summary(const Status &s, const nr::PipelineStatus &n, bool nr_enabled,
                           const std::string &fg, std::uint64_t now) {
    return "DLSS: " + dlss(s, now) + "; startup=" + s.dlss_startup +
        "; frame=" + s.dlss_frame + "; native=" + s.message +
        "; hooks=" + std::to_string(s.native_dlss_hooks) +
        "; native_quality=" + std::to_string(s.native_quality) +
        "; conflict=" + std::to_string(s.conflict) +
        "; calls=" + std::to_string(s.dlss_calls) +
        "; successes=" + std::to_string(s.dlss_successes) +
        "; scene_frames=" + std::to_string(s.evaluations) +
        "; expected_scene=" + std::to_string(s.display_width) + "x" + std::to_string(s.display_height) +
        "; FG: " + fg + "; NR: " + nr(n, nr_enabled);
}
} // namespace xivrender::rendering_status
