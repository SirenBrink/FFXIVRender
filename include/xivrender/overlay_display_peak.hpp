#pragma once
// Peak brightness the game's display reports to Windows (DXGI MaxLuminance), for both menu layouts.
// Used as the manual Peak brightness Reset value instead of a fixed 1000 nits. Turning
// "Use display HDR format and peak brightness" off keeps the user's own manual value.
// Menu-side only: reads the same display information the automatic mode already uses.

#include "xivrender/hdr.hpp"
#include "xivrender/settings.hpp"
#include <cmath>

namespace xivrender::overlay_ui {

// Whole nits, or 0 when the display hasn't reported a usable HDR peak (80-10000 nits).
inline float reported_display_peak(const Settings &s) {
    Settings probe = s;
    probe.hdr.automatic_display = true;
    probe.hdr.peak_nits = 0.0f; // stays 0 unless the display reports a valid HDR peak
    probe.hdr.paper_white_nits = 0.0f;
    const float peak = hdr::display_settings(probe).peak_nits;
    return peak >= 80.0f ? std::round(peak) : 0.0f;
}

// Manual Peak brightness default: the display's peak, else XIVRender's 1000 nits.
inline float default_peak(const Settings &s) {
    const float peak = reported_display_peak(s);
    return peak > 0.0f ? peak : 1000.0f;
}

} // namespace xivrender::overlay_ui
