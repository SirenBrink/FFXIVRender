#include "xivrender/video_hdr.hpp"
#include "xivrender/output_limit.hpp"
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>
#include <windows.h>

#include "xivrender/app.hpp"
#include "xivrender/render_status.hpp"
#include "xivrender/local_dlss.hpp"
#include "xivrender/overlay.hpp"
#include "xivrender/overlay_layout_switch.hpp"
#include "xivrender/overlay_nr_status.hpp"
#include "xivrender/overlay_status.hpp"
#include "xivrender/overlay_display_peak.hpp"
#include "xivrender/native_nr.hpp"
#include "xivrender/hdr.hpp"
#include "xivrender/screenshots.hpp"
#include "xivrender/preview.hpp"
#include "xivrender/preview_effects.hpp"
#include "xivrender/frame_generation.hpp"
#include "xivrender/frame_pacing.hpp"
#include "xivrender/fg_diagnostics.hpp"
#include "xivrender/gpu_telemetry.hpp"
#include "xivrender/system_audit.hpp"
#include "xivrender/lightwarden_compat.hpp"
#include "xivrender/vram_guard.hpp"
#include "xivrender/rest_phase.hpp"
#include "xivrender/failure_diagnosis.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace xivrender {
namespace {

// Modern slate + azure palette scoped strictly to XIVRender's ReShade overlay.
struct Palette {
    static constexpr ImVec4 CardBg       {0.085f, 0.102f, 0.137f, 0.94f};
    static constexpr ImVec4 CardBorder   {0.180f, 0.220f, 0.295f, 0.90f};
    static constexpr ImVec4 AlertBg      {0.180f, 0.095f, 0.105f, 0.94f};
    static constexpr ImVec4 AlertBorder  {0.780f, 0.290f, 0.310f, 0.90f};
    static constexpr ImVec4 FrameBg      {0.125f, 0.152f, 0.205f, 1.00f};
    static constexpr ImVec4 FrameHover   {0.165f, 0.205f, 0.275f, 1.00f};
    static constexpr ImVec4 FrameActive  {0.200f, 0.255f, 0.345f, 1.00f};
    static constexpr ImVec4 Accent       {0.220f, 0.560f, 0.960f, 1.00f};
    static constexpr ImVec4 AccentHover  {0.300f, 0.630f, 1.000f, 1.00f};
    static constexpr ImVec4 AccentActive {0.170f, 0.480f, 0.880f, 1.00f};
    static constexpr ImVec4 TabIdle      {0.115f, 0.140f, 0.188f, 1.00f};
    static constexpr ImVec4 TabHover     {0.185f, 0.360f, 0.620f, 1.00f};
    static constexpr ImVec4 TabActive    {0.200f, 0.490f, 0.860f, 1.00f};
    static constexpr ImVec4 TextPrimary  {0.935f, 0.950f, 0.975f, 1.00f};
    static constexpr ImVec4 TextMuted    {0.610f, 0.665f, 0.755f, 1.00f};
    static constexpr ImVec4 StatusOk     {0.220f, 0.830f, 0.580f, 1.00f};
    static constexpr ImVec4 StatusWarn   {0.980f, 0.755f, 0.240f, 1.00f};
    static constexpr ImVec4 StatusErr    {0.975f, 0.410f, 0.410f, 1.00f};
    static constexpr ImVec4 StatusIdle   {0.540f, 0.590f, 0.675f, 1.00f};
};

struct StyleScope {
    int vars = 0;
    int colors = 0;
    bool font_pushed = false;
    float base_font = 13.0f;
    float scale = 1.0f;

    explicit StyleScope(float s) : scale(s) {
        const auto &st = ImGui::GetStyle();
        base_font = st.FontSizeBase > 0.0f ? st.FontSizeBase : 13.0f;
        ImGui::PushFont(nullptr, base_font * scale);
        font_pushed = true;

        auto push_var = [&](ImGuiStyleVar idx, float v) {
            ImGui::PushStyleVar(idx, v);
            ++vars;
        };
        auto push_var2 = [&](ImGuiStyleVar idx, ImVec2 v) {
            ImGui::PushStyleVar(idx, v);
            ++vars;
        };
        auto push_col = [&](ImGuiCol idx, ImVec4 c) {
            ImGui::PushStyleColor(idx, c);
            ++colors;
        };

        push_var(ImGuiStyleVar_FrameRounding, 5.0f * scale);
        push_var(ImGuiStyleVar_GrabRounding, 4.0f * scale);
        push_var(ImGuiStyleVar_TabRounding, 5.0f * scale);
        push_var(ImGuiStyleVar_PopupRounding, 6.0f * scale);
        push_var(ImGuiStyleVar_ChildRounding, 7.0f * scale);
        push_var(ImGuiStyleVar_FrameBorderSize, 1.0f);
        push_var(ImGuiStyleVar_GrabMinSize, 10.0f * scale);
        push_var2(ImGuiStyleVar_FramePadding, ImVec2(8.0f * scale, 5.0f * scale));
        push_var2(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * scale, 6.0f * scale));
        push_var2(ImGuiStyleVar_ItemInnerSpacing, ImVec2(6.0f * scale, 4.0f * scale));
        push_var(ImGuiStyleVar_IndentSpacing, 16.0f * scale);

        push_col(ImGuiCol_Text, Palette::TextPrimary);
        push_col(ImGuiCol_TextDisabled, Palette::TextMuted);
        push_col(ImGuiCol_Border, Palette::CardBorder);
        push_col(ImGuiCol_FrameBg, Palette::FrameBg);
        push_col(ImGuiCol_FrameBgHovered, Palette::FrameHover);
        push_col(ImGuiCol_FrameBgActive, Palette::FrameActive);
        push_col(ImGuiCol_CheckMark, Palette::AccentHover);
        push_col(ImGuiCol_SliderGrab, Palette::Accent);
        push_col(ImGuiCol_SliderGrabActive, Palette::AccentHover);
        push_col(ImGuiCol_Button, Palette::FrameBg);
        push_col(ImGuiCol_ButtonHovered, Palette::FrameHover);
        push_col(ImGuiCol_ButtonActive, Palette::AccentActive);
        push_col(ImGuiCol_Header, Palette::FrameBg);
        push_col(ImGuiCol_HeaderHovered, Palette::FrameHover);
        push_col(ImGuiCol_HeaderActive, Palette::FrameActive);
        push_col(ImGuiCol_Tab, Palette::TabIdle);
        push_col(ImGuiCol_TabHovered, Palette::TabHover);
        push_col(ImGuiCol_TabSelected, Palette::TabActive);
        push_col(ImGuiCol_Separator, Palette::CardBorder);
        push_col(ImGuiCol_SeparatorHovered, Palette::Accent);
        push_col(ImGuiCol_SeparatorActive, Palette::AccentHover);
        push_col(ImGuiCol_PopupBg, ImVec4(0.095f, 0.115f, 0.155f, 0.97f));
    }

    ~StyleScope() {
        if (colors > 0)
            ImGui::PopStyleColor(colors);
        if (vars > 0)
            ImGui::PopStyleVar(vars);
        if (font_pushed)
            ImGui::PopFont();
    }
};

void tooltip(const char *text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

float measure_status_pill_width(const char *label, const std::string &state, float scale) {
    const float pad_x = 9.0f * scale;
    const float dot_r = 3.5f * scale;
    const float dot_gap = 6.0f * scale;
    const std::string text = std::string(label) + ": " + state;
    const ImVec2 text_size = ImGui::CalcTextSize(text.c_str());
    return pad_x * 2.0f + dot_r * 2.0f + dot_gap + text_size.x;
}

void draw_status_pill(const char *label, const std::string &state, ImVec4 color, float scale,
                      float max_w = 0.0f) {
    auto *draw = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float pad_x = 9.0f * scale;
    const float pad_y = 4.0f * scale;
    const float dot_r = 3.5f * scale;
    const float dot_gap = 6.0f * scale;

    std::string text = std::string(label) + ": " + state;
    const ImVec2 text_size = ImGui::CalcTextSize(text.c_str());
    const float natural_w = pad_x * 2.0f + dot_r * 2.0f + dot_gap + text_size.x;
    const ImVec2 pill_size(max_w > 0.0f ? std::min(natural_w, max_w) : natural_w,
                           pad_y * 2.0f + text_size.y);

    const ImU32 bg = ImGui::ColorConvertFloat4ToU32(ImVec4(color.x, color.y, color.z, 0.14f));
    const ImU32 border = ImGui::ColorConvertFloat4ToU32(ImVec4(color.x, color.y, color.z, 0.45f));
    const ImU32 dot = ImGui::ColorConvertFloat4ToU32(color);
    const ImU32 txt = ImGui::ColorConvertFloat4ToU32(Palette::TextPrimary);

    const ImVec2 br(pos.x + pill_size.x, pos.y + pill_size.y);
    draw->AddRectFilled(pos, br, bg, pill_size.y * 0.5f);
    draw->AddRect(pos, br, border, pill_size.y * 0.5f, 0, 1.0f);
    draw->AddCircleFilled(ImVec2(pos.x + pad_x + dot_r, pos.y + pill_size.y * 0.5f), dot_r, dot);
    draw->PushClipRect(ImVec2(pos.x + pad_x, pos.y), ImVec2(br.x - pad_x * 0.5f, br.y), true);
    draw->AddText(ImVec2(pos.x + pad_x + dot_r * 2.0f + dot_gap, pos.y + pad_y), txt, text.c_str());
    draw->PopClipRect();

    ImGui::Dummy(pill_size);
}

void draw_status_pill_wrapped(const char *label, const std::string &state, ImVec4 color, float scale,
                              float inner_w, float &row_x) {
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float pill_w = std::min(inner_w, measure_status_pill_width(label, state, scale));
    if (row_x > 0.0f && row_x + spacing + pill_w <= inner_w) {
        ImGui::SameLine();
        row_x += spacing + pill_w;
    } else {
        row_x = pill_w;
    }
    draw_status_pill(label, state, color, scale, inner_w);
}

// Renders a rounded surface card using an auto-sizing border child so every
// section gets a solid card fill and crisp border with zero nested scrollbars.
template <class Fn>
void draw_card(const char *id, const char *title, float base_font, float scale, Fn &&body, bool alert = false) {
    const float pad = 10.0f * scale;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, alert ? Palette::AlertBg : Palette::CardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, alert ? Palette::AlertBorder : Palette::CardBorder);

    const ImGuiChildFlags cflags = ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY;
    const ImGuiWindowFlags wflags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    if (ImGui::BeginChild(id, ImVec2(0.0f, 0.0f), cflags, wflags)) {
        const float inner_w = std::max(80.0f * scale, ImGui::GetContentRegionAvail().x);
        ImGui::PushItemWidth(std::min(inner_w * 0.56f, 290.0f * scale));
        if (title && *title) {
            ImGui::PushFont(nullptr, base_font * scale * 1.07f);
            ImGui::PushStyleColor(ImGuiCol_Text, alert ? Palette::StatusErr : Palette::AccentHover);
            ImGui::TextUnformatted(title);
            ImGui::PopStyleColor();
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(0.0f, 2.0f * scale));
        }
        body(inner_w);
        ImGui::PopItemWidth();
    }
    ImGui::EndChild();

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(1);
    ImGui::Dummy(ImVec2(0.0f, 4.0f * scale));
}

void draw_issue_callout(const char *feature, FailureCategory category, const std::string &detail,
                        const std::string &remediation, unsigned attempts, unsigned max_attempts,
                        bool exhausted, const char *retry_label = nullptr,
                        const std::function<void()> &on_retry = {}) {
    const ImVec4 color = exhausted ? Palette::StatusErr : Palette::StatusWarn;
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("[%s - %s] %s", feature, failure_category_name(category), detail.c_str());
    ImGui::PopStyleColor();
    if (attempts > 0 && max_attempts > 0) {
        if (exhausted)
            ImGui::TextDisabled("Automatic recovery stopped after %u/%u attempts.", attempts, max_attempts);
        else
            ImGui::TextDisabled("Automatic recovery in progress (attempt %u/%u).", attempts, max_attempts);
    }
    if (!remediation.empty())
        ImGui::TextDisabled("Fix: %s", remediation.c_str());
    if (retry_label && on_retry) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(color.x * 0.35f, color.y * 0.35f, color.z * 0.35f, 0.9f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(color.x * 0.50f, color.y * 0.50f, color.z * 0.50f, 1.0f));
        if (ImGui::SmallButton(retry_label))
            on_retry();
        ImGui::PopStyleColor(2);
    }
}

bool nr_slider(const char *label, float &value, float low, float high, const char *format = "%.2f") {
    return ImGui::SliderFloat(label, &value, low, high, format, ImGuiSliderFlags_AlwaysClamp);
}

bool nr_profile(NrPassProfile &p) {
    bool changed = false;
    const char *styles[]{"Standard", "Natural", "Cinematic"};
    int style = int(p.style);
    if (ImGui::Combo("Appearance profile", &style, styles, IM_ARRAYSIZE(styles))) {
        p.style = unsigned(style);
        changed = true;
    }
    changed |= nr_slider("Intensity", p.intensity, 0, 2);
    changed |= nr_slider("Local structure", p.structure, 0, 2);
    changed |= nr_slider("Local tone", p.tone, 0, 2);
    changed |= nr_slider("Skin structure", p.skin, -1, 2);
    tooltip("-1 uses the model's default skin structure.");
    changed |= ImGui::Checkbox("Automatic skin mask", &p.auto_mask);
    const char *presets[]{
        "Default (Auto)",
        "Preset A (310.8 / Full detail)",
        "Preset B (310.9 / Lightweight)",
        "Preset C",
    };
    int preset = int(p.preset);
    if (ImGui::Combo("Model preset", &preset, presets, IM_ARRAYSIZE(presets))) {
        p.preset = unsigned(preset);
        changed = true;
    }
    tooltip("Selects the internal model inside the 310.9.16 runtime for this pass. "
            "Preset A uses the heavier 310.8 model (stronger contrast/AO/detail); "
            "Preset B uses the lighter, faster 310.9 model. Presets can be mixed per pass.");
    return changed;
}

bool nr_shortcut(Settings &s) {
    if (!ImGui::TreeNode("NR toggle shortcut"))
        return false;
    struct Key { unsigned code; std::string name; };
    static const std::vector<Key> keys = [] {
        std::vector<Key> list{{0, "Unbound"}};
        for (unsigned i = 0; i < 24; ++i)
            list.push_back({VK_F1 + i, "F" + std::to_string(i + 1)});
        for (unsigned c = 'A'; c <= 'Z'; ++c) list.push_back({c, std::string(1, char(c))});
        for (unsigned c = '0'; c <= '9'; ++c) list.push_back({c, std::string(1, char(c))});
        for (unsigned i = 0; i < 10; ++i) list.push_back({VK_NUMPAD0 + i, "Numpad " + std::to_string(i)});
        list.insert(list.end(), {{VK_INSERT, "Insert"}, {VK_DELETE, "Delete"}, {VK_HOME, "Home"},
                                 {VK_END, "End"}, {VK_PRIOR, "Page Up"}, {VK_NEXT, "Page Down"},
                                 {VK_PAUSE, "Pause"}, {VK_SCROLL, "Scroll Lock"}});
        return list;
    }();
    bool changed = false;
    const auto it = std::find_if(keys.begin(), keys.end(), [&](const Key &k) { return k.code == s.nr_toggle_key; });
    if (ImGui::BeginCombo("Toggle key", it == keys.end() ? "Custom" : it->name.c_str())) {
        for (const auto &key : keys)
            if (ImGui::Selectable(key.name.c_str(), key.code == s.nr_toggle_key)) {
                s.nr_toggle_key = key.code;
                if (key.code == 0)
                    s.nr_toggle_modifiers = 0;
                changed = true;
            }
        ImGui::EndCombo();
    }
    ImGui::BeginDisabled(!s.nr_toggle_key);
    changed |= ImGui::CheckboxFlags("Ctrl", &s.nr_toggle_modifiers, 1u);
    ImGui::SameLine();
    changed |= ImGui::CheckboxFlags("Shift", &s.nr_toggle_modifiers, 2u);
    ImGui::SameLine();
    changed |= ImGui::CheckboxFlags("Alt", &s.nr_toggle_modifiers, 4u);
    ImGui::EndDisabled();
    ImGui::TreePop();
    return changed;
}

bool nr_controls(NeuralRenderingSettings &s) {
    bool changed = false;
    float passes = float(s.passes);
    if (nr_slider("NR passes", passes, 1, 8, "%.0f")) {
        s.passes = unsigned(passes + .5f);
        changed = true;
    }
    tooltip("Each pass has independent temporal history and uses additional GPU work and model memory. Start "
            "with two passes at a reduced model resolution.");
    ImGui::BeginDisabled(s.passes < 2);
    changed |= nr_slider("Multipass feedback", s.feedback, 0, 1, "%.3f");
    tooltip("How much of the previous pass reaches the next. 1 uses the full result; 0 runs each pass from "
            "the clean image. No frames are skipped.");
    ImGui::EndDisabled();
    for (unsigned i = 0; i < s.passes; ++i) {
        ImGui::PushID(int(i));
        const auto name = "Pass " + std::to_string(i + 1);
        if (ImGui::TreeNodeEx(name.c_str(), i == 0 ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
            if (!i)
                changed |= nr_profile(s.profile);
            else {
                auto &pass = s.later_passes[i - 1];
                if (ImGui::Checkbox("Inherit pass 1", &pass.inherit)) {
                    if (!pass.inherit) {
                        pass.profile = s.profile;
                        pass.profile.tone = 0;
                    }
                    changed = true;
                }
                ImGui::BeginDisabled(pass.inherit);
                if (pass.inherit) {
                    auto inherited = nr_pass_profile(s, i);
                    nr_profile(inherited);
                } else
                    changed |= nr_profile(pass.profile);
                ImGui::EndDisabled();
            }
            if (ImGui::SmallButton("Reset pass")) {
                if (!i)
                    s.profile = {};
                else
                    s.later_passes[i - 1] = {};
                changed = true;
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (ImGui::TreeNode("Effect strength and colour")) {
        changed |= ImGui::Checkbox("Show NR effect", &s.apply_model);
        tooltip("Hide the correction for comparison. The model continues running; disable NR to stop its GPU "
                "cost.");
        changed |= nr_slider("Detail strength", s.detail_strength, 0, 2);
        changed |= nr_slider("Colour strength", s.colour_strength, 0, 4);
        tooltip("Scales the colour component of the NR correction. 0 retains the source chroma; 1 applies "
                "the full correction.");
        changed |= ImGui::Checkbox("Separate skin and environment", &s.separate_skin);
        tooltip("Approximate colour-based skin selection. Warm materials can also be selected.");
        ImGui::BeginDisabled(!s.separate_skin);
        changed |= ImGui::Checkbox("Allow skin colour changes", &s.skin_colour);
        changed |= nr_slider("Skin detail", s.skin_detail, 0, 1);
        changed |= nr_slider("Skin colour", s.skin_colour_strength, 0, 1);
        changed |= nr_slider("Environment detail", s.environment_detail, 0, 1);
        changed |= nr_slider("Environment colour", s.environment_colour, 0, 1);
        ImGui::EndDisabled();
        if (ImGui::SmallButton("Reset effect strength")) {
            s.apply_model = true;
            s.detail_strength = s.colour_strength = 1;
            s.separate_skin = false;
            s.skin_colour = true;
            s.skin_detail = s.skin_colour_strength = s.environment_detail = s.environment_colour = 1;
            changed = true;
        }
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Fine-tune")) {
        auto &ft = s.fine_tune;
        changed |= ImGui::Checkbox("Enable fine-tune", &ft.enabled);
        tooltip("Per-band, tonal-range, color/hue, and halo fine-tuning applied to the NR edit in OkLab space "
                "(zero extra passes; live while dragging).");
        ImGui::BeginDisabled(!ft.enabled);
        changed |= nr_slider("Edit strength", ft.edit_strength, 0.f, 2.f);
        changed |= nr_slider("Brightening", ft.brightening, 0.f, 2.f);
        changed |= nr_slider("Darkening", ft.darkening, 0.f, 2.f);
        changed |= nr_slider("Max brightening (0=off)", ft.max_brightening, 0.f, 1.f);
        changed |= nr_slider("Max darkening (0=off)", ft.max_darkening, 0.f, 1.f);
        ImGui::Separator();
        changed |= nr_slider("Shadows", ft.shadows, 0.f, 2.f);
        changed |= nr_slider("Midtones", ft.midtones, 0.f, 2.f);
        changed |= nr_slider("Highlights", ft.highlights, 0.f, 2.f);
        changed |= nr_slider("Color change", ft.color_change, 0.f, 2.f);
        changed |= nr_slider("Hue shift", ft.hue_shift, 0.f, 2.f);
        changed |= nr_slider("Max color change (0=off)", ft.max_color_change, 0.f, 1.f);
        ImGui::Separator();
        changed |= nr_slider("Halo removal", ft.halo_removal, 0.f, 1.f);
        changed |= nr_slider("Dark halos", ft.dark_halos, 0.f, 1.f);
        changed |= nr_slider("Texture", ft.texture, 0.f, 2.f);
        changed |= nr_slider("Clarity", ft.clarity, 0.f, 2.f);
        changed |= nr_slider("Large-scale tone", ft.large_scale_tone, 0.f, 2.f);
        if (ImGui::SmallButton("Reset fine-tune")) {
            const bool keep = ft.enabled;
            ft = {};
            ft.enabled = keep;
            changed = true;
        }
        ImGui::EndDisabled();
        ImGui::TreePop();
    }
    changed |= ImGui::Checkbox("Foveated NR / peripheral compression", &s.foveated);
    tooltip("Preserves central pixel density while reducing the NR grid at the edges. Color, depth, motion "
            "and residual composition use the same transform. The original DLSS image remains intact.");
    if (s.foveated) {
        if (nr_slider("Central region", s.central_fraction, .1f, .95f)) {
            s.work_fraction = std::max({s.work_fraction, 0.25f, s.central_fraction + .01f});
            changed = true;
        }
        const float min_work = std::max(0.25f, s.central_fraction + .01f);
        changed |= nr_slider("Peripheral work fraction", s.work_fraction, min_work, 1.f);
        ImGui::TextDisabled("NR grid: %.1f%% of uniform pixels", s.work_fraction * s.work_fraction * 100);
    }
    int reuse_interval = int(s.bottleneck_interval);
    if (ImGui::SliderInt("NR bottleneck interval", &reuse_interval, 1, 4)) {
        s.bottleneck_interval = unsigned(reuse_interval);
        changed = true;
    }
    tooltip("1 computes every frame. 2 to 4 set the maximum refresh interval. On the verified 310.9.16 runtime, "
            "each pass recomputes while coarse features are changing.");
    changed |= ImGui::Checkbox("Reuse first NR pass only", &s.first_pass_reuse_only);
    ImGui::TextDisabled(
        "Tuning applies while dragging. Changing pass count or resolution reloads NR after settling.");
    return changed;
}

bool ui_scale_selector(Settings &settings, reshade::api::effect_runtime *runtime, float scale) {
    const bool changed = overlay_ui::ui_scale_combo(settings, runtime, "UI Scale##xiv_scale", 115.0f * scale);
    tooltip("Scales XIVRender's text and controls for 1080p, 1440p, or 4K displays. Auto adapts to output height.");
    return changed;
}

} // namespace

// Classic layout: the original menu (from 697bc54). Changes: layout switch and measured header, shared page
// with Modern, steady NR status line with Edit Cache, Peak brightness Reset = display peak, and the status
// logic shared with Modern (overlay_status.hpp).
void draw_overlay_classic(reshade::api::effect_runtime *runtime) {
    if (preview::effects::private_call())
        return;

    auto settings = settings_snapshot();
    const auto status = status_snapshot();
    const auto fg_state = fg::status();
    const auto nr_status = native_nr::snapshot();
    const auto hdr_health = hdr::failure_info();
    const auto preview_health = preview::diagnostics();

    static std::string save_message;
    static bool has_unsaved_changes = false;
    if (overlay_ui::layout_switch_pending()) {
        overlay_ui::layout_switch_pending() = false;
        has_unsaved_changes = true;
        save_message = "Changes applied live. Click Save settings to keep them across restarts.";
    }

    const float scale = overlay_ui::resolve_ui_scale(settings, runtime);
    StyleScope style(scale);
    const float base_font = style.base_font;

    bool changed = false;

    const auto issues = overlay_ui::find_issues(settings, status, fg_state, nr_status, hdr_health, preview_health);

    // --- Header Card: Title, UI Scale Selector, and Live Status Pills ---
    draw_card("##xiv_header", nullptr, base_font, scale, [&](float inner_w) {
        ImGui::PushFont(nullptr, base_font * scale * 1.25f);
        ImGui::TextUnformatted("XIVRender");
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::TextDisabled("v%s", overlay_ui::menu_version);

        // Right-aligned layout switch + UI Scale, measured from the real font so nothing is cut off.
        // If they don't fit beside the title they move to their own line; if the window is too
        // narrow for both side by side, UI Scale goes under the switch.
        const float title_end = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
        const float left = ImGui::GetCursorStartPos().x;
        const float scale_ctrl_w = 115.0f * scale + ImGui::GetStyle().ItemInnerSpacing.x +
                                   ImGui::CalcTextSize("UI Scale").x;
        const float switch_w = overlay_ui::layout_switch_width(scale);
        const float switch_gap = 14.0f * scale;
        const float right_w = switch_w + switch_gap + scale_ctrl_w;
        const float start_x = left + inner_w - right_w;
        if (start_x >= title_end + 12.0f * scale)
            ImGui::SameLine(start_x);
        const overlay_ui::LayoutSwitchColors layout_colors{Palette::FrameBg, Palette::CardBorder, Palette::Accent,
                                                           ImVec4(1.0f, 1.0f, 1.0f, 1.0f), Palette::TextMuted,
                                                           Palette::FrameHover};
        changed |= overlay_ui::layout_switch(settings.ui_layout, scale, layout_colors);
        if (inner_w >= right_w)
            ImGui::SameLine(0.0f, switch_gap);
        changed |= ui_scale_selector(settings, runtime, scale);

        ImGui::Dummy(ImVec2(0.0f, 3.0f * scale));

        // Live health pills across the 4 main subsystems
        const auto health_color = [](overlay_ui::Health h) {
            return h == overlay_ui::Health::Ok     ? Palette::StatusOk
                   : h == overlay_ui::Health::Warn  ? Palette::StatusWarn
                   : h == overlay_ui::Health::Error ? Palette::StatusErr
                                                    : Palette::StatusIdle;
        };
        float pill_row_x = 0.0f;
        const auto pill = [&](const char *label, const overlay_ui::StatusItem &item) {
            draw_status_pill_wrapped(label, item.rate.empty() ? item.value : item.value + " (" + item.rate + ")",
                                     health_color(item.health), scale, inner_w, pill_row_x);
        };
        pill("DLSS", overlay_ui::dlss_item(settings, status));
        pill("FG", overlay_ui::fg_item(settings, issues, fg_state));
        pill("NR", overlay_ui::nr_item(settings, issues, nr_status));
        pill("HDR", overlay_ui::hdr_item(settings, issues));
        const auto fps = overlay_ui::live_fps(settings, status, fg_state);
        if (fps.real > 0.0 || fps.fg_active) {
            char buf[64]{};
            std::string line;
            if (fps.real > 0.0) {
                std::snprintf(buf, sizeof(buf), "Real %.0f", fps.real);
                line = buf;
            }
            if (fps.fg_active) {
                std::snprintf(buf, sizeof(buf), "%sFG %.0f (%s)", line.empty() ? "" : " | ", fg_state.displayed_fps,
                              overlay_ui::fg_factor_text(fg_state).c_str());
                line += buf;
            }
            draw_status_pill_wrapped("FPS", line, Palette::StatusOk, scale, inner_w, pill_row_x);
        }
        const auto gpu = gpu_telemetry::sample();
        const auto vguard = vram_guard::stats();
        if (gpu.available) {
            const ImVec4 gpu_col = health_color(overlay_ui::gpu_health(gpu));
            std::string gpu_pill;
            char buf[80]{};
            if (gpu.has_temperature) {
                std::snprintf(buf, sizeof(buf), "%.0f C", double(gpu.temperature_c));
                gpu_pill += buf;
            }
            if (gpu.has_power) {
                if (!gpu_pill.empty()) gpu_pill += " | ";
                std::snprintf(buf, sizeof(buf), "%.0f W", double(gpu.power_watts));
                gpu_pill += buf;
            }
            if (gpu.has_vram) {
                if (!gpu_pill.empty()) gpu_pill += " | ";
                std::snprintf(buf, sizeof(buf), "VRAM %.1f/%.1fG",
                              gpu.vram_used_mb / 1024.0, gpu.vram_budget_mb / 1024.0);
                gpu_pill += buf;
            }
            if (gpu.has_ram) {
                if (!gpu_pill.empty()) gpu_pill += " | ";
                std::snprintf(buf, sizeof(buf), "RAM %.1f/%.0fG",
                              gpu.ram_used_mb / 1024.0, gpu.ram_total_mb / 1024.0);
                gpu_pill += buf;
            }
            if (!gpu_pill.empty()) {
                draw_status_pill_wrapped("SYS", gpu_pill, gpu_col, scale, inner_w, pill_row_x);
                if (ImGui::IsItemHovered()) {
                    std::string tip = gpu.adapter_name.empty() ? "Active GPU" : gpu.adapter_name;
                    if (!gpu.provider.empty()) tip += " (" + gpu.provider + ")";
                    if (gpu.has_vram) {
                        std::snprintf(buf, sizeof(buf), "\nVRAM: %.0f / %.0f MB (%.0f%% of DXGI budget)",
                                      gpu.vram_used_mb, gpu.vram_budget_mb, double(gpu.vram_pressure) * 100.0);
                        tip += buf;
                    }
                    if (gpu.has_ram) {
                        std::snprintf(buf, sizeof(buf), "\nSystem RAM: %.1f / %.1f GB",
                                      gpu.ram_used_mb / 1024.0, gpu.ram_total_mb / 1024.0);
                        tip += buf;
                    }
                    if (vguard.capped_textures > 0) {
                        std::snprintf(buf, sizeof(buf), "\nEmergency VRAM mip cap saved %.1f MB (%llu textures)",
                                      double(vguard.saved_bytes) / (1024.0 * 1024.0),
                                      static_cast<unsigned long long>(vguard.capped_textures));
                        tip += buf;
                    }
                    if (gpu.has_hotspot) {
                        std::snprintf(buf, sizeof(buf), "\nHotspot: %.0f C", double(gpu.hotspot_c));
                        tip += buf;
                    } else {
                        tip += "\nGPU Hotspot is not exposed by this driver.";
                    }
                    tooltip(tip.c_str());
                }
            }
        }
    });

    if (lightwarden::present()) {
        draw_card("##xiv_lightwarden", "Lightwarden Companion Mode (Automatic)", base_font, scale, [&](float) {
            ImGui::TextWrapped("Lightwarden.addon64 detected. XIVRender is automatically coordinating settings:");
            ImGui::PushTextWrapPos(0.0f);
            ImGui::BulletText("REST: %s",
                              lightwarden::rest_blocking_lightwarden()
                                  ? "LOADED — pausing Lightwarden pre-UI/Tonemap (restart required after disabling)"
                                  : "Inactive (Lightwarden handles pre-UI effects)");
            ImGui::BulletText("ReShade Depth: Automatically deferred to Lightwarden / Generic Depth");
            ImGui::BulletText("FG HUDless: %s",
                              fg_state.lightwarden_hdr_own_hudless_bypassed
                                  ? "Bypassed (Lightwarden HdrOwn converts post-UI)"
                                  : "Captured from Lightwarden's pre-UI pass");
            ImGui::BulletText("DLSS: %s",
                              lightwarden::dlss_active_in_lightwarden()
                                  ? "Automatically yielded to Lightwarden DLSS controls"
                                  : "Managed by XIVRender (Lightwarden follows render size)");
            ImGui::BulletText("HDR: %s",
                              lightwarden::hdr_deferred()
                                  ? "Automatically deferred to Lightwarden HDR output"
                                  : (hdr::active() ? "Active via XIVRender" : "Off (Lightwarden handles tone mapping / HDR)"));
            ImGui::PopTextWrapPos();
        });
    }

    // --- Prominent Alert Card when any feature needs attention ---
    const auto top_gpu_snap = gpu_telemetry::sample();
    static bool force_audit = false;
    system_audit::AuditContext audit_ctx{};
    audit_ctx.vendor_id = top_gpu_snap.vendor_id;
    audit_ctx.fg_enabled = settings.fg.enabled && settings.fg.backend != FrameGeneration::Off;
    audit_ctx.fg_backend = settings.fg.backend;
    audit_ctx.has_xiv_fps_cap = settings.fg.max_output_fps > 0.0f;
    audit_ctx.vsync_overridden = fg_state.vsync_overridden;
    audit_ctx.vsync_conflict = fg_state.vsync_pacing_conflict;
    audit_ctx.exclusive_fullscreen = fg_state.exclusive_fullscreen;
    audit_ctx.nr_enabled = settings.nr.enabled;
    audit_ctx.hdr_enabled = settings.hdr.enabled;
    audit_ctx.dlss_enabled = settings.dlss.enabled;
    audit_ctx.live_upscaler_mode = ffxiv::live_upscaler_mode();
    audit_ctx.live_drs_enabled = ffxiv::live_drs_enabled();
    audit_ctx.force_refresh = force_audit;
    const auto audit_report = system_audit::audit(audit_ctx);
    force_audit = false;

    if (issues.any() || audit_report.warnings > 0) {
        draw_card("##xiv_alert", "Attention needed", base_font, scale, [&](float) {
            if (status.conflict) {
                const auto d = diagnose_failure(status.message);
                draw_issue_callout("Startup", d.category, status.message, d.remediation, 0, 0, true);
            }
            if (issues.permissions) {
                draw_issue_callout(
                    "File Permissions", FailureCategory::ConfigurationConflict,
                    status.folder_permission_error.empty()
                        ? "XIVRender cannot write to the game folder (common with Steam installs in Program Files)."
                        : status.folder_permission_error,
                    "Grant your Windows user Modify/Write permissions on the FFXIV game folder (or move the game outside Program Files), then click Check runtime files.",
                    0, 0, true);
            }
            if (issues.phase_missing) {
                draw_issue_callout("HUD isolation", FailureCategory::MissingOrCorruptFile,
                                   "00_XIVRenderPhase.addon64 is not loaded.",
                                   "Install 00_XIVRenderPhase.addon64 beside XIVRender.addon64 and restart the game.",
                                   0, 0, true);
            } else if (issues.phase_inverted) {
                draw_issue_callout("HUD isolation", FailureCategory::ConfigurationConflict,
                                   "ReshadeEffectShaderToggler loaded before 00_XIVRenderPhase.addon64.",
                                   "Ensure 00_XIVRenderPhase.addon64 loads before ReshadeEffectShaderToggler in ReShade.",
                                   0, 0, true);
            }
            if (issues.fg) {
                draw_issue_callout("Frame Generation", fg_state.failure_category,
                                   overlay_ui::fg_error_text(fg_state),
                                   fg_state.failure_remediation, fg_state.retry_attempts, fg_state.max_retries,
                                   fg_state.retries_exhausted, "Retry FG##top", &fg::retry);
            }
            if (issues.fg_vsync) {
                draw_issue_callout(
                    "Frame Pacing", FailureCategory::ConfigurationConflict,
                    "FFXIV is presenting with VSync enabled while Frame Generation is active, which can make camera panning choppy.",
                    "Enable 'Override in-game VSync during FG' in the Frame Gen tab (or switch to Borderless Windowed and set FFXIV Frame Rate Limit to None).",
                    0, 0, false);
            }
            if (issues.lw_rest) {
                static std::string rest_fix_note;
                draw_issue_callout(
                    "Lightwarden + REST Conflict", FailureCategory::ConfigurationConflict,
                    "ReshadeEffectShaderToggler.addon64 is still loaded in memory, causing Lightwarden to pause its pre-UI / Tonemap pipeline.",
                    "Quit FFXIV and remove/rename ReshadeEffectShaderToggler.addon64 (or click below to add it to ReShade.ini DisabledAddons for next launch).",
                    0, 0, true);
                if (ImGui::SmallButton("Add REST to ReShade.ini DisabledAddons")) {
                    char existing[4096]{};
                    size_t esize = sizeof(existing) - 1;
                    reshade::get_config_value(runtime, "ADDON", "DisabledAddons", existing, &esize);
                    std::string cur(existing);
                    const std::string entry = "@" + lightwarden::rest_addon_filename();
                    std::string cur_lower = cur, entry_lower = entry;
                    for (char &c : cur_lower) c = char(std::tolower(static_cast<unsigned char>(c)));
                    for (char &c : entry_lower) c = char(std::tolower(static_cast<unsigned char>(c)));
                    if (cur_lower.find(entry_lower) != std::string::npos) {
                        rest_fix_note = "REST is already listed in DisabledAddons (restart FFXIV to apply)";
                    } else {
                        if (!cur.empty() && cur.back() != ',') cur += ',';
                        cur += entry;
                        reshade::set_config_value(runtime, "ADDON", "DisabledAddons", cur.c_str());
                        rest_fix_note = "Added " + entry + " to ReShade DisabledAddons — restart FFXIV to apply";
                    }
                }
                if (!rest_fix_note.empty())
                    ImGui::TextWrapped("%s", rest_fix_note.c_str());
            }
            if (issues.lw_tonemap_hdr) {
                draw_issue_callout(
                    "Lightwarden Tonemap vs HDR", FailureCategory::ConfigurationConflict,
                    "Lightwarden_Tonemap.fx replaces FFXIV's native tonemapper, which XIVRender's RenoDX HDR requires.",
                    "Disable XIVRender HDR and use Lightwarden's own HDR ('HDR output' + 'Lightwarden shows HDR itself', then restart) — or untick Lightwarden_Tonemap.fx.",
                    0, 0, true);
                if (ImGui::SmallButton("Disable XIVRender HDR##lw_top")) {
                    settings.hdr.enabled = false;
                    changed = true;
                }
            }
            if (issues.lw_post_before_ui) {
                draw_issue_callout(
                    "Lightwarden HUD Isolation", FailureCategory::ConfigurationConflict,
                    "Lightwarden's 'Effects before the UI' is OFF while Frame Generation is active.",
                    "Enable 'Effects before the UI' in Lightwarden (ReShade tab) so Frame Generation separates effects from UI.",
                    0, 0, false);
            }
            if (issues.lw_follow_scene_size) {
                draw_issue_callout(
                    "Lightwarden Render Scale", FailureCategory::ConfigurationConflict,
                    "Lightwarden's 'Follow the game's render size' is OFF while DLSS render scale is below 100%.",
                    "Enable 'Follow the game's render size' in Lightwarden (Tools -> Upscaling) to prevent misaligned AO/GI/fog/reflections.",
                    0, 0, false);
            }
            if (issues.lw_jitter) {
                draw_issue_callout(
                    "Lightwarden Jitter Conflict", FailureCategory::ConfigurationConflict,
                    "Lightwarden's 'Jitter matched to what DLSS is told' appears active alongside XIVRender jitter alignment.",
                    "Enable 'Keep native jitter' below or disable Jitter Matching in Lightwarden (Tools -> Upscaling).",
                    0, 0, false);
                if (ImGui::SmallButton("Enable Keep native jitter##lw_top")) {
                    settings.dlss.native_jitter = true;
                    changed = true;
                }
            }
            if (issues.lw_nr_hdr_output) {
                draw_issue_callout(
                    "Lightwarden HDR + NR", FailureCategory::ConfigurationConflict,
                    "Lightwarden HDR Output encodes a custom HDR signal before DLSS, which can shift NR brightness and tones.",
                    "Disable NR for this session or turn off Lightwarden HDR Output while using Neural Rendering.",
                    0, 0, false);
                if (ImGui::SmallButton("Disable NR##lw_top")) {
                    settings.nr.enabled = false;
                    changed = true;
                }
            }
            if (issues.nr) {
                draw_issue_callout("Neural Rendering", nr_status.failure_category, nr_status.message,
                                   nr_status.failure_remediation, nr_status.retry_attempts, nr_status.max_retries,
                                   nr_status.retries_exhausted, "Retry NR##top", &native_nr::retry);
            }
            if (issues.hdr) {
                draw_issue_callout("HDR", hdr_health.category, hdr_health.detail, hdr_health.remediation,
                                   0, 0, true, "Retry HDR##top", &hdr::retry);
            }
            if (issues.preview) {
                draw_issue_callout("Character Preview", preview_health.category, preview_health.detail,
                                   preview_health.remediation, preview_health.retry_attempts,
                                   preview_health.max_retries, preview_health.retries_exhausted,
                                   preview_health.blocked ? nullptr : "Retry Preview##top",
                                   preview_health.blocked ? std::function<void()>{}
                                                          : std::function<void()>(&preview::retry));
            }
            if (audit_report.warnings > 0) {
                std::string summary = std::to_string(audit_report.warnings) +
                                      " system/game/driver setting warning(s) detected (" + audit_report.vendor_name + ").";
                for (const auto &chk : audit_report.checks) {
                    if (chk.severity == system_audit::Severity::Warn) {
                        summary += " First: " + chk.name + " (" + chk.value + ").";
                        break;
                    }
                }
                draw_issue_callout("System & Driver Audit", FailureCategory::ConfigurationConflict, summary,
                                   "Open the Diagnostics tab > System & GPU driver recommendations for full details.",
                                   0, 0, false);
            }
        }, true);
    }

    // --- Main Feature Tabs ---
    // Open the page Modern was on when switching from it (shared_tab).
    // Read once: the tab that is still open this frame overwrites shared_tab before the wanted one is reached.
    const int wanted_tab = overlay_ui::layout_switched_to(0) ? overlay_ui::shared_tab() : -1;
    auto tab_flags = [&](int i) {
        return wanted_tab == i ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
    };
    if (ImGui::BeginTabBar("##xivrender_tabs", ImGuiTabBarFlags_FittingPolicyScroll)) {
        // =====================================================================
        // TAB 1: DLSS & Previews
        // =====================================================================
        if (ImGui::BeginTabItem("DLSS & Previews", nullptr, tab_flags(0))) {
            overlay_ui::shared_tab() = 0;
            ImGui::Dummy(ImVec2(0.0f, 4.0f * scale));

            draw_card("##xiv_dlss_status", "DLSS status & resolution", base_font, scale, [&](float) {
                if (!status.evaluations)
                    ImGui::TextColored(Palette::StatusWarn,
                                       "Enable DLSS in FFXIV's graphics settings to use these controls.");
                ImGui::TextWrapped("%s", rendering_status::dlss(status, GetTickCount64()).c_str());
                if (!status.dlss_frame.empty())
                    ImGui::TextWrapped("%s", status.dlss_frame.c_str());
                if (!status.message.empty())
                    ImGui::TextWrapped("%s", status.message.c_str());

                ImGui::Dummy(ImVec2(0.0f, 2.0f * scale));
                if (status.evaluated_resolution) {
                    if (ImGui::BeginTable("##dlss_res", 2, ImGuiTableFlags_SizingStretchSame)) {
                        ImGui::TableNextColumn();
                        ImGui::Text("Input:  %u x %u", status.render_width, status.render_height);
                        ImGui::TableNextColumn();
                        ImGui::Text("Output: %u x %u", status.output_width, status.output_height);
                        if (status.render_width && status.render_height && status.display_width &&
                            status.display_height) {
                            if (settings.dlss.automatic_mip_bias) {
                                ImGui::TableNextColumn();
                                ImGui::TextDisabled("Texture bias: %.5f", status.mip_bias);
                            }
                            if (status.jitter_phases) {
                                ImGui::TableNextColumn();
                                ImGui::TextDisabled("Jitter phases: %u", status.jitter_phases);
                            }
                        }
                        ImGui::EndTable();
                    }
                    ImGui::TextDisabled("Measured from last successful DLSS frame");
                } else {
                    ImGui::TextDisabled("Input: Waiting for DLSS   |   Output: Waiting for DLSS");
                }
            });

            draw_card("##xiv_dlss_ctrl", "DLSS upscaling controls", base_font, scale, [&](float) {
                const bool lw_owns_dlss = lightwarden::dlss_active_in_lightwarden();
                if (lw_owns_dlss)
                    ImGui::TextColored(Palette::StatusWarn,
                                       "Yielded to Lightwarden's DLSS controls (turn them off in Lightwarden and restart to manage DLSS here).");
                ImGui::BeginDisabled(status.conflict || lw_owns_dlss);
                changed |= ImGui::Checkbox("Enable DLSS controls", &settings.dlss.enabled);
                tooltip("Apply XIVRender's quality, model and texture-detail choices. FFXIV still owns the game's "
                        "DLSS graphics option. Frame generation, latency reduction, NR and ReShade depth work "
                        "independently when these controls are off.");
                ImGui::BeginDisabled(!settings.dlss.enabled || !status.native_dlss_hooks);

                const char *quality_names[] = {"Native / DLAA", "Ultra Quality", "Quality", "Balanced",
                                               "Performance",   "Ultra Performance", "Game / native DRS"};
                int quality = std::clamp(static_cast<int>(settings.dlss.quality), 0, 6);
                ImGui::BeginDisabled(!status.native_quality);
                if (ImGui::Combo("Quality", &quality, quality_names, IM_ARRAYSIZE(quality_names))) {
                    settings.dlss.quality = static_cast<DlssQuality>(quality);
                    changed = true;
                }
                tooltip(status.native_quality
                            ? "Changes resolution live. Game / native DRS preserves FFXIV's size ranges and raster "
                              "jitter; model selection remains independent."
                            : "Live quality control is waiting for this game version to be recognized.");
                ImGui::EndDisabled();

                const char *preset_names[] = {"Automatic", "Preset A", "Preset B", "Preset C", "Preset D",
                                              "Preset E",  "Preset F", "Preset G", "Preset H", "Preset I",
                                              "Preset J",  "Preset K", "Preset L", "Preset M"};
                int preset = std::clamp(static_cast<int>(settings.dlss.model_preset), 0, 13);
                if (ImGui::Combo("Model preset", &preset, preset_names, IM_ARRAYSIZE(preset_names))) {
                    settings.dlss.model_preset = static_cast<DlssModelPreset>(preset);
                    changed = true;
                }
                tooltip("Recreates native DLSS with the requested model, without changing quality. "
                        "Availability depends on the installed NVIDIA DLSS runtime.");
                if (status.native_dlss_hooks && settings.dlss.enabled &&
                    status.last_created_model != int(settings.dlss.model_preset))
                    ImGui::TextDisabled("Model change pending a new native DLSS feature.");

                changed |= ImGui::Checkbox("Automatic texture detail", &settings.dlss.automatic_mip_bias);
                tooltip("Updates texture mip bias when the actual render resolution changes.");
                ImGui::BeginDisabled(settings.dlss.quality == DlssQuality::Game);
                changed |= ImGui::Checkbox("Reduce WorldToScreen / plugin wiggle (native jitter)",
                                           &settings.dlss.native_jitter);
                tooltip("Uses FFXIV's native raster jitter amplitude instead of boosting to full +/-0.5 px in fixed "
                        "DLSS quality modes. Stops Dalamud WorldToScreen overlays (such as Avarice, Splatoon, "
                        "BossMod, and PixelPerfect) and nameplates from shaking, at a slight cost to sub-pixel DLSS "
                        "AA sharpness.");
                ImGui::EndDisabled();
                ImGui::EndDisabled();
                ImGui::EndDisabled();
            });

            draw_card("##xiv_preview", "Character preview DLSS", base_font, scale, [&](float) {
                changed |= ImGui::Checkbox("Enable character preview DLSS", &settings.preview.dlss);
                tooltip("Upscale character previews and portraits with separate DLSS histories. Turn off to use the "
                        "game's native previews and retire preview DLSS resources. Main-scene DLSS is independent.");
                ImGui::BeginDisabled(!settings.preview.dlss);
                int preview_instances = int(settings.preview.nr_instance_limit);
                if (ImGui::SliderInt("Maximum preview DLSS instances", &preview_instances, 1, 4)) {
                    settings.preview.nr_instance_limit = unsigned(preview_instances);
                    changed = true;
                }
                tooltip("Limits preview DLSS instances only; the main scene is not included. One uses the least "
                        "memory. Extra views use native rendering when the limit or memory budget is reached.");
                changed |= ImGui::Checkbox("ReShade effects inside previews and portraits", &settings.preview.effects);
                tooltip("Uses the active preset with separate preview guides and history. Only character textures are "
                        "processed; surrounding HUD is untouched. Requires preview DLSS and uses additional memory.");
                ImGui::EndDisabled();
                ImGui::TextWrapped("%s", preview::status().c_str());
                if (settings.preview.dlss && settings.dlss.enabled &&
                    (settings.dlss.model_preset == DlssModelPreset::L ||
                     settings.dlss.model_preset == DlssModelPreset::M)) {
                    ImGui::TextWrapped("DLSS Preset L/M cannot share D3D11 NGX with concurrent preview instances; "
                                       "using built-in 2X TAAU + CAS upscaling for previews and portraits.");
                }
                if (preview_health.failed && !preview_health.blocked && ImGui::SmallButton("Retry preview DLSS"))
                    preview::retry();
            });

            ImGui::EndTabItem();
        }

        // =====================================================================
        // TAB 2: Frame Generation
        // =====================================================================
        if (ImGui::BeginTabItem("Frame Gen", nullptr, tab_flags(1))) {
            overlay_ui::shared_tab() = 1;
            ImGui::Dummy(ImVec2(0.0f, 4.0f * scale));

            draw_card("##xiv_fg_ctrl", "Frame generation & pacing", base_font, scale, [&](float) {
                if (ImGui::Checkbox("Enable frame generation", &settings.fg.enabled)) {
                    if (settings.fg.enabled && settings.fg.backend == FrameGeneration::Off)
                        settings.fg.backend = FrameGeneration::DlssG;
                    changed = true;
                }
                const char *fg_names[]{"Off", "NVIDIA DLSS-G", "Intel XeFG", "AMD FSR FG"};
                int fg_backend = std::clamp(int(settings.fg.backend), 0, 3);
                if (ImGui::Combo("Frame generation provider", &fg_backend, fg_names, IM_ARRAYSIZE(fg_names))) {
                    settings.fg.backend = static_cast<FrameGeneration>(fg_backend);
                    settings.fg.enabled = fg_backend != 0;
                    settings.fg.factor =
                        std::min(settings.fg.factor, fg_backend == 3 ? (settings.fg.fsr_mfg ? 6u : 2u) : 6u);
                    changed = true;
                }

                if (settings.fg.backend == FrameGeneration::FsrFG) {
                    if (ImGui::Checkbox("FSR multi-frame generation (DLSS Enabler)", &settings.fg.fsr_mfg)) {
                        if (!settings.fg.fsr_mfg)
                            settings.fg.factor = 2;
                        changed = true;
                    }
                    tooltip("Enables 2X through 6X when supported by DLSS Enabler. Off keeps classic FidelityFX 2X. "
                            "MFG supports SDR and 10-bit HDR/PQ.");
                    if (settings.fg.fsr_mfg && settings.hdr.enabled &&
                        settings.hdr.output == HdrOutput::ScRgb16Float)
                        ImGui::TextColored(Palette::StatusWarn,
                                           "FSR MFG needs 10-bit HDR/PQ. Classic FSR 2X also supports scRGB.");
                    changed |= ImGui::Checkbox("Interpolate HUD & UI (FSR FG)", &settings.fg.fsr_hud_interpolation);
                    tooltip("Off (default): passes HUDless color (Classic FSR 2X) or composites the native UI mask "
                            "(FSR MFG) so HUD and nameplates stay crisp without ghosting (moving HUD updates at base "
                            "FPS). On: omits HUDless/UI compositing so FSR interpolates the full backbuffer including "
                            "HUD and nameplates at the full generated framerate. Changes live.");
                }
                if (settings.fg.backend == FrameGeneration::DlssG) {
                    const char *presets[]{"Automatic", "Preset A", "Preset B", "Preset C"};
                    int fg_preset = int(settings.fg.model_preset);
                    if (ImGui::Combo("DLSS-G model preset", &fg_preset, presets, 4)) {
                        settings.fg.model_preset = FgModelPreset(fg_preset);
                        changed = true;
                    }
                    tooltip("Applies at a drained presentation boundary using verified native runtime hooks.");
                    if (!fg_state.preset_status.empty())
                        ImGui::TextDisabled("%s", fg_state.preset_status.c_str());
                    changed |= ImGui::Checkbox("Interpolate HUD & UI (DLSS-G)", &settings.fg.dlssg_hud_interpolation);
                    tooltip("Off (default): sends HUDless color + UI alpha mask to Streamline so HUD and nameplates "
                            "stay crisp without ghosting (moving HUD updates at base FPS). On: omits HUDless/UI tags "
                            "so DLSS-G interpolates the full backbuffer including HUD and nameplates at the full "
                            "generated framerate. Changes live.");
                }
                if (settings.fg.backend == FrameGeneration::XeFG) {
                    changed |= ImGui::Checkbox("Enable verified XeFG 6X unlock", &settings.fg.xefg_unlock);
                    tooltip("Uses the verified 1.3.1.78 provider and generated-frame pacing. Changes retire and "
                            "recreate the provider live.");
                    changed |= ImGui::Checkbox("Interpolate HUD & UI (XeFG)", &settings.fg.xefg_hud_interpolation);
                    tooltip("Off (default): enables XeFG UI Composition (BACKBUFFER_HUDLESS_UITEXTURE) with an "
                            "explicit UI mask + HUDless layer so HUD, opaque panels, and nameplates stay crisp "
                            "without ghosting or bleed-through (moving HUD updates at base FPS). On: disables XeFG UI "
                            "Composition so XeFG interpolates HUD and nameplates at the full generated framerate "
                            "(matches OptiScaler's HUDless UI). Changes live.");
                }
                changed |= ImGui::Checkbox("Force borderless fullscreen", &settings.fg.force_borderless);
                tooltip("Converts exclusive fullscreen to borderless windowed (matching OptiScaler's Force Borderless). "
                        "Prevents exclusive-fullscreen mode switches that disable XeFG/DLSS-G or break overlays. "
                        "Applies live and on startup.");

                const int fg_limit = overlay_ui::fg_factor_limit(settings, fg_state);

                int fg_factor = std::clamp(int(settings.fg.factor), 2, fg_limit);
                if (ImGui::SliderInt("FG multiplier", &fg_factor, 2, fg_limit, "%dX")) {
                    settings.fg.factor = unsigned(fg_factor);
                    settings.fg.dynamic = false;
                    changed = true;
                }
                tooltip("Choosing a multiplier switches to manual control. Enable Dynamic frame generation to "
                        "choose the multiplier automatically.");

                if (settings.fg.backend != FrameGeneration::FsrFG || settings.fg.fsr_mfg) {
                    changed |= ImGui::Checkbox("Dynamic frame generation", &settings.fg.dynamic);
                    tooltip("Automatically adjusts the multiplier to approach the target FPS.");
                    ImGui::BeginDisabled(!settings.fg.dynamic);
                    int target = int(settings.fg.target_fps);
                    if (ImGui::SliderInt("Target display FPS", &target, 30, 360)) {
                        settings.fg.target_fps = unsigned(target);
                        changed = true;
                    }
                    int dyn_min = std::clamp(int(settings.fg.dynamic_min_factor), 2, fg_limit);
                    int dyn_max = std::clamp(int(settings.fg.dynamic_max_factor), 2, fg_limit);
                    if (dyn_min > dyn_max) dyn_min = dyn_max;
                    if (ImGui::SliderInt("Dynamic min factor", &dyn_min, 2, fg_limit, "%dX")) {
                        settings.fg.dynamic_min_factor = unsigned(dyn_min);
                        if (settings.fg.dynamic_max_factor < settings.fg.dynamic_min_factor)
                            settings.fg.dynamic_max_factor = settings.fg.dynamic_min_factor;
                        changed = true;
                    }
                    tooltip("Lowest multiplier Dynamic FG may use (default 2X). Enforced for both fractional DLSS-G and integer-stepped FG.");
                    if (ImGui::SliderInt("Dynamic max factor", &dyn_max, 2, fg_limit, "%dX")) {
                        settings.fg.dynamic_max_factor = unsigned(dyn_max);
                        if (settings.fg.dynamic_min_factor > settings.fg.dynamic_max_factor)
                            settings.fg.dynamic_min_factor = settings.fg.dynamic_max_factor;
                        changed = true;
                    }
                    tooltip("Highest multiplier Dynamic FG may use (default max). Enforced for both fractional DLSS-G and integer-stepped FG.");
                    ImGui::EndDisabled();
                    std::string active_txt;
                    if (fg_state.available && fg_state.provider == settings.fg.backend) {
                        if (fg_state.native_dynamic && fg_state.rate_measured && fg_state.observed_ratio >= 1.0) {
                            char rbuf[32]{};
                            std::snprintf(rbuf, sizeof(rbuf), "  |  Active: %.1fX", double(fg_state.observed_ratio));
                            active_txt = rbuf;
                        } else {
                            active_txt = "  |  Active: " + std::to_string(fg_state.factor) + "X";
                        }
                    }
                    ImGui::TextDisabled("Multiplier control: %s%s",
                                        settings.fg.dynamic
                                            ? (fg_state.native_dynamic ? "Automatic (NVIDIA fractional)" : "Automatic")
                                            : "Manual",
                                        active_txt.c_str());
                }

                ImGui::Separator();
                float output_limit = settings.fg.max_output_fps;
                if (ImGui::SliderFloat("Max output FPS", &output_limit, 0, 500,
                                       output_limit > 0 ? "%.1f FPS" : "Unlimited")) {
                    settings.fg.max_output_fps = output_limit > 0 ? std::max(30.f, output_limit) : 0;
                    changed = true;
                }
                tooltip("Caps the final output including generated frames. Zero is unlimited.");
                ImGui::SameLine();
                if (ImGui::Button("Auto VRR")) {
                    const auto display = fg::display_timing();
                    const auto limit = fg::vrr_output_cap(display.refresh_hz);
                    if (limit > 0) {
                        settings.fg.max_output_fps = limit;
                        settings.fg.vrr_presentation = true;
                        changed = true;
                    }
                }
                tooltip("Reads the game display's refresh rate and leaves 0.3 ms of headroom, as in OptiScaler.");

                changed |= ImGui::Checkbox("VRR presentation", &settings.fg.vrr_presentation);
                tooltip("Uses unsynchronised flip presentation when supported in windowed/borderless mode.");
                changed |= ImGui::Checkbox("Override in-game VSync during FG", &settings.fg.override_game_vsync);
                tooltip("Automatically forces Present interval 0 when FFXIV's in-game VSync is active during Frame "
                        "Generation in Borderless/Windowed mode. Setting FFXIV's Frame Rate Limit to None is still recommended.");

                const char *latency_names[]{"Automatic", "Off", "NVIDIA Reflex", "Intel XeLL", "AMD Anti-Lag 2"};
                int latency = std::clamp(int(settings.fg.latency), 0, 4);
                if (ImGui::Combo("Latency reduction", &latency, latency_names, IM_ARRAYSIZE(latency_names))) {
                    settings.fg.latency = static_cast<LatencyReduction>(latency);
                    changed = true;
                }
                tooltip("Selects latency reduction separately for FSR and ordinary frames. Automatic uses Reflex.");
                changed |= ImGui::Checkbox("Keep latency reduction enabled with FG off", &settings.fg.reflex);
                if (settings.fg.enabled && settings.fg.backend == FrameGeneration::XeFG)
                    ImGui::TextDisabled("XeFG requires XeLL. Your latency selection is retained for FSR and FG off.");
                if (settings.fg.enabled && settings.fg.backend == FrameGeneration::DlssG)
                    ImGui::TextDisabled("DLSS-G uses Reflex. Your selection is retained for FSR and FG off.");
                if (settings.fg.enabled && settings.hdr.enabled &&
                    settings.hdr.output == HdrOutput::ScRgb16Float &&
                    settings.fg.backend != FrameGeneration::FsrFG)
                    ImGui::TextColored(Palette::StatusWarn,
                                       "DLSS-G and XeFG require 10-bit PQ HDR. Select 10-bit HDR, or use FSR FG for "
                                       "16-bit scRGB.");
            });

            draw_card("##xiv_fg_stat", "Live FG telemetry & HUD isolation", base_font, scale, [&](float) {
                if (!fg::output_requested())
                    ImGui::TextDisabled("Waiting for the presentation bridge; check status for initialization errors.");
                ImGui::TextWrapped("%s", fg_state.message.c_str());
                if (!fg_state.transition.empty())
                    ImGui::TextWrapped("%s", fg_state.transition.c_str());
                if (issues.fg_error && !fg_state.last_error.empty())
                    draw_issue_callout("Frame Generation", fg_state.failure_category, fg_state.last_error,
                                       fg_state.failure_remediation, fg_state.retry_attempts, fg_state.max_retries,
                                       fg_state.retries_exhausted, "Retry FG", &fg::retry);
                if (settings.fg.backend == FrameGeneration::DlssG && !fg_state.compatibility.empty())
                    ImGui::TextDisabled("%s", fg_state.compatibility.c_str());

                if (fg_state.available) {
                    if (fg_state.rate_measured) {
                        ImGui::Text("Real: %.1f FPS   |   Presented: %.1f FPS   |   Ratio: %.2fX (limit %uX)",
                                    fg_state.real_fps, fg_state.displayed_fps, fg_state.observed_ratio,
                                    fg_state.maximum);
                    } else {
                        ImGui::Text("Measuring output rate (device limit: %uX)", fg_state.maximum);
                    }
                    ImGui::TextDisabled("Latency: %s", fg_state.latency_name.c_str());
                }
                ImGui::TextDisabled("HUD isolation: always enabled  |  REST captures: %llu",
                                    static_cast<unsigned long long>(fg_state.rest_captures));
                tooltip("Uses OptiScaler_Hudless or XIVRender_Hudless after scene effects in REST's pre-UI group.");
                if (fg_state.vsync_overridden)
                    ImGui::TextColored(Palette::StatusOk,
                                       "In-game VSync detected & auto-overridden during FG (set FFXIV Frame Rate Limit to None).");
                if (fg_state.lightwarden_hdr_own_hudless_bypassed)
                    ImGui::TextColored(Palette::StatusWarn,
                                       "Lightwarden HdrOwn converts to HDR10 post-UI; HUDless capture bypassed to prevent brightness flashing.");
                if (fg_state.lightwarden_lens_stack_paused)
                    ImGui::TextColored(Palette::StatusWarn,
                                       "FG paused automatically while Lightwarden Stacked DoF is accumulating frames.");
                {
                    const auto pace = pacing::snapshot();
                    if (pace.count >= 5) {
                        ImGui::Separator();
                        const ImVec4 col = pace.grade == pacing::Snapshot::Grade::Smooth ? Palette::StatusOk
                                         : pace.grade == pacing::Snapshot::Grade::Fair   ? Palette::StatusWarn
                                         : pace.grade == pacing::Snapshot::Grade::Choppy ? Palette::StatusErr
                                                                                         : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
                        ImGui::TextColored(col,
                                           "Pacing (%s): avg %.2f ms  |  1%% low %.1f FPS  |  jitter %.2f ms  |  stutters %u",
                                           pacing::grade_name(pace.grade), double(pace.avg_ms),
                                           double(pace.low_1pct_fps), double(pace.jitter_ms), pace.stutters);
                        ImGui::PushStyleColor(ImGuiCol_PlotLines, col);
                        ImGui::PlotLines("##fg_pace_plot", pace.history_ms.data(), int(pace.count), 0,
                                         "Frame time (ms)", 0.0f, std::max(33.3f, pace.max_ms * 1.15f),
                                         ImVec2(ImGui::GetContentRegionAvail().x, 44.0f * scale));
                        ImGui::PopStyleColor();
                        if (ImGui::SmallButton("Reset pacing##fg"))
                            pacing::reset();
                    }
                }
            });

            ImGui::EndTabItem();
        }

        // =====================================================================
        // TAB 3: Neural Rendering
        // =====================================================================
        if (ImGui::BeginTabItem("Neural Rendering", nullptr, tab_flags(2))) {
            overlay_ui::shared_tab() = 2;
            ImGui::Dummy(ImVec2(0.0f, 4.0f * scale));
            ImGui::BeginDisabled(status.conflict);

            draw_card("##xiv_nr_core", "Neural Rendering core", base_font, scale, [&](float) {
                changed |= ImGui::Checkbox("Enable Neural Rendering", &settings.nr.enabled);
                tooltip("Runs NR over the game scene after native DLSS, before HUD and ReShade effects.");
                changed |= nr_shortcut(settings);
                changed |= ImGui::Checkbox("PreSR: generate NR before DLSS, apply after",
                                           &settings.nr.generate_before_sr_apply_after);
                tooltip("Runs NR asynchronously on D3D12 at input resolution while D3D11 runs DLSS Super Resolution, "
                        "overlapping GPU latency and transferring the matched edit with depth-aware upsampling.");
                const char *cadence_labels[]{"Off (every frame)", "2X Edit Cache (every 2nd frame)",
                                             "3X Edit Cache (every 3rd frame)", "4X Edit Cache (every 4th frame)"};
                int cadence_idx = std::clamp(int(settings.nr.edit_cadence) - 1, 0, 3);
                if (ImGui::Combo("Temporal Edit Cache", &cadence_idx, cadence_labels, IM_ARRAYSIZE(cadence_labels))) {
                    settings.nr.edit_cadence = unsigned(cadence_idx + 1);
                    changed = true;
                }
                tooltip("Skips heavy neural model evaluation on intermediate frames and reprojects the cached NR edit "
                        "using native motion vectors with depth/luminance disocclusion rejection. Cuts NR GPU cost by "
                        "50-75%.");
                changed |= ImGui::Checkbox("Post-SR temporal residual filter", &settings.nr.post_sr_temporal_filter);
                tooltip("Off (recommended) applies Post-SR NR directly without double-accumulating over the model's "
                        "own temporal history. Enable for multi-scale temporal stabilization of broad lighting and "
                        "fine detail.");
                changed |= ImGui::Checkbox("Keep faces (twin-pass face protection)", &settings.nr.keep_faces);
                tooltip("Runs a twin Pass 1 with character masking to recover NVIDIA's face mask, preserving scene "
                        "lighting on faces while stripping high-frequency face noise across all passes. Adds one "
                        "extra Pass 1 GPU evaluation.");
                changed |= nr_slider("Temporal residual history", settings.nr.residual_history, 0, .95f);
                tooltip("Stabilizes PreSR residual edits (and Post-SR when the filter above is enabled) using motion, "
                        "depth and clean-scene history.");

                const char *view_modes[]{"NR", "Raw", "Motion", "Depth"};
                int vm = std::clamp(int(settings.nr.view_mode), 0, 3);
                if (ImGui::Combo("Live view##nr", &vm, view_modes, IM_ARRAYSIZE(view_modes))) {
                    settings.nr.view_mode = static_cast<NrViewMode>(vm);
                    changed = true;
                }
                tooltip("Live diagnostic view (resets to NR on launch; instant, no model reset).");

                const char *match_names[]{"Off", "Subtle", "Balanced", "Strong"};
                int match_mode = std::clamp(int(settings.nr.match_game_tones), 0, 3);
                if (ImGui::Combo("Match game tones", &match_mode, match_names, IM_ARRAYSIZE(match_names))) {
                    settings.nr.match_game_tones = static_cast<NrMatchTones>(match_mode);
                    changed = true;
                }
                tooltip("Preserves the game's global scene exposure while keeping NR's local lighting and micro-detail.");

                if (nr_slider("RCAS sharpening", settings.nr.rcas_sharpening, 0.0f, 1.0f,
                              settings.nr.rcas_sharpening <= 0.001f ? "Off" : "%.2f"))
                    changed = true;
                tooltip("Contrast-adaptive sharpening applied right after NR with anti-ringing clamping.");

                const char *vram_names[]{"Full (double-buffered)", "Reduced (single-buffered)",
                                         "Minimal (single-buffered, no Post-SR history)"};
                int vram_mode = std::clamp(int(settings.nr.vram_buffering), 0, 2);
                if (ImGui::Combo("VRAM buffering", &vram_mode, vram_names, IM_ARRAYSIZE(vram_names))) {
                    settings.nr.vram_buffering = static_cast<NrVramBuffering>(vram_mode);
                    changed = true;
                }
                tooltip("Reduces D3D11/D3D12 transfer and history VRAM usage on 8-10 GB GPUs.");

                float nr_percent = settings.nr.model_scale * 100;
                if (nr_slider("NR model resolution", nr_percent, 25, 200, "%.0f%%")) {
                    settings.nr.model_scale = nr_percent / 100;
                    changed = true;
                }
                tooltip("Lower values reduce NR cost. Hold Ctrl and click to enter an exact percentage.");

                changed |= ImGui::Checkbox("Pause NR while game is unfocused", &settings.nr.pause_on_focus_loss);

                ImGui::Separator();
                ImGui::TextWrapped("%s", overlay_ui::steady_nr_status(rendering_status::nr(nr_status, settings.nr.enabled),
                                                                      settings.nr.edit_cadence).c_str());
                if (!nr_status.active_runtime.empty())
                    ImGui::TextDisabled("Loaded: %s  |  Model: %u x %u  |  Passes: %u",
                                        nr_status.active_runtime.c_str(), nr_status.width, nr_status.height,
                                        nr_status.passes);
                if (nr_status.gpu_timing_valid) {
                    const ImVec4 lat_col = nr_status.effective_ms <= 3.0f ? Palette::StatusOk
                                         : nr_status.effective_ms <= 7.0f ? Palette::StatusWarn
                                                                          : Palette::StatusErr;
                    if (settings.nr.edit_cadence > 1) {
                        ImGui::TextColored(lat_col,
                                           "Added NR render latency: +%.2f ms/frame avg (model: %.2f ms GPU, Edit "
                                           "Cache %ux, CPU: %.2f ms)",
                                           nr_status.effective_ms, nr_status.gpu_ms, settings.nr.edit_cadence,
                                           nr_status.cpu_ms);
                    } else {
                        ImGui::TextColored(lat_col, "Added NR render latency: +%.2f ms GPU (CPU: %.2f ms)",
                                           nr_status.gpu_ms, nr_status.cpu_ms);
                    }
                    tooltip("Measured on the private D3D12 NR queue via GPU timestamp queries (zero-stall readback). "
                            "Reflects live pass count, model resolution, foveation, and Temporal Edit Cache.");
                } else if (nr_status.active) {
                    ImGui::TextDisabled("Added NR render latency: measuring GPU time... (CPU: %.2f ms)",
                                        nr_status.cpu_ms);
                }
                if (nr_status.cached_frames || settings.nr.edit_cadence > 1)
                    ImGui::TextDisabled("Edit Cache: %llu reprojected frames (%llu full NR evals)",
                                        static_cast<unsigned long long>(nr_status.cached_frames),
                                        static_cast<unsigned long long>(nr_status.evaluations));
                if (nr_status.presr_storage_bytes)
                    ImGui::TextDisabled("PreSR private images: %.1f MiB",
                                        double(nr_status.presr_storage_bytes) / (1024 * 1024));
                if (nr_status.failed) {
                    draw_issue_callout("Neural Rendering", nr_status.failure_category, nr_status.message,
                                       nr_status.failure_remediation, nr_status.retry_attempts, nr_status.max_retries,
                                       nr_status.retries_exhausted, "Retry NR", &native_nr::retry);
                }
            });

            draw_card("##xiv_nr_tune", "Pass tuning, strength & optimization", base_font, scale, [&](float) {
                changed |= nr_controls(settings.nr);
                if (settings.nr.bottleneck_interval > 1) {
                    ImGui::TextDisabled("NR bottlenecks: %llu computed, %llu reused",
                                        nr_status.bottleneck_computed, nr_status.bottleneck_reused);
                    if (nr_status.reuse_disabled)
                        ImGui::TextWrapped("Using full computation for unverified bottleneck bindings or an "
                                           "unexpected kernel sequence.");
                    else if (!nr_status.bottleneck_computed)
                        ImGui::TextWrapped("Waiting for a verified bottleneck; unsupported models keep full "
                                           "computation.");
                }
            });

            draw_card("##xiv_nr_prof", "NR Presets", base_font, scale, [&](float) {
                static std::vector<std::string> presets;
                static bool presets_loaded = false;
                static int preset_index = 0;
                static char preset_name[65]{};
                static std::string preset_msg;
                auto refresh = [&] {
                    presets = list_nr_presets();
                    if (presets.empty())
                        preset_index = 0;
                    else
                        preset_index = std::clamp(preset_index, 0, int(presets.size()) - 1);
                    presets_loaded = true;
                };
                if (!presets_loaded)
                    refresh();
                const std::string selected =
                    (preset_index >= 0 && preset_index < int(presets.size())) ? presets[size_t(preset_index)] : "";
                const bool selected_builtin = is_builtin_nr_preset(selected);
                if (ImGui::BeginCombo("Preset##nr", selected.empty() ? "(none)" : selected.c_str())) {
                    for (int i = 0; i < int(presets.size()); ++i) {
                        const bool is_sel = (i == preset_index);
                        if (ImGui::Selectable(presets[size_t(i)].c_str(), is_sel)) {
                            preset_index = i;
                            std::string error;
                            if (load_nr_preset(presets[size_t(i)], settings.nr, error)) {
                                changed = true;
                                preset_msg = "Loaded \"" + presets[size_t(i)] + "\".";
                            } else {
                                preset_msg = error;
                            }
                        }
                        if (is_sel)
                            ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                if (ImGui::Button("Load preset") && !selected.empty()) {
                    std::string error;
                    if (load_nr_preset(selected, settings.nr, error)) {
                        changed = true;
                        preset_msg = "Loaded \"" + selected + "\".";
                    } else {
                        preset_msg = error;
                    }
                }
                ImGui::SameLine();
                ImGui::BeginDisabled(selected.empty() || selected_builtin);
                if (ImGui::Button("Delete preset")) {
                    std::string error;
                    if (delete_nr_preset(selected, error)) {
                        preset_msg = "Deleted \"" + selected + "\".";
                        refresh();
                    } else {
                        preset_msg = error;
                    }
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (ImGui::Button("Restore defaults")) {
                    const auto keep_rt = settings.nr.runtime_id;
                    const auto keep_en = settings.nr.enabled;
                    const auto keep_p = settings.nr.pause_on_focus_loss;
                    const auto keep_v = settings.nr.view_mode;
                    settings.nr = {};
                    settings.nr.runtime_id = keep_rt;
                    settings.nr.enabled = keep_en;
                    settings.nr.pause_on_focus_loss = keep_p;
                    settings.nr.view_mode = keep_v;
                    changed = true;
                    preset_msg = "NR settings restored to defaults.";
                }
                ImGui::InputTextWithHint("Save as##nr_preset_name", "New preset name...", preset_name,
                                         sizeof(preset_name));
                if (ImGui::Button("Save preset")) {
                    std::string error;
                    const std::string name(preset_name);
                    if (save_nr_preset(name, settings.nr, error)) {
                        refresh();
                        for (int i = 0; i < int(presets.size()); ++i)
                            if (presets[size_t(i)] == name) { preset_index = i; break; }
                        preset_msg = "Saved \"" + name + "\".";
                    } else {
                        preset_msg = error;
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("Refresh list"))
                    refresh();
                if (!preset_msg.empty())
                    ImGui::TextDisabled("%s", preset_msg.c_str());
                ImGui::TextDisabled("Built-in presets are read-only. User presets (including NR-1..NR-8) live in XIVRender/profiles/.");
            });

            ImGui::EndDisabled();
            ImGui::EndTabItem();
        }

        // =====================================================================
        // TAB 4: HDR
        // =====================================================================
        if (ImGui::BeginTabItem("HDR", nullptr, tab_flags(3))) {
            overlay_ui::shared_tab() = 3;
            ImGui::Dummy(ImVec2(0.0f, 4.0f * scale));

            draw_card("##xiv_hdr_out", "RenoDX scene HDR output", base_font, scale, [&](float) {
                if (ImGui::Checkbox("Enable scene HDR", &settings.hdr.enabled)) {
                    if (settings.hdr.enabled) {
                        settings.dlss.hdr_input = true;
                        settings.nr.hdr_input = true;
                    }
                    changed = true;
                }
                tooltip("Uses the game's original extended scene lighting through RenoDX FFXIV shaders. Saves an "
                        "SDR-compatible layer for existing ReShade effects. Enable Windows HDR before launching.");
                changed |= ImGui::Checkbox("Use display HDR format and peak brightness",
                                           &settings.hdr.automatic_display);
                tooltip("Follows the monitor containing the game window. Links above 10 bpc use 16-bit scRGB when the "
                        "frame generation provider supports it.");
                if (settings.hdr.automatic_display) {
                    ImGui::TextWrapped("%s", hdr::display_status().c_str());
                } else {
                    const char *formats[]{"HDR10 / 10-bit PQ", "16-bit floating point / scRGB"};
                    int output = settings.hdr.output == HdrOutput::ScRgb16Float ? 1 : 0;
                    if (ImGui::Combo("HDR output", &output, formats, IM_ARRAYSIZE(formats))) {
                        settings.hdr.output = output ? HdrOutput::ScRgb16Float : HdrOutput::Pq10;
                        changed = true;
                    }
                    tooltip("Applies at the next presentation boundary. 16-bit scRGB supports ordinary presentation "
                            "and FSR FG. DLSS-G and XeFG require 10-bit HDR10/PQ.");
                }
                ImGui::TextWrapped("%s", hdr::status().c_str());
                if (issues.hdr) {
                    draw_issue_callout("HDR", hdr_health.category, hdr_health.detail, hdr_health.remediation,
                                       0, 0, true, "Retry HDR", &hdr::retry);
                }
                if (lightwarden::hdr_deferred() || hdr::external_passthrough()) {
                    ImGui::PushStyleColor(ImGuiCol_Text, Palette::StatusOk);
                    ImGui::TextWrapped("%s",
                                       lightwarden::present()
                                           ? "Lightwarden's HDR swapchain is active; XIVRender passes it through "
                                             "untouched (including for Frame Generation). Disable Lightwarden HDR to "
                                             "use XIVRender HDR instead."
                                           : "An external HDR swapchain is active; XIVRender passes it through "
                                             "untouched to avoid double tone mapping.");
                    ImGui::PopStyleColor();
                } else if (hdr::display_settings(settings).enabled != hdr::active()) {
                    ImGui::TextColored(Palette::StatusWarn,
                                       "Output change is pending. If it cannot be applied, the previous output is "
                                       "retained.");
                }
            });

            draw_card("##xiv_hdr_cal", "Tone & colour calibration", base_font, scale, [&](float) {
                const auto slider = [&](const char *label, float &v, float low, float high, float fallback,
                                        const char *format) {
                    ImGui::PushID(label);
                    bool edit = ImGui::SliderFloat(label, &v, low, high, format, ImGuiSliderFlags_AlwaysClamp);
                    if (&v == &settings.hdr.peak_nits)
                        tooltip("Sets the output range for scene highlights above paper white.");
                    if (&v == &settings.hdr.paper_white_nits)
                        tooltip("Sets 3D scene diffuse white brightness. Default is 203 nits.");
                    if (&v == &settings.hdr.ui_white_nits)
                        tooltip("Sets UI and HUD brightness independently of scene Paper white. Set lower than Paper "
                                "white for comfortable HUD brightness without dimming the 3D world.");
                    if (&v == &settings.hdr.bloom_radius)
                        tooltip("Controls FFXIV's bloom blur radius (RenoDX BloomPass1/2). 0 eliminates bloom blur; "
                                "1 keeps vanilla bloom. Applies live in HDR and SDR.");
                    if (&v == &settings.hdr.vignette_strength)
                        tooltip("Controls FFXIV's screen-edge vignette strength (RenoDX Vignette). 0 disables "
                                "vignette; 1 keeps vanilla strength. Applies live in HDR and SDR.");
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Reset")) {
                        v = std::clamp(fallback, low, high);
                        edit = true;
                    }
                    ImGui::PopID();
                    return edit;
                };
                if (!settings.hdr.automatic_display)
                    changed |= slider("Peak brightness", settings.hdr.peak_nits,
                                      std::max(203.f, std::max(settings.hdr.paper_white_nits, settings.hdr.ui_white_nits)),
                                      4000, overlay_ui::default_peak(settings), "%.0f nits");
                changed |= slider("Paper white", settings.hdr.paper_white_nits, 48,
                                  std::min(1000.f, settings.hdr.peak_nits), 203, "%.0f nits");
                changed |= slider("UI brightness", settings.hdr.ui_white_nits, 48,
                                  std::min(1000.f, settings.hdr.peak_nits), 203, "%.0f nits");
                changed |= slider("Black level", settings.hdr.black_nits, 0, 1, 0, "%.3f nits");
                changed |= slider("HDR saturation", settings.hdr.saturation, 0, 2, 1, "%.2f");
                changed |= slider("HDR vibrance", settings.hdr.vibrance, -1, 1, 0, "%.2f");
                changed |= slider("HDR contrast", settings.hdr.contrast, .5f, 1.5f, 1, "%.2f");

                ImGui::Separator();
                changed |= slider("Bloom blur radius", settings.hdr.bloom_radius, 0.0f, 1.0f, 1.0f, "%.2f");
                changed |= slider("Vignette strength", settings.hdr.vignette_strength, 0.0f, 1.0f, 1.0f, "%.2f");

                ImGui::Separator();
                changed |= ImGui::Checkbox("RenoDX FFXIV scene grade", &settings.hdr.renodx_grade);
                changed |= ImGui::Checkbox("Preserve HDR highlights through ReShade",
                                           &settings.hdr.preserve_reshade_highlights);
                tooltip("ReShade effects receive bounded SDR. Their measured colour edits are carried onto retained "
                        "HDR scene highlights.");
                changed |= ImGui::Checkbox("Use scene HDR range for NR", &settings.nr.hdr_input);
                tooltip("Offers the extended scene range to NR through a bounded reversible proxy. Applies live and "
                        "resets NR history.");
                ImGui::TextDisabled("HDR DLSS uses the native model with linear scene input and separate history.");
            });

            draw_card("##xiv_hdr_video", "Pre-rendered videos", base_font, scale, [&](float) {
                changed |= ImGui::Checkbox("Video AutoHDR", &settings.hdr.video_boost);
                tooltip("Turns the game's pre-rendered videos into HDR with the PumboAutoHDR curve. Menus and gameplay are "
                        "not changed.");
                const float video_max = std::max(301.f, hdr::display_settings(settings).peak_nits);
                float video_peak = std::min(settings.hdr.video_peak_nits, video_max);
                if (ImGui::SliderFloat("Video peak brightness", &video_peak, 300, video_max, "%.0f nits",
                                       ImGuiSliderFlags_AlwaysClamp)) {
                    settings.hdr.video_peak_nits = video_peak;
                    changed = true;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Reset##video_peak")) {
                    settings.hdr.video_peak_nits = std::min(600.f, video_max);
                    changed = true;
                }
                tooltip("Brightness of the brightest parts of a video, up to your HDR peak brightness.");
                ImGui::TextWrapped("%s", !settings.hdr.video_boost ? "Off"
                                         : !hdr::active() ? "Needs HDR output" : hdr::video::status().c_str());
            });

            draw_card("##xiv_hdr_ss", "HDR screenshots", base_font, scale, [&](float) {
                changed |= ImGui::Checkbox("HDR copy of ReShade screenshots", &settings.hdr.screenshot_enabled);
                tooltip("Use ReShade's configured screenshot key. Saves an additional -HDR.png in ReShade's "
                        "screenshot folder, including effects and UI.");
                int profile = int(settings.hdr.screenshot_profile);
                if (ImGui::Combo("HDR screenshot colour profile", &profile,
                                 "Standard PQ (cICP)\0ICC PQ compatibility\0")) {
                    settings.hdr.screenshot_profile = ScreenshotProfile(profile);
                    changed = true;
                }
                ImGui::TextDisabled("%s", screenshots::status().c_str());
            });

            ImGui::EndTabItem();
        }

        // =====================================================================
        // TAB 5: ReShade & Profiles
        // =====================================================================
        if (ImGui::BeginTabItem("ReShade & Profiles", nullptr, tab_flags(4))) {
            overlay_ui::shared_tab() = 4;
            ImGui::Dummy(ImVec2(0.0f, 4.0f * scale));

            draw_card("##xiv_rs_depth", "ReShade depth & guides", base_font, scale, [&](float) {
                changed |= ImGui::Checkbox(lightwarden::present() ? "Automatic ReShade depth (Deferred to Lightwarden)" : "Automatic ReShade depth",
                                           &settings.reshade.automatic_depth);
                tooltip("Use the active game depth region automatically. Existing manual depth transforms are "
                        "retained.");
                changed |= ImGui::Checkbox("Automatic RTGI DLSS scale", &settings.reshade.automatic_rtgi_scale);
                tooltip("Synchronizes RTGI and shared guides to the measured fixed DLSS ratio. Native DRS uses a "
                        "stable output-sized RTGI grid with automatic depth.");
                if (ImGui::Checkbox("Native ReShade guides", &settings.reshade.native_guides)) {
                    if (settings.reshade.native_guides)
                        settings.reshade.automatic_depth = true;
                    changed = true;
                }
                tooltip("Requires native game DLSS. Enable XIVRender_Guides before effects that consume its guides.");
            });

            draw_card("##xiv_profiles", "Whole-settings profiles", base_font, scale, [&](float) {
                static int full_slot = 0;
                const char *slots[]{"Profile 1", "Profile 2", "Profile 3", "Profile 4",
                                    "Profile 5", "Profile 6", "Profile 7", "Profile 8"};
                ImGui::Combo("Slot##full", &full_slot, slots, IM_ARRAYSIZE(slots));
                if (ImGui::Button("Save profile")) {
                    std::string error;
                    save_message = save_full_slot(unsigned(full_slot + 1), settings, error)
                                       ? "Settings profile saved."
                                       : error;
                }
                ImGui::SameLine();
                if (ImGui::Button("Load profile")) {
                    std::string error;
                    if (load_full_slot(unsigned(full_slot + 1), settings, error))
                        changed = true;
                    else
                        save_message = error;
                }
                tooltip("Applies every XIVRender setting, including the NR shortcut. Save settings to use this "
                        "profile at startup.");
            });

            ImGui::EndTabItem();
        }

        // =====================================================================
        // TAB 6: Diagnostics
        // =====================================================================
        if (ImGui::BeginTabItem("Diagnostics", nullptr, tab_flags(5))) {
            overlay_ui::shared_tab() = 5;
            ImGui::Dummy(ImVec2(0.0f, 4.0f * scale));

            draw_card("##xiv_diag", "Runtime & pipeline diagnostics", base_font, scale, [&](float) {
                ImGui::Text("State: %s   |   DLSS hooks: %s   |   Live quality: %s",
                            status.phase.c_str(),
                            status.native_dlss_hooks ? "Ready" : "Not active",
                            status.native_quality ? "Ready" : "Not active");
                ImGui::Text("DLSS evaluations: %llu   |   Creates: %llu   |   Failures: %llu   |   Presents: %llu",
                            static_cast<unsigned long long>(status.evaluations),
                            static_cast<unsigned long long>(status.creates),
                            static_cast<unsigned long long>(status.failures),
                            static_cast<unsigned long long>(status.real_presents));
                ImGui::Text("NR: %llu evals, %llu applied, %llu skipped, %llu failures",
                            static_cast<unsigned long long>(nr_status.evaluations),
                            static_cast<unsigned long long>(nr_status.applied),
                            static_cast<unsigned long long>(nr_status.skipped),
                            static_cast<unsigned long long>(nr_status.failures));
                if (!nr_status.precision.empty())
                    ImGui::TextDisabled("NR kernels: %s", nr_status.precision.c_str());
                if (status.evaluated_resolution) {
                    ImGui::TextDisabled("Input source: %s  |  Allocation: %u x %u",
                                        status.resolution_source.c_str(),
                                        status.input_allocation_width, status.input_allocation_height);
                }
                ImGui::Separator();
                ImGui::TextWrapped("%s", preview::effects::status().c_str());
                ImGui::TextWrapped("%s", local_dlss::status().c_str());
                ImGui::TextWrapped("FG recording: %s",
                                   fg::diagnostics::enabled() ? fg::diagnostics::path().c_str() : "Disabled");
                if (fg::diagnostics::error())
                    ImGui::TextColored(Palette::StatusErr, "FG log write error: %u", fg::diagnostics::error());
                if (!status.runtime.empty())
                    ImGui::TextWrapped("%s", status.runtime.c_str());
                if (!status.signatures.empty())
                    ImGui::TextWrapped("%s", status.signatures.c_str());
            });

            draw_card("##xiv_pacing_diag", "Frame pacing statistics", base_font, scale, [&](float) {
                const auto pace = pacing::snapshot();
                if (pace.count < 5) {
                    ImGui::TextDisabled("Collecting real-frame timing samples...");
                } else {
                    const ImVec4 col = pace.grade == pacing::Snapshot::Grade::Smooth ? Palette::StatusOk
                                     : pace.grade == pacing::Snapshot::Grade::Fair   ? Palette::StatusWarn
                                     : pace.grade == pacing::Snapshot::Grade::Choppy ? Palette::StatusErr
                                                                                     : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
                    ImGui::TextColored(col, "Pacing grade: %s", pacing::grade_name(pace.grade));
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Reset stats"))
                        pacing::reset();
                    ImGui::Text("Avg: %.2f ms (%.1f FPS)   |   1%% low: %.1f FPS   |   Jitter: %.2f ms",
                                double(pace.avg_ms), double(pace.avg_fps), double(pace.low_1pct_fps),
                                double(pace.jitter_ms));
                    ImGui::TextDisabled("P95: %.2f ms  |  P99: %.2f ms  |  Max: %.2f ms  |  Std dev: %.2f ms  |  Spikes: %u",
                                        double(pace.p95_ms), double(pace.p99_ms), double(pace.max_ms),
                                        double(pace.stddev_ms), pace.stutters);
                    ImGui::PushStyleColor(ImGuiCol_PlotLines, col);
                    ImGui::PlotLines("##diag_pace_plot", pace.history_ms.data(), int(pace.count), 0,
                                     "Real-frame time (ms)", 0.0f, std::max(33.3f, pace.max_ms * 1.15f),
                                     ImVec2(ImGui::GetContentRegionAvail().x, 60.0f * scale));
                    ImGui::PopStyleColor();
                }
                ImGui::TextDisabled("Measures real engine frames; pauses >500 ms are excluded.");
            });

            draw_card("##xiv_sys_audit", "System & GPU driver recommendations", base_font, scale, [&](float) {
                const auto &report = audit_report;
                if (report.warnings > 0)
                    ImGui::TextColored(Palette::StatusWarn, "%u warning(s) - %s", report.warnings,
                                       report.vendor_name.c_str());
                else
                    ImGui::TextColored(Palette::StatusOk, "All checks OK - %s", report.vendor_name.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton("Re-check"))
                    force_audit = true;
                for (const auto &chk : report.checks) {
                    const ImVec4 col = chk.severity == system_audit::Severity::Warn ? Palette::StatusWarn
                                     : chk.severity == system_audit::Severity::Info ? ImGui::GetStyleColorVec4(ImGuiCol_Text)
                                                                                    : Palette::StatusOk;
                    ImGui::TextColored(col, "%s: %s", chk.name.c_str(), chk.value.c_str());
                    if (!chk.recommendation.empty())
                        ImGui::TextWrapped("  %s", chk.recommendation.c_str());
                }
                ImGui::Separator();
                ImGui::TextDisabled("Recommended %s driver settings (manual):", report.vendor_name.c_str());
                for (const auto &tip : report.driver_tips)
                    ImGui::BulletText("%s", tip.c_str());
                ImGui::TextDisabled("Read-only audit: XIVRender never modifies vendor driver profiles.");
            });

            draw_card("##xiv_vram", "Memory & VRAM guard", base_font, scale, [&](float) {
                changed |= ImGui::Checkbox("Emergency VRAM mip cap (last resort)", &settings.vram_emergency_mip_cap);
                tooltip("Strictly a last resort: only engages when DXGI local VRAM usage exceeds 96% of budget. "
                        "Drops mip 0 on newly loaded 2K/4K+ static compressed textures to prevent VRAM-paging lag spikes, "
                        "and disengages automatically once VRAM drops below 88%.");
                const auto vg = vram_guard::stats();
                if (vg.capped_textures > 0) {
                    ImGui::TextDisabled("Triggered: capped %llu textures (saved %.1f MB VRAM)%s",
                                        static_cast<unsigned long long>(vg.capped_textures),
                                        double(vg.saved_bytes) / (1024.0 * 1024.0),
                                        vg.emergency_active ? " - active" : " - standby");
                } else {
                    ImGui::TextDisabled("%s", vg.enabled
                                                  ? "Standby: engages only above 96% of DXGI VRAM budget."
                                                  : "Disabled.");
                }
            });

            draw_card("##xiv_log", "Logging", base_font, scale, [&](float) {
                changed |= ImGui::Checkbox("Enable logging", &settings.logging);
                tooltip("Write XIVRender.log and detailed frame-generation logs. Takes effect immediately; use Save "
                        "settings to remember this choice.");
            });

            ImGui::EndTabItem();
        }

        ImGui::EndTabBar();
    }

    if (changed) {
        request_settings(settings);
        has_unsaved_changes = true;
        save_message = "Changes applied live. Click Save settings to keep them across restarts.";
    }

    // --- Persistent Footer Action Bar ---
    draw_card("##xiv_footer", nullptr, base_font, scale, [&](float) {
        if (has_unsaved_changes) {
            ImGui::PushStyleColor(ImGuiCol_Button, Palette::Accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Palette::AccentHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, Palette::AccentActive);
        }
        if (ImGui::Button("Save settings")) {
            std::string error;
            if (save_requested_settings(error)) {
                has_unsaved_changes = false;
                save_message = "Settings saved.";
            } else {
                save_message = "Could not save settings: " + error;
            }
        }
        if (has_unsaved_changes)
            ImGui::PopStyleColor(3);

        ImGui::SameLine();
        if (ImGui::Button("Check runtime files"))
            request_rescan();
        tooltip("Read file versions and availability without reloading libraries.");

        ImGui::SameLine();
        if (ImGui::Button("Copy rendering status")) {
            ImGui::SetClipboardText(overlay_ui::copy_status_text(settings, issues, status, fg_state, nr_status,
                                                                 hdr_health).c_str());
            save_message = "Rendering status copied to clipboard.";
        }
        tooltip("Copy the current rendering state and any failure diagnosis to the clipboard.");

        if (!save_message.empty()) {
            ImGui::Dummy(ImVec2(0.0f, 2.0f * scale));
            ImGui::TextColored(has_unsaved_changes ? Palette::StatusWarn : Palette::StatusOk,
                               "%s", save_message.c_str());
        }
    });
}

} // namespace xivrender
