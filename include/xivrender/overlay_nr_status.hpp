#pragma once
// Steady NR status text for both menu layouts.
//
// With Temporal Edit Cache on (edit_cadence 2-4), the NR pipeline alternates between full NR frames
// ("NR active: 1 pass after DLSS") and cached frames ("NR active: 1 pass (Edit Cache 2x)"), so the
// status line changed every frame and flickered. This shows one steady line instead. Menu text only;
// the pipeline's own messages are unchanged.

#include <string>

namespace xivrender::overlay_ui {

inline std::string steady_nr_status(std::string line, unsigned edit_cadence) {
    if (edit_cadence <= 1 || line.rfind("NR active: ", 0) != 0)
        return line;
    const auto p = line.find(" pass");
    if (p == std::string::npos)
        return line;
    const auto end = line.compare(p, 7, " passes") == 0 ? p + 7 : p + 5;
    return line.substr(0, end) + " (Edit Cache " + std::to_string(edit_cadence) + "x)";
}

} // namespace xivrender::overlay_ui
