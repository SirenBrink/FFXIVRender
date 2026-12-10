#pragma once
// Shared "Classic | Modern" layout switch, drawn in the header of both menu layouts.
// Include after <imgui.h>. Same shape and position in both menus; each passes its own colors.

namespace xivrender::overlay_ui {

struct LayoutSwitchColors {
    ImVec4 frame;    // track background
    ImVec4 border;   // track outline
    ImVec4 on_bg;    // selected segment
    ImVec4 on_text;  // text on the selected segment
    ImVec4 off_text; // text on the other segment
    ImVec4 hover;    // hovered, unselected segment
};

// Set when the switch changes layout, so the menu drawn next frame still shows "unsaved changes"
// (each layout keeps its own footer state).
inline bool &layout_switch_pending() {
    static bool pending = false;
    return pending;
}

// Tab shared by both layouts, so switching layouts keeps you on the same page.
// 0 DLSS & Previews, 1 Frame Gen, 2 Neural Rendering, 3 HDR, 4 ReShade & Profiles, 5 Diagnostics.
// (Modern's Appearance tab has no Classic page and isn't stored here.)
inline int &shared_tab() {
    static int tab = 0;
    return tab;
}

// True on the first frame a layout is drawn after the other layout was drawn
// (not when the menu is simply closed and reopened). mine: 0 Classic, 1 Modern.
inline bool layout_switched_to(int mine) {
    static int last = -1;
    const bool switched = last != -1 && last != mine;
    last = mine;
    return switched;
}

inline float layout_switch_segment_pad(float s) { return 11.0f * s; }

inline float layout_switch_width(float s) {
    const float pad = layout_switch_segment_pad(s);
    return ImGui::CalcTextSize("Classic").x + ImGui::CalcTextSize("Modern").x + pad * 4.0f;
}

// layout: 0 = Classic (default), 1 = Modern. Drawn as "Classic | Modern".
// Returns true when the user picked the other layout.
inline bool layout_switch(unsigned &layout, float s, const LayoutSwitchColors &c) {
    static const char *const names[2] = {"Classic", "Modern"};
    static const unsigned values[2] = {0u, 1u};
    const float pad = layout_switch_segment_pad(s);
    const float h = ImGui::GetFrameHeight();
    const float rounding = 6.0f * s;
    const float inset = 2.0f * s;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float total = layout_switch_width(s);
    auto *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + total, origin.y + h), ImGui::GetColorU32(c.frame), rounding);

    bool changed = false;
    ImGui::PushID("##xiv_layout_switch");
    for (unsigned i = 0; i < 2; ++i) {
        if (i) {
            ImGui::SameLine(0.0f, 0.0f);
            // SameLine() returns to the top of the row; keep both segments at the same height.
            ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, origin.y));
        }
        const float w = ImGui::CalcTextSize(names[i]).x + pad * 2.0f;
        ImGui::PushID(int(i));
        if (ImGui::InvisibleButton("##seg", ImVec2(w, h)) && layout != values[i]) {
            layout = values[i];
            changed = true;
            layout_switch_pending() = true;
        }
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        const bool selected = layout == values[i];
        if (selected || hovered)
            dl->AddRectFilled(ImVec2(a.x + inset, a.y + inset), ImVec2(b.x - inset, b.y - inset),
                              ImGui::GetColorU32(selected ? c.on_bg : c.hover), rounding - inset);
        const ImVec2 ts = ImGui::CalcTextSize(names[i]);
        dl->AddText(ImVec2(a.x + (w - ts.x) * 0.5f, a.y + (h - ts.y) * 0.5f),
                    ImGui::GetColorU32(selected ? c.on_text : c.off_text), names[i]);
        if (hovered) {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(values[i] == 0u ? "Classic: XIVRender's original menu, in ReShade's default font."
                                                   : "Modern: the redesigned menu with sidebar and color themes.");
            ImGui::TextDisabled("Both layouts change the same settings. Switching is instant.");
            ImGui::EndTooltip();
        }
    }
    ImGui::PopID();
    dl->AddRect(origin, ImVec2(origin.x + total, origin.y + h), ImGui::GetColorU32(c.border), rounding, 0, 1.0f);
    return changed;
}

} // namespace xivrender::overlay_ui
