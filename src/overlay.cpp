// XIVRender overlay - Modern layout (black + accent design).
// Same settings, status lines and behavior as the Classic menu (overlay_classic.cpp);
// only the layout and look differ. Addition: Appearance tab (menu accent color and font).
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
#include <cctype>
#include <cstring>
#include <filesystem>
#include <type_traits>
#include <unordered_map>
#include <functional>
#include <string>
#include <vector>

namespace xivrender {
namespace {

// ---------------------------------------------------------------------------
// Colors
// ---------------------------------------------------------------------------
constexpr ImVec4 hex4(unsigned rgb, float a = 1.0f) {
    return ImVec4(float((rgb >> 16) & 255) / 255.0f, float((rgb >> 8) & 255) / 255.0f, float(rgb & 255) / 255.0f, a);
}

namespace C {
constexpr ImVec4 Bg = hex4(0x0A0B0A);
constexpr ImVec4 HeaderBg = hex4(0x0D0F0D);
constexpr ImVec4 NavBg = hex4(0x0C0E0C);
constexpr ImVec4 Card = hex4(0x111311);
constexpr ImVec4 CardBorder = hex4(0x222622);
constexpr ImVec4 Divider = hex4(0x1E221E);
constexpr ImVec4 Inset = hex4(0x0A0B0A);
constexpr ImVec4 Frame = hex4(0x141714);
constexpr ImVec4 FrameHover = hex4(0x1C201C);
constexpr ImVec4 FrameBorder = hex4(0x2A302A);
constexpr ImVec4 Text = hex4(0xE8ECE6);
constexpr ImVec4 Soft = hex4(0xC9D0C7);
constexpr ImVec4 NavText = hex4(0xB7BFB5);
constexpr ImVec4 Muted = hex4(0x9AA39A);
constexpr ImVec4 Idle = hex4(0x6B746B);
constexpr ImVec4 OffTrack = hex4(0x1C201C);
constexpr ImVec4 OffBorder = hex4(0x363C36);
constexpr ImVec4 OffKnob = hex4(0x8A938A);
constexpr ImVec4 Warn = hex4(0xF2C45A);
constexpr ImVec4 WarnText = hex4(0xF7D98C);
constexpr ImVec4 WarnBg = hex4(0x1A1608);
constexpr ImVec4 WarnBorder = hex4(0x5A4A14);
constexpr ImVec4 Err = hex4(0xFF7A6B);
constexpr ImVec4 ErrText = hex4(0xFF9F94);
// Fixed "healthy" green for status lines and NR latency, so a red or
// amber accent can't make a healthy state look like a warning or an error.
constexpr ImVec4 Ok = hex4(0x7CC242);
constexpr ImVec4 OkText = hex4(0x9BD158);
constexpr ImVec4 ErrBg = hex4(0x1A0F0E);
constexpr ImVec4 ErrBorder = hex4(0x5A2A24);
} // namespace C

ImVec4 mix(ImVec4 a, ImVec4 b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}
float channel(float v) { return v <= 0.03928f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }
float luminance(ImVec4 c) { return 0.2126f * channel(c.x) + 0.7152f * channel(c.y) + 0.0722f * channel(c.z); }
float contrast_ratio(ImVec4 a, ImVec4 b) {
    const float la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05f) / (std::min(la, lb) + 0.05f);
}
unsigned to_hex(const float c[3]) {
    auto b = [](float v) { return unsigned(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return (b(c[0]) << 16) | (b(c[1]) << 8) | b(c[2]);
}

struct Theme {
    ImVec4 accent, hover, active, on_accent, sel_bg, sel_border, accent_text;
    float on_contrast = 0.0f;
};
Theme make_theme(unsigned rgb) {
    Theme t{};
    t.accent = hex4(rgb);
    t.hover = mix(t.accent, ImVec4(1, 1, 1, 1), 0.18f);
    t.active = mix(t.accent, ImVec4(0, 0, 0, 1), 0.15f);
    const float black = contrast_ratio(t.accent, C::Bg), white = contrast_ratio(t.accent, ImVec4(1, 1, 1, 1));
    t.on_accent = black >= white ? C::Bg : ImVec4(1, 1, 1, 1);
    t.on_contrast = std::max(black, white);
    t.sel_bg = mix(t.accent, C::Bg, 0.86f);
    t.sel_border = mix(t.accent, C::Bg, 0.60f);
    t.accent_text = luminance(t.accent) < 0.18f ? mix(t.accent, ImVec4(1, 1, 1, 1), 0.45f) : t.accent;
    return t;
}

// Per-frame drawing context.
struct Ctx {
    float s = 1.0f;     // layout scale: drawn text size relative to design_font
    float font = 13.0f; // base font size as drawn, in pixels
    float font_scale = 1.0f; // ReShade's own font scale, which ImGui applies on top of every PushFont size
    Theme t{};
};
Ctx g;

ImU32 u32(ImVec4 c) {
    c.w *= ImGui::GetStyle().Alpha;
    return ImGui::ColorConvertFloat4ToU32(c);
}

// ---------------------------------------------------------------------------
// Bundled Inter font (loaded by ReShade through its editor font slot)
// ---------------------------------------------------------------------------
std::filesystem::path addon_dir() {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&addon_dir), &module);
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(module, buf, MAX_PATH);
    return std::filesystem::path(buf).parent_path();
}
std::filesystem::path inter_path() { return addon_dir() / L"XIVRender" / L"fonts" / L"Inter-Regular.ttf"; }
std::string to_utf8(const std::wstring &w) {
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}
// Size of the bundled Inter file; ReShade loads the editor font from memory, so
// the atlas entry has no name and is recognized by its data size instead.
int inter_file_size() {
    static int size = [] {
        std::error_code ec;
        const auto n = std::filesystem::file_size(inter_path(), ec);
        return ec ? -1 : int(n);
    }();
    return size;
}
// Whether ReShade is set up to load the bundled Inter file through its editor font slot.
bool inter_requested(reshade::api::effect_runtime *runtime) {
    char value[1024]{};
    size_t size = sizeof(value) - 1;
    if (!reshade::get_config_value(runtime, "STYLE", "EditorFont", value, &size) || !value[0])
        return false;
    return _stricmp(value, to_utf8(inter_path().wstring()).c_str()) == 0;
}
void request_inter(reshade::api::effect_runtime *runtime) {
    if (inter_file_size() > 0)
        reshade::set_config_value(runtime, "STYLE", "EditorFont", to_utf8(inter_path().wstring()).c_str());
}
// Names of the fonts in ReShade's atlas, for the Menu font card when Inter is missing.
std::string atlas_font_names() {
    std::string out;
    // Guard raw ImFontAtlas/ImFont struct traversal against ABI mismatch (e.g. ReShade 6.9.1 / ImGui 1.93.1).
    if (std::strcmp(ImGui::GetVersion(), IMGUI_VERSION) != 0)
        return out;
    ImFontAtlas *atlas = ImGui::GetIO().Fonts;
    if (!atlas || atlas->Fonts.Size <= 0 || atlas->Fonts.Size > 64)
        return out;
    for (int i = 0; i < atlas->Fonts.Size; ++i) {
        ImFont *f = atlas->Fonts[i];
        if (!f || f->Sources.Size <= 0 || f->Sources.Size > 16 || !f->Sources[0])
            continue;
        if (!out.empty())
            out += " | ";
        out += f->Sources[0]->Name[0] ? f->Sources[0]->Name : "(unnamed)";
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), " %d KB", f->Sources[0]->FontDataSize / 1024);
        out += buf;
    }
    return out;
}
// Looked up every frame: ReShade can rebuild its atlas, so no pointer is kept.
ImFont *find_inter_font() {
    // Guard raw ImFontAtlas/ImFont struct traversal against ABI mismatch (e.g. ReShade 6.9.1 / ImGui 1.93.1).
    if (std::strcmp(ImGui::GetVersion(), IMGUI_VERSION) != 0)
        return nullptr;
    ImFontAtlas *atlas = ImGui::GetIO().Fonts;
    if (!atlas || atlas->Fonts.Size <= 0 || atlas->Fonts.Size > 64)
        return nullptr;
    const int want = inter_file_size();
    for (int i = 0; i < atlas->Fonts.Size; ++i) {
        ImFont *f = atlas->Fonts[i];
        if (!f || f->Sources.Size <= 0 || f->Sources.Size > 16 || !f->Sources[0])
            continue;
        const ImFontConfig *src = f->Sources[0];
        if (want > 0 && src->FontData && src->FontDataSize == want)
            return f;
        char name[48]{};
        for (size_t c = 0; c + 1 < sizeof(name) && src->Name[c]; ++c)
            name[c] = char(std::tolower(static_cast<unsigned char>(src->Name[c])));
        if (std::strstr(name, "inter-regular") || std::strstr(name, "inter regular"))
            return f;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Scale + style
// ---------------------------------------------------------------------------
float reshade_font_scale() {
    const auto &st = ImGui::GetStyle();
    const float scale = st.FontScaleMain * st.FontScaleDpi;
    return scale > 0.0f ? scale : 1.0f;
}

// Pushes a font size given in drawn pixels (like g.font).
void push_font(float px) { ImGui::PushFont(nullptr, px / g.font_scale); }

// All spacing and control sizes are designed for text of this size, in pixels.
constexpr float design_font = 20.0f;

struct StyleScope {
    int vars = 0;
    int colors = 0;
    float base_font = 13.0f;

    // ui_scale: the menu's own scale. Sets g.font_scale, g.font and g.s.
    StyleScope(float ui_scale, ImFont *font) {
        const auto &st = ImGui::GetStyle();
        base_font = st.FontSizeBase > 0.0f ? st.FontSizeBase : 13.0f;
        // ReShade scales fonts itself (by default 1.5x from 1440p and 2x from 2160p, and with Ctrl + mouse
        // wheel). The layout follows the size the text is really drawn at, so boxes always match it and
        // keep the same proportions at every font size.
        g.font_scale = reshade_font_scale();
        g.font = base_font * ui_scale * g.font_scale;
        g.s = g.font / design_font;
        const float s = g.s;
        ImGui::PushFont(font, g.font / g.font_scale);
        auto var = [&](ImGuiStyleVar idx, float v) { ImGui::PushStyleVar(idx, v); ++vars; };
        auto var2 = [&](ImGuiStyleVar idx, ImVec2 v) { ImGui::PushStyleVar(idx, v); ++vars; };
        auto col = [&](ImGuiCol idx, ImVec4 c) { ImGui::PushStyleColor(idx, c); ++colors; };
        var(ImGuiStyleVar_FrameRounding, 7.0f * s);
        var(ImGuiStyleVar_GrabRounding, 7.0f * s);
        var(ImGuiStyleVar_PopupRounding, 8.0f * s);
        var(ImGuiStyleVar_ChildRounding, 12.0f * s);
        var(ImGuiStyleVar_FrameBorderSize, 1.0f);
        var(ImGuiStyleVar_GrabMinSize, 14.0f * s);
        var2(ImGuiStyleVar_FramePadding, ImVec2(10.0f * s, 7.0f * s));
        var2(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f * s, 9.0f * s));
        var2(ImGuiStyleVar_ItemInnerSpacing, ImVec2(8.0f * s, 4.0f * s));
        var(ImGuiStyleVar_ScrollbarRounding, 8.0f * s);
        // ReShade doesn't scale its table padding with the font, so the columns would end up too close.
        var2(ImGuiStyleVar_CellPadding, ImVec2(st.CellPadding.x * g.font_scale, st.CellPadding.y * g.font_scale));
        col(ImGuiCol_Text, C::Text);
        col(ImGuiCol_TextDisabled, C::Muted);
        col(ImGuiCol_Border, C::FrameBorder);
        col(ImGuiCol_FrameBg, C::Inset);
        col(ImGuiCol_FrameBgHovered, C::Frame);
        col(ImGuiCol_FrameBgActive, C::FrameHover);
        col(ImGuiCol_CheckMark, g.t.accent);
        col(ImGuiCol_SliderGrab, g.t.accent);
        col(ImGuiCol_SliderGrabActive, g.t.hover);
        col(ImGuiCol_Button, C::Frame);
        col(ImGuiCol_ButtonHovered, C::FrameHover);
        col(ImGuiCol_ButtonActive, C::FrameBorder);
        col(ImGuiCol_Header, g.t.sel_bg);
        col(ImGuiCol_HeaderHovered, C::FrameHover);
        col(ImGuiCol_HeaderActive, g.t.sel_border);
        col(ImGuiCol_Separator, C::Divider);
        col(ImGuiCol_PopupBg, hex4(0x111311, 0.98f));
        col(ImGuiCol_ScrollbarBg, C::Bg);
        // Scrollbar: dimmed accent at rest, full accent when hovered or dragged.
        col(ImGuiCol_ScrollbarGrab, g.t.sel_border);
        col(ImGuiCol_ScrollbarGrabHovered, g.t.accent);
        col(ImGuiCol_ScrollbarGrabActive, g.t.hover);
        col(ImGuiCol_TextSelectedBg, g.t.sel_border);
        col(ImGuiCol_NavCursor, g.t.accent);
    }
    ~StyleScope() {
        ImGui::PopStyleColor(colors);
        ImGui::PopStyleVar(vars);
        ImGui::PopFont();
    }
};

// ---------------------------------------------------------------------------
// Widgets
// ---------------------------------------------------------------------------
void tooltip(const char *text) {
    if (text && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

const char *label_end(const char *label) {
    const char *hash = std::strstr(label, "##");
    return hash ? hash : label + std::strlen(label);
}

void gap(float px) { ImGui::Dummy(ImVec2(0.0f, px * g.s)); }

// Rounded card with optional title. Auto-sizes vertically.
template <class Fn>
void card(const char *id, const char *title, Fn &&body, ImVec4 bg = C::Card, ImVec4 border = C::CardBorder,
          ImVec4 title_col = C::Text) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * g.s, 14.0f * g.s));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, bg);
    ImGui::PushStyleColor(ImGuiCol_Border, border);
    if (ImGui::BeginChild(id, ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        if (title && *title) {
            push_font(g.font * 1.12f);
            ImGui::PushStyleColor(ImGuiCol_Text, title_col);
            ImGui::TextUnformatted(title);
            ImGui::PopStyleColor();
            ImGui::PopFont();
            gap(4);
        }
        body();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    gap(10);
}

// Inner sub-panel (darker inset box) inside a card.
template <class Fn>
void inset(const char *id, Fn &&body) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * g.s, 10.0f * g.s));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f * g.s);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, C::Inset);
    ImGui::PushStyleColor(ImGuiCol_Border, C::CardBorder);
    if (ImGui::BeginChild(id, ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        body();
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}

float tab_wrapped(ImVec4 col, const std::string &text);
void muted(const char *text) { tab_wrapped(C::Muted, text); }
// --- Tabular digits ----------------------------------------------------------
// Proportional fonts (Inter) give each digit its own width, so a changing
// number moves the text after it and can change where lines wrap. These
// helpers draw every digit in a fixed cell (the font's widest digit), like
// tabular figures, so live numbers change in place. Other text is unchanged.
bool tab_digit(char c) { return c >= '0' && c <= '9'; }

float tab_digit_cell() {
    static ImFont *font = nullptr;
    static float size = -1.0f, cell = 0.0f;
    ImFont *f = ImGui::GetFont();
    const float fs = ImGui::GetFontSize();
    if (f != font || fs != size) {
        font = f;
        size = fs;
        cell = 0.0f;
        char d[2] = {'0', 0};
        for (; d[0] <= '9'; ++d[0])
            cell = std::max(cell, ImGui::CalcTextSize(d).x);
    }
    return cell;
}

// Width of [b, e) with tabular digits, in the current font.
float tab_width(const char *b, const char *e) {
    const float cell = tab_digit_cell();
    float w = 0.0f;
    while (b < e) {
        if (tab_digit(*b)) {
            w += cell;
            ++b;
            continue;
        }
        const char *run = b;
        while (b < e && !tab_digit(*b))
            ++b;
        w += ImGui::CalcTextSize(run, b).x;
    }
    return w;
}
float tab_width(const char *text) { return tab_width(text, text + std::strlen(text)); }

// Draws [b, e) at pos with tabular digits, in the current font.
void tab_draw(ImDrawList *dl, ImVec2 pos, ImU32 col, const char *b, const char *e) {
    const float cell = tab_digit_cell();
    float x = pos.x;
    while (b < e) {
        if (tab_digit(*b)) {
            const float dw = ImGui::CalcTextSize(b, b + 1).x;
            dl->AddText(ImVec2(x + (cell - dw) * 0.5f, pos.y), col, b, b + 1);
            x += cell;
            ++b;
            continue;
        }
        const char *run = b;
        while (b < e && !tab_digit(*b))
            ++b;
        dl->AddText(ImVec2(x, pos.y), col, run, b);
        x += ImGui::CalcTextSize(run, b).x;
    }
}

// Splits text into lines no wider than max_w (tabular widths): breaks at
// spaces and newlines; a single word wider than the line is cut by character.
std::vector<std::pair<const char *, const char *>> tab_wrap(const char *text, float max_w) {
    std::vector<std::pair<const char *, const char *>> lines;
    const char *p = text, *end = text + std::strlen(text);
    while (p <= end) {
        const char *nl = std::find(p, end, '\n');
        const char *ls = p;     // current line start
        const char *last = p;   // end of the last word that fitted
        const char *q = p;
        while (q < nl) {
            const char *ws = q;
            while (ws < nl && *ws == ' ')
                ++ws;
            const char *we = ws;
            while (we < nl && *we != ' ')
                ++we;
            if (ws == nl)
                break;
            if (tab_width(ls, we) <= max_w || last == ls) {
                if (tab_width(ls, we) > max_w) {
                    // One word wider than the whole line: cut it by character.
                    const char *c = ws;
                    while (c < we) {
                        const char *n = c + 1;
                        while (n < we && (static_cast<unsigned char>(*n) & 0xC0) == 0x80)
                            ++n;
                        if (tab_width(ls, n) > max_w && c > ls) {
                            lines.emplace_back(ls, c);
                            ls = c;
                        }
                        c = n;
                    }
                }
                last = we;
                q = we;
            } else {
                lines.emplace_back(ls, last);
                ls = ws;
                last = ls;
                q = ws;
            }
        }
        lines.emplace_back(ls, last > ls ? last : ls);
        if (nl == end)
            break;
        p = nl + 1;
    }
    return lines;
}

// Wrapped text with tabular digits. Returns the height it used.
float tab_wrapped(ImVec4 col, const std::string &text) {
    const float w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const auto lines = tab_wrap(text.c_str(), w);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float lh = ImGui::GetFontSize();
    auto *dl = ImGui::GetWindowDrawList();
    const ImU32 c = u32(col);
    for (size_t i = 0; i < lines.size(); ++i)
        tab_draw(dl, ImVec2(p.x, p.y + lh * float(i)), c, lines[i].first, lines[i].second);
    const float h = lh * float(std::max<size_t>(1, lines.size()));
    ImGui::Dummy(ImVec2(w, h));
    return h;
}

void colored_wrapped(ImVec4 col, const std::string &text) { tab_wrapped(col, text); }

// Wrapped text whose content changes every frame (live counters). Digits are
// tabular, so numbers change in place. When a number gains a digit the text
// can still need another line; this keeps the tallest height seen for the
// current width, so the space only ever grows while it's shown.
void live_text(const char *id, const std::string &text, ImVec4 col, float font_scale = 1.0f) {
    static std::unordered_map<ImGuiID, ImVec2> reserved; // x = width, y = tallest height
    ImGui::PushID(id);
    const ImGuiID key = ImGui::GetID("##live");
    ImGui::PopID();
    const float w = ImGui::GetContentRegionAvail().x;
    push_font(g.font * font_scale);
    auto &r = reserved[key];
    if (std::abs(r.x - w) > 0.5f)
        r = ImVec2(w, 0.0f);
    // One group, so a tooltip() after this covers the text and not the empty space kept below it.
    ImGui::BeginGroup();
    const float start = ImGui::GetCursorPosY();
    const float h = tab_wrapped(col, text);
    ImGui::PopFont();
    r.y = std::max(r.y, h);
    if (r.y > h + 0.5f) {
        ImGui::SetCursorPosY(start + r.y);
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
    }
    ImGui::EndGroup();
}

void section_label(const char *text) {
    ImGui::PushStyleColor(ImGuiCol_Text, C::Muted);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

// Label left, pill switch right. Returns true when toggled. Optional sub-text
// is drawn under the label (used for the short explanations from tooltips).
bool toggle(const char *label, bool *v, const char *tip = nullptr, const char *sub = nullptr) {
    ImGui::PushID(label);
    const float s = g.s;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = std::max(120.0f * s, ImGui::GetContentRegionAvail().x);
    const float sw = 44.0f * s, sh = 24.0f * s;
    const float text_w = w - sw - 14.0f * s;
    const ImVec2 lsz = ImGui::CalcTextSize(label, label_end(label), false, text_w);
    float h = std::max(lsz.y, sh) + 4.0f * s;
    ImVec2 ssz(0, 0);
    if (sub) {
        push_font(g.font * 0.86f);
        ssz = ImGui::CalcTextSize(sub, nullptr, false, text_w);
        ImGui::PopFont();
        h = std::max(lsz.y + 3.0f * s + ssz.y, sh) + 4.0f * s;
    }
    const bool clicked = ImGui::InvisibleButton("##toggle", ImVec2(w, h));
    tooltip(tip);
    if (clicked)
        *v = !*v;
    const bool hovered = ImGui::IsItemHovered();
    auto *dl = ImGui::GetWindowDrawList();
    // The whole row is the button. Shade the full row on hover/press so the
    // label and its switch read as one control, even when they're far apart.
    if (hovered || ImGui::IsItemActive()) {
        // Cards clip at half their 16 px padding, so stay inside 7 px.
        const float px = 7.0f * s, py = 3.0f * s;
        const ImVec4 row = ImGui::IsItemActive() ? mix(C::FrameHover, g.t.accent, 0.10f) : C::FrameHover;
        dl->AddRectFilled(ImVec2(p.x - px, p.y - py), ImVec2(p.x + w + px, p.y + h + py), u32(row), 8.0f * s);
    }
    const float ty = sub ? p.y + 2.0f * s : p.y + (h - lsz.y) * 0.5f;
    dl->AddText(nullptr, 0.0f, ImVec2(p.x, ty), u32(C::Text), label, label_end(label), text_w);
    if (sub) {
        push_font(g.font * 0.86f);
        dl->AddText(nullptr, 0.0f, ImVec2(p.x, ty + lsz.y + 3.0f * s), u32(C::Muted), sub, nullptr, text_w);
        ImGui::PopFont();
    }
    const ImVec2 a(p.x + w - sw, p.y + (h - sh) * 0.5f), b(a.x + sw, a.y + sh);
    const float r = sh * 0.5f;
    if (*v) {
        dl->AddRectFilled(a, b, u32(hovered ? g.t.hover : g.t.accent), r);
        dl->AddCircleFilled(ImVec2(b.x - r, a.y + r), r - 3.0f * s, u32(g.t.on_accent));
    } else {
        // Hovered off-track is lighter than the row shade behind it.
        dl->AddRectFilled(a, b, u32(hovered ? mix(C::OffTrack, C::OffBorder, 0.5f) : C::OffTrack), r);
        dl->AddRect(a, b, u32(C::OffBorder), r, 0, 1.0f);
        dl->AddCircleFilled(ImVec2(a.x + r, a.y + r), r - 3.0f * s, u32(C::OffKnob));
    }
    ImGui::PopID();
    return clicked;
}

// Draws text centered in [a,b], shrinking down to 78% if needed and clipping cleanly inside the button.
void centered_text(ImDrawList *dl, ImVec2 a, ImVec2 b, float y, const char *text, ImVec4 col, float size) {
    float fs = size;
    push_font(fs);
    ImVec2 ts = ImGui::CalcTextSize(text);
    const float pad = 6.0f * g.s;
    const float room = std::max(1.0f, (b.x - a.x) - pad * 2.0f);
    if (ts.x > room && ts.x > 0.0f) {
        ImGui::PopFont();
        fs = std::max(size * 0.78f, size * room / ts.x);
        push_font(fs);
        ts = ImGui::CalcTextSize(text);
    }
    const float tx = ts.x <= room ? a.x + ((b.x - a.x) - ts.x) * 0.5f : a.x + pad;
    dl->PushClipRect(ImVec2(a.x + pad * 0.5f, a.y), ImVec2(b.x - pad * 0.5f, b.y), true);
    dl->AddText(ImVec2(tx, y + (size - fs) * 0.45f), u32(col), text);
    dl->PopClipRect();
    ImGui::PopFont();
}

struct Seg {
    std::string label;
    std::string sub;
    bool enabled = true;
    const char *tip = nullptr;
};

// Equal-width segmented buttons; automatically wraps into multiple balanced rows
// when a single row would crowd or clip item labels.
bool segmented(const char *id, const std::vector<Seg> &items, int &sel) {
    ImGui::PushID(id);
    const float s = g.s;
    const bool any_sub = std::any_of(items.begin(), items.end(), [](const Seg &x) { return !x.sub.empty(); });
    const float h = any_sub ? std::max(48.0f * s, g.font * 1.85f + 12.0f * s) : std::max(38.0f * s, g.font + 16.0f * s);
    const float pad = 4.0f * s, gp = 4.0f * s;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = std::max(80.0f * s, ImGui::GetContentRegionAvail().x);
    const int n = int(items.size());
    // Measure the widest label/sub-label so we know how many columns fit comfortably without crowding.
    float max_item_w = 0.0f;
    for (const auto &it : items) {
        push_font(g.font);
        const float lw = ImGui::CalcTextSize(it.label.c_str()).x;
        ImGui::PopFont();
        float sw = 0.0f;
        if (!it.sub.empty()) {
            push_font(g.font * 0.8f);
            sw = ImGui::CalcTextSize(it.sub.c_str()).x;
            ImGui::PopFont();
        }
        // Allow up to ~12% gentle shrink before wrapping, plus horizontal padding.
        max_item_w = std::max(max_item_w, std::max(lw, sw) * 0.88f + 14.0f * s);
    }
    int cols = std::max(1, n);
    while (cols > 1) {
        const float cand_bw = (w - pad * 2 - gp * float(cols - 1)) / float(cols);
        if (cand_bw >= max_item_w)
            break;
        --cols;
    }
    // Prefer balanced rows (e.g. 2x2 instead of 3+1 for 4 items, or 3x2 instead of 4+2 for 6 items).
    if (cols < n && cols > 1) {
        const int rows_needed = (n + cols - 1) / cols;
        cols = (n + rows_needed - 1) / rows_needed;
    }
    const int rows = std::max(1, (n + cols - 1) / cols);
    const float total_h = float(rows) * h + float(rows - 1) * gp + pad * 2;
    auto *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + total_h), u32(C::Inset), 10.0f * s);
    dl->AddRect(p, ImVec2(p.x + w, p.y + total_h), u32(C::CardBorder), 10.0f * s, 0, 1.0f);
    bool changed = false;
    for (int i = 0; i < n; ++i) {
        const int row = i / cols;
        const int col = i % cols;
        const int row_items = std::min(cols, n - row * cols);
        const float bw = (w - pad * 2 - gp * float(row_items - 1)) / float(std::max(1, row_items));
        const auto &it = items[size_t(i)];
        const ImVec2 a(p.x + pad + float(col) * (bw + gp), p.y + pad + float(row) * (h + gp));
        const ImVec2 b(a.x + bw, a.y + h);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(i);
        ImGui::BeginDisabled(!it.enabled);
        if (ImGui::InvisibleButton("##seg", ImVec2(bw, h)) && sel != i) {
            sel = i;
            changed = true;
        }
        const bool hovered = ImGui::IsItemHovered();
        tooltip(it.tip);
        const bool on = sel == i;
        if (on)
            dl->AddRectFilled(a, b, u32(g.t.accent), 7.0f * s);
        else if (hovered && it.enabled)
            dl->AddRectFilled(a, b, u32(C::FrameHover), 7.0f * s);
        const ImVec4 tc = on ? g.t.on_accent : (it.enabled ? C::Soft : C::Idle);
        const ImVec4 sc = on ? mix(g.t.on_accent, g.t.accent, 0.35f) : C::Idle;
        if (it.sub.empty()) {
            centered_text(dl, a, b, a.y + (h - g.font) * 0.5f, it.label.c_str(), tc, g.font);
        } else {
            centered_text(dl, a, b, a.y + h * 0.5f - g.font * 0.98f, it.label.c_str(), tc, g.font);
            centered_text(dl, a, b, a.y + h * 0.5f + g.font * 0.12f, it.sub.c_str(), sc, g.font * 0.8f);
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(w, total_h));
    ImGui::PopID();
    return changed;
}

// Draws text at pos with tabular digits, shrinking down to 78% if needed and clipping cleanly to max_w.
void fit_text(ImDrawList *dl, ImVec2 pos, float max_w, const char *text, ImVec4 col, float size) {
    const float safe_w = std::max(1.0f, max_w);
    float fs = size;
    push_font(fs);
    const float tw = tab_width(text);
    if (tw > safe_w && tw > 0.0f) {
        ImGui::PopFont();
        fs = std::max(size * 0.78f, size * safe_w / tw);
        push_font(fs);
    }
    dl->PushClipRect(ImVec2(pos.x, pos.y - 2.0f), ImVec2(pos.x + safe_w, pos.y + size * 1.45f), true);
    tab_draw(dl, ImVec2(pos.x, pos.y + (size - fs) * 0.4f), u32(col), text, text + std::strlen(text));
    dl->PopClipRect();
    ImGui::PopFont();
}

// Right edge of the current content region in screen space.
float content_right() { return ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x; }

// Small rounded badge, placed on the current line; wraps to the next line
// when it would run past the right edge.
void badge(const std::string &text, ImVec4 bg, ImVec4 fg, ImVec4 border) {
    const float s = g.s;
    push_font(g.font * 0.88f);
    const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 sz(ts.x + 20.0f * s, ts.y + 8.0f * s);
    const float radius = sz.y * 0.5f;
    const float right = content_right();
    if (p.x + sz.x > right && p.x > ImGui::GetWindowPos().x + ImGui::GetStyle().WindowPadding.x + 1.0f) {
        ImGui::NewLine();
        p = ImGui::GetCursorScreenPos();
    }
    auto *dl = ImGui::GetWindowDrawList();
    const ImVec2 text_pos(p.x + 10.0f * s, p.y + 4.0f * s);
    // Text wider than the whole line gets a taller badge with wrapped text.
    const bool wraps = p.x + sz.x > right;
    std::vector<std::pair<const char *, const char *>> lines;
    if (wraps) {
        const float room = std::max(1.0f, right - p.x);
        lines = tab_wrap(text.c_str(), std::max(1.0f, room - 20.0f * s));
        sz = ImVec2(room, ts.y * float(lines.size()) + 8.0f * s);
    }
    dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y), u32(bg), radius);
    if (border.w > 0)
        dl->AddRect(p, ImVec2(p.x + sz.x, p.y + sz.y), u32(border), radius, 0, 1.0f);
    if (wraps)
        for (size_t i = 0; i < lines.size(); ++i)
            tab_draw(dl, ImVec2(text_pos.x, text_pos.y + ts.y * float(i)), u32(fg), lines[i].first, lines[i].second);
    else
        dl->AddText(text_pos, u32(fg), text.c_str());
    ImGui::PopFont();
    ImGui::Dummy(sz);
}
void badge_on(const std::string &text) { badge(text, g.t.accent, g.t.on_accent, ImVec4(0, 0, 0, 0)); }
void badge_soft(const std::string &text) { badge(text, g.t.sel_bg, g.t.accent_text, g.t.sel_border); }
void badge_off(const std::string &text) { badge(text, C::OffTrack, C::NavText, C::OffBorder); }

// Concept-style slider: thin rounded track, accent fill up to the value and a
// round knob. ImGui's own slider still handles dragging and Ctrl+click entry;
// it is drawn transparent on top of the track.
template <class T>
bool track_slider(const char *id, T *v, T lo, T hi, float w) {
    const float s = g.s;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight();
    const float knob = 8.0f * s, th = 6.0f * s;
    const float t = hi > lo ? std::clamp(float(*v - lo) / float(hi - lo), 0.0f, 1.0f) : 0.0f;
    const float x0 = p.x + knob, x1 = p.x + w - knob, cy = p.y + h * 0.5f;
    const float kx = x0 + (x1 - x0) * t;
    auto *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(x0, cy - th * 0.5f), ImVec2(x1, cy + th * 0.5f), u32(C::FrameBorder), th * 0.5f);
    if (kx > x0)
        dl->AddRectFilled(ImVec2(x0, cy - th * 0.5f), ImVec2(kx, cy + th * 0.5f), u32(g.t.accent), th * 0.5f);
    dl->AddCircleFilled(ImVec2(kx, cy), knob, u32(g.t.accent));
    dl->AddCircle(ImVec2(kx, cy), knob, u32(C::Card), 0, 2.0f * s);

    const ImVec4 clear(0, 0, 0, 0);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, clear);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, clear);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, clear);
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, clear);
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, clear);
    ImGui::PushStyleColor(ImGuiCol_Border, clear);
    ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, knob * 2.0f);
    ImGui::SetNextItemWidth(w);
    bool changed;
    if constexpr (std::is_same_v<T, int>)
        changed = ImGui::SliderInt(id, v, lo, hi, "", ImGuiSliderFlags_AlwaysClamp);
    else
        changed = ImGui::SliderFloat(id, v, lo, hi, "", ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(6);
    return changed;
}

// Clickable slider value: click it to type a number. Enter or clicking away applies
// (clamped to the slider's range), Esc cancels. Ctrl+click on the bar still works too.
// One field is edited at a time; it is identified by the ID of "##value" in the current ID scope.
struct ValueEdit {
    ImGuiID id = 0;
    char buf[32]{};
    int frame = 0;
};
ValueEdit &value_edit() {
    static ValueEdit e;
    return e;
}
int fmt_decimals(const char *fmt) {
    const char *p = std::strstr(fmt, "%.");
    return p && p[2] >= '0' && p[2] <= '9' ? p[2] - '0' : 0;
}
float value_field_width(const char *display) {
    if (value_edit().id == ImGui::GetID("##value"))
        return std::max(ImGui::CalcTextSize(display).x, ImGui::CalcTextSize("00000.000").x) +
               ImGui::GetStyle().FramePadding.x * 2;
    return ImGui::CalcTextSize(display).x;
}
bool value_field(const char *display, double &val, double lo, double hi, int decimals) {
    auto &e = value_edit();
    const ImGuiID id = ImGui::GetID("##value");
    const float s = g.s;
    if (e.id == id) {
        const bool first = e.frame == ImGui::GetFrameCount() - 1;
        if (first)
            ImGui::SetKeyboardFocusHere();
        // No vertical padding, so the line keeps its height while typing.
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f * s, 0.0f));
        ImGui::SetNextItemWidth(value_field_width(display));
        ImGui::InputText("##value", e.buf, sizeof(e.buf),
                         ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_AutoSelectAll);
        ImGui::PopStyleVar();
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            e.id = 0;
            // Esc cancels; without this the rounded number shown in the field would be applied.
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                return false;
            char *end = nullptr;
            const double d = std::strtod(e.buf, &end);
            if (end != e.buf) {
                val = std::clamp(d, lo, hi);
                return true;
            }
        } else if (!first && !ImGui::IsItemActive()) {
            e.id = 0;
        }
        return false;
    }
    const ImVec2 ts = ImGui::CalcTextSize(display);
    if (ImGui::InvisibleButton("##value", ImVec2(std::max(ts.x, 1.0f), ImGui::GetTextLineHeight()))) {
        e.id = id;
        std::snprintf(e.buf, sizeof(e.buf), "%.*f", decimals, val);
        e.frame = ImGui::GetFrameCount();
    }
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    auto *dl = ImGui::GetWindowDrawList();
    if (ImGui::IsItemHovered()) {
        const float pad = 4.0f * s;
        dl->AddRectFilled(ImVec2(a.x - pad, a.y - pad * 0.5f), ImVec2(b.x + pad, b.y + pad * 0.5f), u32(C::Frame), 5.0f * s);
        dl->AddRect(ImVec2(a.x - pad, a.y - pad * 0.5f), ImVec2(b.x + pad, b.y + pad * 0.5f), u32(C::FrameBorder), 5.0f * s);
        ImGui::SetTooltip("Click to type a value. Ctrl+click on the slider works too.");
    }
    dl->AddText(a, ImGui::GetColorU32(ImGuiCol_Text), display);
    return false;
}

// Slider with the label (and value) on a line above and the bar full width.
bool slider_f(const char *label, float *v, float lo, float hi, const char *fmt, const char *tip = nullptr,
              const float *reset = nullptr) {
    ImGui::PushID(label);
    char value[64]{};
    std::snprintf(value, sizeof(value), fmt, double(*v));
    const float w = ImGui::GetContentRegionAvail().x;
    const float x0 = ImGui::GetCursorPosX();
    section_label(label);
    tooltip(tip);
    bool changed = false;
    float right = value_field_width(value);
    if (reset)
        right += ImGui::CalcTextSize("Reset").x + ImGui::GetStyle().FramePadding.x * 2 + 8.0f * g.s;
    // Value (and Reset) on the label's line when there is room, otherwise on
    // their own line, right-aligned, so nothing overlaps with any font.
    if (ImGui::CalcTextSize(label, label_end(label)).x + 12.0f * g.s + right <= w)
        { ImGui::SameLine(); ImGui::SetCursorPosX(x0 + w - right); }
    else
        ImGui::SetCursorPosX(x0 + std::max(0.0f, w - right));
    {
        double typed = *v;
        if (value_field(value, typed, lo, hi, fmt_decimals(fmt)) && float(typed) != *v) {
            *v = float(typed);
            changed = true;
        }
    }
    if (reset) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset")) {
            *v = *reset;
            changed = true;
        }
    }
    changed |= track_slider("##s", v, lo, hi, ImGui::GetContentRegionAvail().x);
    tooltip(tip);
    // Store exactly what is shown: round to the displayed precision, like Classic's sliders
    // (ImGui rounds to the format there; our bar hides its text, so it can't). A text label
    // without a number (e.g. "Model default") uses 2 decimals.
    if (changed) {
        const int d = std::strchr(fmt, '%') ? fmt_decimals(fmt) : 2;
        const double m = std::pow(10.0, d);
        *v = std::clamp(float(std::round(double(*v) * m) / m), lo, hi);
    }
    ImGui::PopID();
    return changed;
}
bool slider_i(const char *label, int *v, int lo, int hi, const char *fmt, const char *tip = nullptr) {
    ImGui::PushID(label);
    char value[64]{};
    std::snprintf(value, sizeof(value), fmt, *v);
    const float w = ImGui::GetContentRegionAvail().x;
    const float x0 = ImGui::GetCursorPosX();
    section_label(label);
    tooltip(tip);
    const float vw = value_field_width(value);
    if (ImGui::CalcTextSize(label, label_end(label)).x + 12.0f * g.s + vw <= w)
        { ImGui::SameLine(); ImGui::SetCursorPosX(x0 + w - vw); }
    else
        ImGui::SetCursorPosX(x0 + std::max(0.0f, w - vw));
    bool changed = false;
    {
        double typed = *v;
        if (value_field(value, typed, lo, hi, 0) && int(std::lround(typed)) != *v) {
            *v = int(std::lround(typed));
            changed = true;
        }
    }
    changed |= track_slider("##s", v, lo, hi, ImGui::GetContentRegionAvail().x);
    tooltip(tip);
    ImGui::PopID();
    return changed;
}

// Label left, [-] value [+] right.
bool stepper(const char *label, unsigned &v, unsigned lo, unsigned hi, const char *tip = nullptr) {
    ImGui::PushID(label);
    const float s = g.s;
    const float w = ImGui::GetContentRegionAvail().x;
    const float x0 = ImGui::GetCursorPosX();
    const float bs = std::max(30.0f * s, ImGui::GetFrameHeight());
    const float vw = std::max(34.0f * s, ImGui::CalcTextSize("88").x + 12.0f * s);
    const float controls = bs * 2 + vw + ImGui::GetStyle().ItemSpacing.x * 2;
    ImGui::AlignTextToFramePadding();
    // Label wraps before the buttons; if even that leaves too little room the
    // buttons move to their own line.
    const float label_room = w - controls - 12.0f * s;
    const bool same_line = label_room >= 80.0f * s;
    ImGui::PushTextWrapPos(same_line ? x0 + label_room : 0.0f);
    ImGui::TextUnformatted(label, label_end(label));
    ImGui::PopTextWrapPos();
    tooltip(tip);
    if (same_line)
        { ImGui::SameLine(); ImGui::SetCursorPosX(x0 + w - controls); }
    else
        ImGui::SetCursorPosX(x0 + std::max(0.0f, w - controls));
    bool changed = false;
    ImGui::BeginDisabled(v <= lo);
    if (ImGui::Button("-", ImVec2(bs, 0))) {
        --v;
        changed = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    const float cx = ImGui::GetCursorPosX();
    // The number is a field: click it to type a value. Enter or clicking away applies
    // (clamped to the range), Esc cancels.
    {
        static ImGuiID editing = 0;
        static unsigned edit_value = 0;
        static int edit_frame = 0;
        const ImGuiID id = ImGui::GetID("##value");
        const float fh = ImGui::GetFrameHeight();
        if (editing == id) {
            const bool first = edit_frame == ImGui::GetFrameCount() - 1;
            if (first)
                ImGui::SetKeyboardFocusHere();
            ImGui::SetNextItemWidth(vw);
            ImGui::InputScalar("##value", ImGuiDataType_U32, &edit_value, nullptr, nullptr, "%u",
                               ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_CharsDecimal);
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                const unsigned nv = std::clamp(edit_value, lo, hi);
                if (nv != v) {
                    v = nv;
                    changed = true;
                }
                editing = 0;
            } else if (!first && !ImGui::IsItemActive()) {
                editing = 0;
            }
        } else {
            char buf[16]{};
            std::snprintf(buf, sizeof(buf), "%u", v);
            if (ImGui::InvisibleButton("##value", ImVec2(vw, fh))) {
                editing = id;
                edit_value = v;
                edit_frame = ImGui::GetFrameCount();
            }
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            auto *dl = ImGui::GetWindowDrawList();
            if (ImGui::IsItemHovered()) {
                dl->AddRectFilled(a, b, u32(C::Frame), 6.0f * s);
                dl->AddRect(a, b, u32(C::FrameBorder), 6.0f * s);
                ImGui::SetTooltip("Click to type a value (%u-%u).", lo, hi);
            }
            const ImVec2 ts = ImGui::CalcTextSize(buf);
            dl->AddText(ImVec2(a.x + (vw - ts.x) * 0.5f, a.y + (fh - ts.y) * 0.5f), u32(C::Text), buf);
        }
    }
    // SameLine(x) would add the group offset inside two_columns; set X directly instead.
    ImGui::SameLine();
    ImGui::SetCursorPosX(cx + vw + ImGui::GetStyle().ItemSpacing.x);
    ImGui::BeginDisabled(v >= hi);
    if (ImGui::Button("+", ImVec2(bs, 0))) {
        ++v;
        changed = true;
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    return changed;
}

// Muted label above a full-width combo.
bool combo_row(const char *label, int *current, const char *const items[], int count, const char *tip = nullptr) {
    ImGui::PushID(label);
    section_label(label);
    tooltip(tip);
    ImGui::SetNextItemWidth(-FLT_MIN);
    const bool changed = ImGui::Combo("##c", current, items, count);
    tooltip(tip);
    ImGui::PopID();
    return changed;
}

// Accent primary button / outline-accent button / neutral button.
bool button_primary(const char *label, ImVec2 size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Button, g.t.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, g.t.hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, g.t.active);
    ImGui::PushStyleColor(ImGuiCol_Text, g.t.on_accent);
    ImGui::PushStyleColor(ImGuiCol_Border, g.t.accent);
    const bool r = ImGui::Button(label, size);
    ImGui::PopStyleColor(5);
    return r;
}
bool button_outline(const char *label, ImVec2 size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Button, g.t.sel_bg);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, mix(g.t.sel_bg, g.t.accent, 0.18f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, g.t.sel_border);
    ImGui::PushStyleColor(ImGuiCol_Text, g.t.accent_text);
    ImGui::PushStyleColor(ImGuiCol_Border, g.t.sel_border);
    const bool r = ImGui::Button(label, size);
    ImGui::PopStyleColor(5);
    return r;
}

// Status tile (header row).
void status_tile(const char *label, const std::string &value, const std::string &sub, ImVec4 dot, bool on,
                 float w) {
    const float s = g.s;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    // Height follows the font: three text lines plus padding.
    const float l1 = g.font * 0.8f, l2 = g.font * 1.04f, l3 = g.font * 0.82f;
    const float pad_y = 10.0f * s, gap1 = 6.0f * s, gap2 = 4.0f * s;
    const float h = pad_y * 2 + l1 + gap1 + l2 + gap2 + l3;
    auto *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), u32(C::Card), 10.0f * s);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), u32(C::CardBorder), 10.0f * s, 0, 1.0f);
    const float x = p.x + 12.0f * s, inner_w = w - 24.0f * s;
    float y = p.y + pad_y;
    const float r = 3.5f * s;
    if (on)
        dl->AddCircleFilled(ImVec2(x + r, y + l1 * 0.5f), r, u32(dot));
    else
        dl->AddCircle(ImVec2(x + r, y + l1 * 0.5f), r, u32(C::Idle), 0, 1.5f);
    fit_text(dl, ImVec2(x + r * 2 + 6.0f * s, y), inner_w - r * 2 - 6.0f * s, label, C::Muted, l1);
    y += l1 + gap1;
    fit_text(dl, ImVec2(x, y), inner_w, value.c_str(), on ? C::Text : C::Muted, l2);
    y += l2 + gap2;
    fit_text(dl, ImVec2(x, y), inner_w, sub.c_str(), C::Muted, l3);
    ImGui::Dummy(ImVec2(w, h));
}

// Value box used in telemetry / diagnostics grids.
void stat_box(const char *label, const std::string &value, float w) {
    const float s = g.s;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float l1 = g.font * 0.85f, l2 = g.font * 1.2f, pad_y = 9.0f * s, gp = 4.0f * s;
    const float h = pad_y * 2 + l1 + gp + l2;
    auto *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), u32(C::Inset), 8.0f * s);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), u32(C::CardBorder), 8.0f * s, 0, 1.0f);
    const float inner_w = w - 24.0f * s;
    fit_text(dl, ImVec2(p.x + 12.0f * s, p.y + pad_y), inner_w, label, C::Muted, l1);
    fit_text(dl, ImVec2(p.x + 12.0f * s, p.y + pad_y + l1 + gp), inner_w, value.c_str(), C::Text, l2);
    ImGui::Dummy(ImVec2(w, h));
}

// Responsive grid of stat boxes: automatically reduces columns when narrow so labels/values never crowd.
void stat_box_grid(const std::vector<std::pair<const char *, std::string>> &items) {
    if (items.empty())
        return;
    const float s = g.s;
    const float w = ImGui::GetContentRegionAvail().x;
    const float gp = 10.0f * s;
    float min_box_w = 0.0f;
    for (const auto &it : items) {
        push_font(g.font * 0.85f);
        const float lw = tab_width(it.first);
        ImGui::PopFont();
        push_font(g.font * 1.2f);
        const float vw = tab_width(it.second.c_str());
        ImGui::PopFont();
        min_box_w = std::max(min_box_w, std::max(lw, vw) * 0.90f + 26.0f * s);
    }
    const int n = int(items.size());
    int cols = n;
    while (cols > 1) {
        const float bw = (w - gp * float(cols - 1)) / float(cols);
        if (bw >= min_box_w)
            break;
        --cols;
    }
    if (cols < n && cols > 1) {
        const int rows = (n + cols - 1) / cols;
        cols = (n + rows - 1) / rows;
    }
    for (int i = 0; i < n; ++i) {
        const int row = i / cols;
        const int col = i % cols;
        const int row_items = std::min(cols, n - row * cols);
        const float bw = (w - gp * float(row_items - 1)) / float(std::max(1, row_items));
        if (col > 0)
            ImGui::SameLine(0.0f, gp);
        stat_box(items[size_t(i)].first, items[size_t(i)].second, bw);
        if (col == row_items - 1 && i + 1 < n)
            gap(6);
    }
}

float button_width(const char *label) {
    return ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2;
}
// Places the next item on the current line if `width` still fits there, otherwise on the next line.
void same_line_if_fits(float width) {
    ImGui::SameLine();
    if (ImGui::GetContentRegionAvail().x < width - 1.0f) // tolerance for rounded positions
        ImGui::NewLine();
}
// Profile slot dropdown with room for its two buttons behind it. When that would squeeze the dropdown,
// it gets the whole line and the buttons go below.
void slot_combo(const char *id, int *slot, const char *load, const char *save) {
    const char *slots[]{"Profile 1", "Profile 2", "Profile 3", "Profile 4",
                        "Profile 5", "Profile 6", "Profile 7", "Profile 8"};
    const float room = ImGui::GetContentRegionAvail().x - button_width(load) - button_width(save) -
                       ImGui::GetStyle().ItemSpacing.x * 2;
    const float least = button_width(slots[0]) + ImGui::GetFrameHeight();
    ImGui::SetNextItemWidth(room >= least ? room : -FLT_MIN);
    ImGui::Combo(id, slot, slots, IM_ARRAYSIZE(slots));
}

// Status tile dots follow the accent while healthy; warnings and errors keep their fixed colors.
ImVec4 health_dot(overlay_ui::Health h) {
    return h == overlay_ui::Health::Warn ? C::Warn : h == overlay_ui::Health::Error ? C::Err : g.t.accent;
}

// Status line with a leading dot.
void status_line(const std::string &text, bool ok) {
    const float s = g.s;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    auto *dl = ImGui::GetWindowDrawList();
    const float r = 4.0f * s;
    const float cy = p.y + ImGui::GetTextLineHeight() * 0.5f;
    if (ok)
        dl->AddCircleFilled(ImVec2(p.x + r, cy), r, u32(C::Ok));
    else
        dl->AddCircle(ImVec2(p.x + r, cy), r, u32(C::Idle), 0, 1.5f);
    ImGui::SetCursorScreenPos(ImVec2(p.x + r * 2 + 8.0f * s, p.y));
    colored_wrapped(ok ? C::OkText : C::Muted, text);
}

// Two equal columns when wide; automatically collapses to a single stacked column when narrow.
template <class A, class B>
void two_columns(const char *id, A &&left, B &&right) {
    if (ImGui::GetContentRegionAvail().x < 520.0f * g.s) {
        ImGui::PushID(id);
        left();
        gap(10);
        right();
        ImGui::PopID();
        return;
    }
    if (ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextColumn();
        left();
        ImGui::TableNextColumn();
        right();
        ImGui::EndTable();
    }
}

void draw_issue_callout(const char *feature, FailureCategory category, const std::string &detail,
                        const std::string &remediation, unsigned attempts, unsigned max_attempts,
                        bool exhausted, const char *retry_label = nullptr,
                        const std::function<void()> &on_retry = {}) {
    const ImVec4 color = exhausted ? C::ErrText : C::WarnText;
    push_font(g.font * 1.0f);
    colored_wrapped(color, std::string("[") + feature + " - " + failure_category_name(category) + "] " + detail);
    ImGui::PopFont();
    if (attempts > 0 && max_attempts > 0) {
        char buf[96]{};
        std::snprintf(buf, sizeof(buf), exhausted ? "Automatic recovery stopped after %u/%u attempts."
                                                  : "Automatic recovery in progress (attempt %u/%u).",
                      attempts, max_attempts);
        muted(buf);
    }
    if (!remediation.empty())
        muted(("Fix: " + remediation).c_str());
    if (retry_label && on_retry) {
        ImGui::PushStyleColor(ImGuiCol_Button, exhausted ? C::ErrBg : C::WarnBg);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, mix(exhausted ? C::ErrBg : C::WarnBg, color, 0.15f));
        ImGui::PushStyleColor(ImGuiCol_Border, exhausted ? C::ErrBorder : C::WarnBorder);
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        if (ImGui::SmallButton(retry_label))
            on_retry();
        ImGui::PopStyleColor(4);
    }
}

// ---------------------------------------------------------------------------
// NR helpers (same settings logic as the original overlay)
// ---------------------------------------------------------------------------
bool nr_profile(NrPassProfile &p) {
    bool changed = false;
    const char *styles[]{"Standard", "Natural", "Cinematic"};
    const char *presets[]{
        "Default (Auto)",
        "Preset A (310.8 / Full detail)",
        "Preset B (310.9 / Lightweight)",
        "Preset C",
    };
    int style = int(p.style), preset = int(p.preset);
    two_columns("##nr_prof_combos",
                [&] {
                    if (combo_row("Appearance profile", &style, styles, IM_ARRAYSIZE(styles))) {
                        p.style = unsigned(style);
                        changed = true;
                    }
                },
                [&] {
                    if (combo_row("Model preset", &preset, presets, IM_ARRAYSIZE(presets),
                                  "Selects the internal model inside the 310.9.16 runtime for this pass. "
                                  "Preset A uses the heavier 310.8 model (stronger contrast/AO/detail); "
                                  "Preset B uses the lighter, faster 310.9 model. Presets can be mixed per pass.")) {
                        p.preset = unsigned(preset);
                        changed = true;
                    }
                });
    changed |= slider_f("Intensity", &p.intensity, 0, 2, "%.2f");
    changed |= slider_f("Local structure", &p.structure, 0, 2, "%.2f");
    changed |= slider_f("Local tone", &p.tone, 0, 2, "%.2f");
    changed |= slider_f("Skin structure", &p.skin, -1, 2, p.skin <= -1.0f ? "Model default" : "%.2f",
                        "-1 uses the model's default skin structure.");
    changed |= toggle("Automatic skin mask", &p.auto_mask);
    return changed;
}

std::string key_name(unsigned code, unsigned mods);

// "Press a key" capture for the NR shortcut. Waits for a key (not a modifier or mouse button),
// takes the Ctrl/Shift/Alt held with it, and saves it when the key is released, so the press
// itself can't also toggle NR. Click the button again to cancel; Backspace clears (Unbound).
// Esc is ReShade's own key for closing its menu, so it isn't used here: closing the menu (or
// leaving the page) cancels the capture, so it can't stay armed while the menu is closed.
struct KeyCapture {
    bool active = false;
    unsigned key = 0, mods = 0;
    int last_frame = 0;
};
KeyCapture &key_capture() {
    static KeyCapture c;
    return c;
}
bool capturable_key(unsigned vk) {
    if (vk < 0x08 || vk > 0xFE)
        return false;
    switch (vk) {
    case VK_SHIFT: case VK_CONTROL: case VK_MENU: case VK_LSHIFT: case VK_RSHIFT: case VK_LCONTROL:
    case VK_RCONTROL: case VK_LMENU: case VK_RMENU: case VK_LWIN: case VK_RWIN: case VK_APPS:
    case VK_CAPITAL: case VK_NUMLOCK: case VK_PROCESSKEY: case VK_PACKET:
        return false;
    default:
        return true;
    }
}
// Returns true when a new key was bound (or cleared).
bool poll_key_capture(reshade::api::effect_runtime *rt, Settings &s) {
    auto &c = key_capture();
    if (!c.active || !rt)
        return false;
    // Not drawn last frame = the menu was closed or the page changed: cancel.
    const int frame = ImGui::GetFrameCount();
    if (c.last_frame && c.last_frame != frame - 1) {
        c = {};
        return false;
    }
    c.last_frame = frame;
    if (rt->is_key_pressed(VK_ESCAPE)) {
        c = {};
        return false;
    }
    if (rt->is_key_pressed(VK_BACK)) {
        c = {};
        s.nr_toggle_key = 0;
        s.nr_toggle_modifiers = 0;
        return true;
    }
    if (!c.key) {
        for (unsigned vk = 0x08; vk <= 0xFE; ++vk)
            if (vk != VK_ESCAPE && vk != VK_BACK && capturable_key(vk) && rt->is_key_pressed(vk)) {
                c.key = vk;
                c.mods = (rt->is_key_down(VK_CONTROL) ? 1u : 0u) | (rt->is_key_down(VK_SHIFT) ? 2u : 0u) |
                         (rt->is_key_down(VK_MENU) ? 4u : 0u);
                break;
            }
        return false;
    }
    if (rt->is_key_down(c.key))
        return false;
    s.nr_toggle_key = c.key;
    s.nr_toggle_modifiers = c.mods;
    c = {};
    return true;
}

bool nr_shortcut(Settings &s, reshade::api::effect_runtime *rt) {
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
    inset("##nr_shortcut", [&] {
        section_label("NR toggle shortcut");
        const auto it = std::find_if(keys.begin(), keys.end(), [&](const Key &k) { return k.code == s.nr_toggle_key; });
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Toggle key");
        ImGui::SameLine();
        float key_w = ImGui::CalcTextSize("Custom").x;
        for (const auto &key : keys)
            key_w = std::max(key_w, ImGui::CalcTextSize(key.name.c_str()).x);
        // A key bound by pressing it may not be in the list; show its real name instead of "Custom".
        const std::string current = it == keys.end() ? key_name(s.nr_toggle_key, 0) : it->name;
        key_w = std::max(key_w, ImGui::CalcTextSize(current.c_str()).x);
        ImGui::SetNextItemWidth(key_w + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetFrameHeight() + 4.0f * g.s);
        if (ImGui::BeginCombo("##key", current.c_str())) {
            for (const auto &key : keys)
                if (ImGui::Selectable(key.name.c_str(), key.code == s.nr_toggle_key)) {
                    s.nr_toggle_key = key.code;
                    if (!key.code)
                        s.nr_toggle_modifiers = 0; // same as Backspace while binding
                    key_capture() = {};
                    changed = true;
                }
            ImGui::EndCombo();
        }
        // Or press the key: bind button beside the list (own line if it doesn't fit).
        {
            auto &cap = key_capture();
            changed |= poll_key_capture(rt, s);
            const char *bind_label = cap.active ? "Press a key..." : "Press to bind";
            const float bind_w = ImGui::CalcTextSize("Press a key...").x + ImGui::GetStyle().FramePadding.x * 2;
            ImGui::SameLine();
            if (ImGui::GetContentRegionAvail().x < bind_w)
                ImGui::NewLine();
            if (cap.active ? button_primary(bind_label, ImVec2(bind_w, 0)) : ImGui::Button(bind_label, ImVec2(bind_w, 0)))
                cap = cap.active ? KeyCapture{} : KeyCapture{true};
            tooltip(cap.active ? "Press the key (with Ctrl, Shift or Alt if you like). Click this button again to "
                                 "cancel. Backspace removes the key."
                               : "Click, then press the key you want. You can also pick it from the list.");
        }
        ImGui::BeginDisabled(!s.nr_toggle_key);
        const char *names[]{"Ctrl", "Shift", "Alt"};
        // Ctrl, Shift and Alt stay together: if all three don't fit after the key controls,
        // the whole group moves to the next line (and wraps further only in very narrow windows).
        float group_w = 0;
        for (const char *n : names)
            group_w += ImGui::CalcTextSize(n).x + ImGui::GetStyle().FramePadding.x * 2;
        group_w += ImGui::GetStyle().ItemSpacing.x * 2;
        ImGui::SameLine();
        if (ImGui::GetContentRegionAvail().x < group_w)
            ImGui::NewLine();
        for (unsigned i = 0; i < 3; ++i) {
            if (i) {
                ImGui::SameLine();
                if (ImGui::GetContentRegionAvail().x < ImGui::CalcTextSize(names[i]).x + ImGui::GetStyle().FramePadding.x * 2)
                    ImGui::NewLine();
            }
            const unsigned bit = 1u << i;
            const bool on = (s.nr_toggle_modifiers & bit) != 0;
            if (on ? button_outline(names[i]) : ImGui::Button(names[i])) {
                s.nr_toggle_modifiers ^= bit;
                changed = true;
            }
        }
        ImGui::EndDisabled();
    });
    return changed;
}

std::string key_name(unsigned code, unsigned mods) {
    if (!code)
        return "Unbound";
    std::string k;
    if (code >= VK_F1 && code <= VK_F24) k = "F" + std::to_string(code - VK_F1 + 1);
    else if ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9')) k = std::string(1, char(code));
    else if (code >= VK_NUMPAD0 && code <= VK_NUMPAD9) k = "Numpad " + std::to_string(code - VK_NUMPAD0);
    else if (code == VK_INSERT) k = "Insert";
    else if (code == VK_DELETE) k = "Delete";
    else if (code == VK_HOME) k = "Home";
    else if (code == VK_END) k = "End";
    else if (code == VK_PRIOR) k = "Page Up";
    else if (code == VK_NEXT) k = "Page Down";
    else if (code == VK_PAUSE) k = "Pause";
    else if (code == VK_SCROLL) k = "Scroll Lock";
    // Keys that can be bound by pressing them.
    else if (code == VK_LEFT) k = "Left Arrow";
    else if (code == VK_RIGHT) k = "Right Arrow";
    else if (code == VK_UP) k = "Up Arrow";
    else if (code == VK_DOWN) k = "Down Arrow";
    else if (code == VK_TAB) k = "Tab";
    else if (code == VK_SPACE) k = "Space";
    else if (code == VK_RETURN) k = "Enter";
    else if (code == VK_SNAPSHOT) k = "Print Screen";
    else if (code == VK_MULTIPLY) k = "Numpad *";
    else if (code == VK_ADD) k = "Numpad +";
    else if (code == VK_SUBTRACT) k = "Numpad -";
    else if (code == VK_DECIMAL) k = "Numpad .";
    else if (code == VK_DIVIDE) k = "Numpad /";
    else {
        // Other keys (e.g. ; ' [ ] on the user's keyboard layout): ask Windows for the name.
        wchar_t buf[64]{};
        const LONG sc = LONG(MapVirtualKeyW(code, MAPVK_VK_TO_VSC)) << 16;
        k = sc && GetKeyNameTextW(sc, buf, int(std::size(buf))) > 0 ? to_utf8(buf) : "Key " + std::to_string(code);
    }
    return std::string(mods & 1 ? "Ctrl+" : "") + (mods & 2 ? "Shift+" : "") + (mods & 4 ? "Alt+" : "") + k;
}

// Width of the UI scale combo: its longest entry plus padding and the arrow button.
float ui_scale_width(reshade::api::effect_runtime *runtime) {
    char longest[32]{};
    std::snprintf(longest, sizeof(longest), "Auto (%.0f%%)", double(overlay_ui::auto_ui_scale(runtime) * 100.0f));
    const float text = std::max(ImGui::CalcTextSize(longest).x, ImGui::CalcTextSize("200%").x);
    return text + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetFrameHeight() + 4.0f * g.s;
}

bool ui_scale_selector(Settings &settings, reshade::api::effect_runtime *runtime) {
    const bool changed = overlay_ui::ui_scale_combo(settings, runtime, "##xiv_scale", ui_scale_width(runtime));
    tooltip("Scales XIVRender's text and controls for 1080p, 1440p, or 4K displays. Auto adapts to output height.");
    return changed;
}

// Hue circle: a color ring with a draggable marker and the current color in
// the middle. Hue 0 (red) is at the top, increasing clockwise. Arrow keys turn
// it while hovered or focused: 5 deg, Shift 15 deg, Ctrl 2 deg.
bool hue_ring(const char *id, float &hue, ImVec4 center_col, float size) {
    const float s = g.s;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 c(p.x + size * 0.5f, p.y + size * 0.5f);
    // Concept proportions: the color band takes ~46% of the radius, the
    // color preview in the middle ~30%.
    const float outer = size * 0.5f - 1.0f, ring = outer * 0.46f, inner = outer - ring;
    const float center_r = outer * 0.30f, marker_r = std::max(7.0f * s, ring * 0.2f);
    bool changed = false;
    ImGui::InvisibleButton(id, ImVec2(size, size));
    const bool hovered = ImGui::IsItemHovered();
    if (ImGui::IsItemActive()) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        float a = std::atan2(m.y - c.y, m.x - c.x) + 1.5707963f; // 0 at the top
        if (a < 0.0f)
            a += 6.2831853f;
        const float h = std::fmod(a / 6.2831853f, 1.0f);
        if (std::abs(h - hue) > 1e-4f) {
            hue = h;
            changed = true;
        }
    }
    if (hovered || ImGui::IsItemFocused()) {
        const auto &io = ImGui::GetIO();
        const float step = (io.KeyCtrl ? 2.0f : io.KeyShift ? 15.0f : 5.0f) / 360.0f;
        float dir = 0.0f;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_UpArrow)) dir = 1.0f;
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_DownArrow)) dir = -1.0f;
        if (dir != 0.0f) {
            hue = std::fmod(hue + dir * step + 1.0f, 1.0f);
            changed = true;
        }
    }
    tooltip("Drag around the ring to pick the hue. Arrow keys: 5 deg steps, Shift 15 deg, Ctrl 2 deg.");

    auto *dl = ImGui::GetWindowDrawList();
    constexpr int segments = 120;
    const float mid = (outer + inner) * 0.5f;
    for (int i = 0; i < segments; ++i) {
        const float a0 = float(i) / segments * 6.2831853f - 1.5707963f;
        const float a1 = float(i + 1) / segments * 6.2831853f - 1.5707963f + 0.01f;
        float r = 0, gg = 0, b = 0;
        ImGui::ColorConvertHSVtoRGB((float(i) + 0.5f) / segments, 1.0f, 1.0f, r, gg, b);
        ImVec2 pts[4];
        for (int k = 0; k < 4; ++k) {
            const float a = a0 + (a1 - a0) * (float(k) / 3.0f);
            pts[k] = ImVec2(c.x + std::cos(a) * mid, c.y + std::sin(a) * mid);
        }
        dl->AddPolyline(pts, 4, u32(ImVec4(r, gg, b, 1.0f)), 0, ring);
    }
    (void)inner;
    dl->AddCircleFilled(c, center_r, u32(center_col), 64);
    dl->AddCircle(c, center_r, u32(C::FrameBorder), 64, 2.0f * s);
    const float ma = hue * 6.2831853f - 1.5707963f;
    const ImVec2 mk(c.x + std::cos(ma) * mid, c.y + std::sin(ma) * mid);
    dl->AddCircle(mk, marker_r, u32(ImVec4(0, 0, 0, 1)), 24, 3.5f * s);
    dl->AddCircle(mk, marker_r, u32(ImVec4(1, 1, 1, 1)), 24, 2.0f * s);
    return changed;
}

enum Section { DlssPreviews, FrameGen, NeuralRendering, Hdr, ReShadeProfiles, Diagnostics, Appearance, SectionCount };

} // namespace

void draw_overlay(reshade::api::effect_runtime *runtime) {
    if (preview::effects::private_call())
        return;

    auto settings = settings_snapshot();
    if (settings.ui_layout == 0) {
        // Classic layout: the original menu, drawn with ReShade's default font.
        draw_overlay_classic(runtime);
        return;
    }
    const auto status = status_snapshot();
    const auto fg_state = fg::status();
    const auto nr_status = native_nr::snapshot();
    const auto hdr_health = hdr::failure_info();
    const auto preview_health = preview::diagnostics();

    static std::string save_message;
    static bool has_unsaved_changes = false;
    // save_message holds the result of the last action; the reminder stays until the settings are saved.
    const auto footer_message = [&] {
        if (!has_unsaved_changes)
            return save_message;
        return save_message + (save_message.empty() ? "" : " ") +
               "Changes applied live. Click Save settings to keep them across restarts.";
    };
    static int section = DlssPreviews;
    // Keep the same page when switching from Classic; Appearance (Modern only) isn't shared.
    if (overlay_ui::layout_switched_to(1) && overlay_ui::shared_tab() >= 0 && overlay_ui::shared_tab() < Appearance)
        section = overlay_ui::shared_tab();
    if (section < Appearance)
        overlay_ui::shared_tab() = section;
    if (overlay_ui::layout_switch_pending()) {
        overlay_ui::layout_switch_pending() = false;
        has_unsaved_changes = true;
        save_message.clear();
    }

    g.t = make_theme(settings.ui_accent);
    ImFont *menu_font = settings.ui_font == 1 ? find_inter_font() : nullptr;
    StyleScope style(overlay_ui::resolve_ui_scale(settings, runtime), menu_font);
    const float s = g.s;

    bool changed = false;

    const auto issues = overlay_ui::find_issues(settings, status, fg_state, nr_status, hdr_health, preview_health);

    // Root area fills the add-on tab with the dark background.
    ImGui::PushStyleColor(ImGuiCol_ChildBg, C::Bg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * s, 14.0f * s));
    // Scrolls only when the window is too short for the header, sidebar and footer.
    ImGui::BeginChild("##xiv_root", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding, 0);
    ImGui::PopStyleVar();

    // --- Header: logo, title, UI scale ---------------------------------------
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        // Content width and right edge, which leave room for the scrollbar when it shows.
        const float content_w = ImGui::GetContentRegionAvail().x;
        const float content_end = ImGui::GetCursorPosX() + content_w;
        auto *dl = ImGui::GetWindowDrawList();
        // Logo: 33 px box (was 30); the gap below the header shrinks by the same 3 px,
        // so the header keeps its height.
        const float box = 33.0f * s;
        const float round = 8.0f * s;
        dl->AddRectFilled(p, ImVec2(p.x + box, p.y + box), u32(mix(hex4(0x131613), g.t.accent, 0.14f)), round);
        ImVec4 edge = g.t.accent;
        edge.w = 0.45f;
        dl->AddRect(p, ImVec2(p.x + box, p.y + box), u32(edge), round, 0, 1.0f);
        // Crystal mark, laid out on the concept's 36 px grid.
        const ImU32 a = u32(g.t.accent);
        const float kc = box / 36.0f;
        auto pt = [&](float x, float y) { return ImVec2(p.x + x * kc, p.y + y * kc); };
        const ImVec2 crystal[4] = {pt(18, 6.5f), pt(25, 14.5f), pt(18, 29.5f), pt(11, 14.5f)};
        ImVec4 fill = g.t.accent;
        fill.w = 0.22f;
        dl->AddConvexPolyFilled(crystal, 4, u32(fill));
        ImVec4 facet = g.t.accent;
        facet.w = 0.8f;
        const ImU32 fc = u32(facet);
        const float ft = std::max(1.0f, 1.2f * kc);
        dl->AddLine(pt(11, 14.5f), pt(25, 14.5f), fc, ft);
        dl->AddLine(pt(18, 6.5f), pt(18, 29.5f), fc, ft);
        dl->AddLine(pt(14.5f, 14.5f), pt(18, 29.5f), fc, ft);
        dl->AddLine(pt(21.5f, 14.5f), pt(18, 29.5f), fc, ft);
        dl->AddPolyline(crystal, 4, a, ImDrawFlags_Closed, 2.2f * kc);
        ImGui::Dummy(ImVec2(box, box));
        ImGui::SameLine(0.0f, 10.0f * s);
        ImGui::BeginGroup();
        // SameLine() returns to the top of the row, so every item sets its own vertical position.
        const float row_y = ImGui::GetCursorPosY();
        const float title_y = row_y + (box - g.font * 1.4f) * 0.5f;
        ImGui::SetCursorPosY(title_y);
        push_font(g.font * 1.4f);
        ImGui::TextUnformatted("XIVRender");
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::SetCursorPosY(title_y + g.font * 0.3f);
        ImGui::TextDisabled("v%s", overlay_ui::menu_version);
        ImGui::EndGroup();
        const float title_end = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
        const float switch_w = overlay_ui::layout_switch_width(s);
        const float right = switch_w + 14.0f * s + ui_scale_width(runtime) +
                            ImGui::CalcTextSize("UI scale").x + ImGui::GetStyle().ItemSpacing.x;
        const float start_x = content_end - right;
        if (start_x >= title_end + 14.0f * s) {
            ImGui::SameLine();
            ImGui::SetCursorPosX(start_x);
            ImGui::SetCursorPosY(row_y + (box - ImGui::GetFrameHeight()) * 0.5f);
        } else {
            gap(6); // narrow window: switch and UI scale go on their own line
        }
        const float controls_y = ImGui::GetCursorPosY();
        overlay_ui::LayoutSwitchColors sw{C::Frame, C::FrameBorder, g.t.accent, g.t.on_accent, C::Muted, g.t.sel_bg};
        changed |= overlay_ui::layout_switch(settings.ui_layout, s, sw);
        if (content_w >= right) { // too narrow for both: UI scale goes under the switch
            ImGui::SameLine(0.0f, 14.0f * s);
            ImGui::SetCursorPosY(controls_y);
        }
        const float scale_y = ImGui::GetCursorPosY();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("UI scale");
        ImGui::SameLine();
        ImGui::SetCursorPosY(scale_y);
        changed |= ui_scale_selector(settings, runtime);
        gap(5); // 8 before the logo grew by 3
    }

    // --- Status tiles ---------------------------------------------------------
    {
        struct TileSpec {
            const char *label;
            std::string value;
            std::string sub;
            ImVec4 dot;
            bool on;
        };
        const auto tile = [&](const char *label, const overlay_ui::StatusItem &item) {
            return TileSpec{label, item.rate.empty() ? item.value : item.value + "  " + item.rate, item.detail,
                            health_dot(item.health), item.health != overlay_ui::Health::Idle};
        };
        TileSpec tiles[4]{
            tile("DLSS", overlay_ui::dlss_item(settings, status)),
            tile("FRAME GEN", overlay_ui::fg_item(settings, issues, fg_state)),
            tile("NEURAL RENDERING", overlay_ui::nr_item(settings, issues, nr_status)),
            tile("HDR", overlay_ui::hdr_item(settings, issues)),
        };
        tiles[2].sub = "Toggle key " + key_name(settings.nr_toggle_key, settings.nr_toggle_modifiers);
        const float w = ImGui::GetContentRegionAvail().x;
        const float gp = 10.0f * s;
        float needed_tile_w = 0.0f;
        for (const auto &t : tiles) {
            push_font(g.font * 0.8f);
            const float w1 = tab_width(t.label) + 14.0f * s;
            ImGui::PopFont();
            push_font(g.font * 1.04f);
            const float w2 = tab_width(t.value.c_str());
            ImGui::PopFont();
            push_font(g.font * 0.82f);
            const float w3 = tab_width(t.sub.c_str());
            ImGui::PopFont();
            needed_tile_w = std::max(needed_tile_w, std::max({w1, w2, w3}) * 0.90f + 28.0f * s);
        }
        const int tile_cols = (w >= needed_tile_w * 4.0f + gp * 3.0f) ? 4
                            : (w >= needed_tile_w * 2.0f + gp)        ? 2
                                                                      : 1;
        const float tw = (w - gp * float(tile_cols - 1)) / float(tile_cols);
        for (int i = 0; i < 4; ++i) {
            if (i % tile_cols != 0)
                ImGui::SameLine(0.0f, gp);
            status_tile(tiles[i].label, tiles[i].value, tiles[i].sub, tiles[i].dot, tiles[i].on, tw);
            if (i % tile_cols == tile_cols - 1 && i + 1 < 4)
                gap(8);
        }
        gap(10);

        const auto gpu = gpu_telemetry::sample();
        const auto vguard = vram_guard::stats();
        const auto fps = overlay_ui::live_fps(settings, status, fg_state);
        const bool show_telemetry_bar = gpu.available || fps.real > 0.0 || fps.fg_active;
        if (show_telemetry_bar) {
            const ImVec4 gpu_dot = health_dot(overlay_ui::gpu_health(gpu));
            std::string fps_line;
            std::string hw_line;
            char buf[80]{};
            if (fps.real > 0.0) {
                std::snprintf(buf, sizeof(buf), "Real %.0f FPS", fps.real);
                fps_line += buf;
            }
            if (fps.fg_active) {
                if (!fps_line.empty()) fps_line += "  |  ";
                std::snprintf(buf, sizeof(buf), "FG %.0f FPS (%s)", fg_state.displayed_fps,
                              overlay_ui::fg_factor_text(fg_state).c_str());
                fps_line += buf;
            }
            if (gpu.has_temperature) {
                std::snprintf(buf, sizeof(buf), "%.0f C", double(gpu.temperature_c));
                hw_line += buf;
                if (gpu.has_hotspot) {
                    std::snprintf(buf, sizeof(buf), " (%.0f C hs)", double(gpu.hotspot_c));
                    hw_line += buf;
                }
            }
            if (gpu.has_power) {
                if (!hw_line.empty()) hw_line += "  |  ";
                std::snprintf(buf, sizeof(buf), "%.0f W", double(gpu.power_watts));
                hw_line += buf;
            }
            if (gpu.has_vram) {
                if (!hw_line.empty()) hw_line += "  |  ";
                std::snprintf(buf, sizeof(buf), "VRAM %.1f/%.1f GB",
                              gpu.vram_used_mb / 1024.0, gpu.vram_budget_mb / 1024.0);
                hw_line += buf;
            }
            if (gpu.has_ram) {
                if (!hw_line.empty()) hw_line += "  |  ";
                std::snprintf(buf, sizeof(buf), "RAM %.1f/%.0f GB",
                              gpu.ram_used_mb / 1024.0, gpu.ram_total_mb / 1024.0);
                hw_line += buf;
            }
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * s, 8.0f * s));
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f * s);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, C::Card);
            ImGui::PushStyleColor(ImGuiCol_Border, C::CardBorder);
            if (ImGui::BeginChild("##xiv_gpu_bar", ImVec2(0.0f, 0.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                auto *dl = ImGui::GetWindowDrawList();
                const ImVec2 p = ImGui::GetCursorScreenPos();
                const float r = 4.0f * s;
                dl->AddCircleFilled(ImVec2(p.x + r, p.y + g.font * 0.52f), r, ImGui::GetColorU32(gpu_dot));
                ImGui::Dummy(ImVec2(r * 2.0f + 4.0f * s, g.font));
                ImGui::SameLine(0.0f, 4.0f * s);
                ImGui::TextDisabled("SYSTEM");
                const std::string &row1 = !fps_line.empty() ? fps_line : hw_line;
                if (!row1.empty()) {
                    ImGui::SameLine(0.0f, 10.0f * s);
                    ImGui::TextUnformatted(row1.c_str());
                }
                const float row1_end = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
                if (!gpu.adapter_name.empty()) {
                    const std::string right_text = gpu.provider.empty()
                        ? gpu.adapter_name
                        : gpu.adapter_name + "  (" + gpu.provider + ")";
                    const float rw = ImGui::CalcTextSize(right_text.c_str()).x;
                    const float right_x = ImGui::GetWindowWidth() - 14.0f * s - rw;
                    if (right_x >= row1_end + 14.0f * s) {
                        ImGui::SameLine(right_x);
                        ImGui::TextDisabled("%s", right_text.c_str());
                    }
                }
                if (!fps_line.empty() && !hw_line.empty()) {
                    ImGui::PushStyleColor(ImGuiCol_Text, C::Muted);
                    ImGui::TextWrapped("%s", hw_line.c_str());
                    ImGui::PopStyleColor();
                }
            }
            ImGui::EndChild();
            if (ImGui::IsItemHovered()) {
                std::string tip = gpu.adapter_name.empty() ? "Active graphics adapter" : gpu.adapter_name;
                if (!gpu.provider.empty()) tip += " via " + gpu.provider;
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
                    std::snprintf(buf, sizeof(buf), "\nEmergency VRAM mip cap saved %.1f MB across %llu textures",
                                  double(vguard.saved_bytes) / (1024.0 * 1024.0),
                                  static_cast<unsigned long long>(vguard.capped_textures));
                    tip += buf;
                }
                if (!gpu.has_hotspot) tip += "\nGPU Hotspot is not exposed by this driver.";
                tooltip(tip.c_str());
            }
            ImGui::PopStyleColor(2);
            ImGui::PopStyleVar(2);
            gap(10);
        }

        if (lightwarden::present()) {
            card("##xiv_lightwarden", "Lightwarden Companion Mode (Automatic)", [&] {
                muted("Lightwarden.addon64 detected. XIVRender is automatically coordinating settings so both addons work together without manual setup:");
                gap(4);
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
    }

    // --- Attention card ------------------------------------------------------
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
        const bool severe = status.conflict || issues.permissions || issues.phase_missing || (issues.fg && fg_state.retries_exhausted) ||
                            (issues.nr && nr_status.retries_exhausted) || issues.hdr || issues.phase_inverted ||
                            (issues.preview && preview_health.retries_exhausted);
        card("##xiv_alert", "Attention needed", [&] {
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
            if (issues.fg)
                draw_issue_callout("Frame Generation", fg_state.failure_category,
                                   overlay_ui::fg_error_text(fg_state),
                                   fg_state.failure_remediation, fg_state.retry_attempts, fg_state.max_retries,
                                   fg_state.retries_exhausted, "Retry FG##top", &fg::retry);
            if (issues.fg_vsync)
                draw_issue_callout(
                    "Frame Pacing", FailureCategory::ConfigurationConflict,
                    "FFXIV is presenting with VSync enabled while Frame Generation is active, which can make camera panning choppy.",
                    "Enable 'Override in-game VSync during FG' in the Frame Gen tab (or switch to Borderless Windowed and set FFXIV Frame Rate Limit to None).",
                    0, 0, false);
            if (issues.nr)
                draw_issue_callout("Neural Rendering", nr_status.failure_category, nr_status.message,
                                   nr_status.failure_remediation, nr_status.retry_attempts, nr_status.max_retries,
                                   nr_status.retries_exhausted, "Retry NR##top", &native_nr::retry);
            if (issues.hdr)
                draw_issue_callout("HDR", hdr_health.category, hdr_health.detail, hdr_health.remediation,
                                   0, 0, true, "Retry HDR##top", &hdr::retry);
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
                    colored_wrapped(C::Muted, rest_fix_note.c_str());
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
            if (issues.lw_post_before_ui)
                draw_issue_callout(
                    "Lightwarden HUD Isolation", FailureCategory::ConfigurationConflict,
                    "Lightwarden's 'Effects before the UI' is OFF while Frame Generation is active.",
                    "Enable 'Effects before the UI' in Lightwarden (ReShade tab) so Frame Generation separates effects from UI.",
                    0, 0, false);
            if (issues.lw_follow_scene_size)
                draw_issue_callout(
                    "Lightwarden Render Scale", FailureCategory::ConfigurationConflict,
                    "Lightwarden's 'Follow the game's render size' is OFF while DLSS render scale is below 100%.",
                    "Enable 'Follow the game's render size' in Lightwarden (Tools -> Upscaling) to prevent misaligned AO/GI/fog/reflections.",
                    0, 0, false);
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
            if (issues.preview)
                draw_issue_callout("Character Preview", preview_health.category, preview_health.detail,
                                   preview_health.remediation, preview_health.retry_attempts,
                                   preview_health.max_retries, preview_health.retries_exhausted,
                                   preview_health.blocked ? nullptr : "Retry Preview##top",
                                   preview_health.blocked ? std::function<void()>{}
                                                          : std::function<void()>(&preview::retry));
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
        }, severe ? C::ErrBg : C::WarnBg, severe ? C::ErrBorder : C::WarnBorder, severe ? C::ErrText : C::WarnText);
    }

    // --- Body: sidebar + content ----------------------------------------------
    // Footer height: the rows of buttons, plus extra lines when the message has
    // to wrap below them (estimated from the measured text).
    const auto &footer_style = ImGui::GetStyle();
    const float footer_w = ImGui::GetContentRegionAvail().x;
    int footer_rows = 1;
    float footer_x = 0.0f; // end of the last button
    for (const char *b : {"Save settings", "Check runtime files", "Copy rendering status"}) {
        const float bw = button_width(b);
        if (footer_x > 0.0f && footer_x + footer_style.ItemSpacing.x + bw > footer_w) {
            ++footer_rows;
            footer_x = 0.0f;
        }
        footer_x += (footer_x > 0.0f ? footer_style.ItemSpacing.x : 0.0f) + bw;
    }
    float footer_h = ImGui::GetFrameHeight() * float(footer_rows) +
                     footer_style.ItemSpacing.y * float(footer_rows + 2) + 12.0f * s + 2.0f;
    if (const std::string message = footer_message(); !message.empty()) {
        if (footer_x + 16.0f * s + tab_width(message.c_str()) > footer_w)
            footer_h += ImGui::GetFontSize() * float(tab_wrap(message.c_str(), std::max(1.0f, footer_w)).size()) +
                        footer_style.ItemSpacing.y;
    }
    // The body is never shorter than the sidebar, so every page stays reachable.
    const float nav_row_h = std::max(36.0f * s, g.font + 18.0f * s);
    const float nav_gap = 4.0f * s, nav_pad_y = 10.0f * s;
    const float nav_h = nav_row_h * float(SectionCount) + nav_gap * float(SectionCount - 1) + nav_pad_y * 2.0f + 2.0f;
    const float body_h = std::max(nav_h, ImGui::GetContentRegionAvail().y - footer_h);
    {
        const char *names[SectionCount]{"DLSS & Previews", "Frame Gen", "Neural Rendering", "HDR",
                                        "ReShade & Profiles", "Diagnostics", "Appearance"};
        // Size the menu from its longest entry so every font and UI scale fits:
        // pad + dot + gap + text + right margin, plus the child's own padding.
        float widest = 0.0f;
        for (const char *n : names)
            widest = std::max(widest, ImGui::CalcTextSize(n).x);
        const float nav_pad = 8.0f * s;
        const float nav_w = std::max(170.0f * s, widest + 26.0f * s + 14.0f * s + nav_pad * 2.0f + 2.0f);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, C::NavBg);
        ImGui::PushStyleColor(ImGuiCol_Border, C::Divider);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(nav_pad, nav_pad_y));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 12.0f * s);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, nav_gap));
        ImGui::BeginChild("##xiv_nav", ImVec2(nav_w, body_h), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        auto *dl = ImGui::GetWindowDrawList();
        for (int i = 0; i < SectionCount; ++i) {
            ImGui::PushID(i);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float w = ImGui::GetContentRegionAvail().x, h = nav_row_h;
            if (ImGui::InvisibleButton("##nav", ImVec2(w, h)))
                section = i;
            const bool hovered = ImGui::IsItemHovered();
            const bool cur = section == i;
            if (cur) {
                dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), u32(g.t.sel_bg), 8.0f * s);
                dl->AddRect(p, ImVec2(p.x + w, p.y + h), u32(g.t.sel_border), 8.0f * s, 0, 1.0f);
                dl->AddCircleFilled(ImVec2(p.x + 14.0f * s, p.y + h * 0.5f), 3.0f * s, u32(g.t.accent));
            } else if (hovered) {
                dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), u32(C::Frame), 8.0f * s);
            }
            dl->AddText(ImVec2(p.x + 26.0f * s, p.y + (h - g.font) * 0.5f), u32(cur ? C::Text : C::NavText),
                        names[i]);
            ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(2);
    }
    ImGui::SameLine(0.0f, 14.0f * s);

    ImGui::PushStyleColor(ImGuiCol_ChildBg, C::Bg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(2.0f * s, 0.0f));
    ImGui::BeginChild("##xiv_content", ImVec2(0.0f, body_h), ImGuiChildFlags_AlwaysUseWindowPadding, 0);
    ImGui::PopStyleVar();

    switch (section) {
    // =========================================================================
    case DlssPreviews: {
        card("##xiv_dlss_status", "DLSS status & resolution", [&] {
            if (!status.evaluations)
                colored_wrapped(C::WarnText, "Enable DLSS in FFXIV's graphics settings to use these controls.");
            const std::string state = rendering_status::dlss(status, GetTickCount64());
            if (rendering_status::dlss_recent(status, GetTickCount64())) badge_on(state); else badge_off(state);
            if (!status.dlss_frame.empty()) {
                ImGui::SameLine();
                badge_soft(status.dlss_frame);
            }
            if (!status.message.empty())
                live_text("##dlss_message", status.message, C::Muted);
            gap(2);
            if (status.evaluated_resolution) {
                std::string bias = "-";
                if (settings.dlss.automatic_mip_bias && status.render_width && status.display_width) {
                    char buf[48]{};
                    std::snprintf(buf, sizeof(buf), "%.5f", double(status.mip_bias));
                    bias = buf;
                }
                const std::pair<const char *, std::string> cells[]{
                    {"Input", std::to_string(status.render_width) + " x " + std::to_string(status.render_height)},
                    {"Output", std::to_string(status.output_width) + " x " + std::to_string(status.output_height)},
                    {"Texture bias", bias},
                    {"Jitter phases", status.jitter_phases ? std::to_string(status.jitter_phases) : "-"}};
                float cell_w = 0.0f;
                for (const auto &[label, value] : cells)
                    cell_w = std::max({cell_w, ImGui::CalcTextSize(label).x, ImGui::CalcTextSize(value.c_str()).x});
                cell_w += ImGui::GetStyle().CellPadding.x * 2 + 2.0f;
                const float room = ImGui::GetContentRegionAvail().x;
                const int columns = room >= cell_w * 4 ? 4 : room >= cell_w * 2 ? 2 : 1;
                if (ImGui::BeginTable("##dlss_res", columns, ImGuiTableFlags_SizingStretchSame)) {
                    for (const auto &[label, value] : cells) {
                        ImGui::TableNextColumn();
                        section_label(label);
                        ImGui::TextUnformatted(value.c_str());
                    }
                    ImGui::EndTable();
                }
                muted("Measured from last successful DLSS frame");
            } else {
                muted("Input: Waiting for DLSS   |   Output: Waiting for DLSS");
            }
        });

        card("##xiv_dlss_ctrl", "DLSS upscaling controls", [&] {
            const bool lw_owns_dlss = lightwarden::dlss_active_in_lightwarden();
            if (lw_owns_dlss)
                colored_wrapped(C::WarnText, "Yielded to Lightwarden's DLSS controls (turn them off in Lightwarden and restart to manage DLSS here).");
            ImGui::BeginDisabled(status.conflict || lw_owns_dlss);
            changed |= toggle("Enable DLSS controls", &settings.dlss.enabled,
                              "Apply XIVRender's quality, model and texture-detail choices. FFXIV still owns the game's "
                              "DLSS graphics option. Frame generation, latency reduction, NR and ReShade depth work "
                              "independently when these controls are off.");
            ImGui::BeginDisabled(!settings.dlss.enabled || !status.native_dlss_hooks);
            section_label("Quality");
            ImGui::BeginDisabled(!status.native_quality);
            const char *qtip = status.native_quality
                                   ? "Changes resolution live. Game / native DRS preserves FFXIV's size ranges and raster "
                                     "jitter; model selection remains independent."
                                   : "Live quality control is waiting for this game version to be recognized.";
            int quality = std::clamp(static_cast<int>(settings.dlss.quality), 0, 6);
            const std::vector<Seg> qs{{"Native / DLAA", "100%", true, qtip}, {"Ultra Quality", "77%", true, qtip},
                                      {"Quality", "67%", true, qtip},       {"Balanced", "58%", true, qtip},
                                      {"Performance", "50%", true, qtip},   {"Ultra Performance", "33%", true, qtip},
                                      {"Game / native DRS", "dynamic", true, qtip}};
            if (segmented("##quality", qs, quality)) {
                settings.dlss.quality = static_cast<DlssQuality>(quality);
                changed = true;
            }
            ImGui::EndDisabled();
            two_columns("##dlss_cols",
                        [&] {
                            const char *preset_names[] = {"Automatic", "Preset A", "Preset B", "Preset C", "Preset D",
                                                          "Preset E",  "Preset F", "Preset G", "Preset H", "Preset I",
                                                          "Preset J",  "Preset K", "Preset L", "Preset M"};
                            int preset = std::clamp(static_cast<int>(settings.dlss.model_preset), 0, 13);
                            if (combo_row("Model preset", &preset, preset_names, IM_ARRAYSIZE(preset_names),
                                          "Recreates native DLSS with the requested model, without changing quality. "
                                          "Availability depends on the installed NVIDIA DLSS runtime.")) {
                                settings.dlss.model_preset = static_cast<DlssModelPreset>(preset);
                                changed = true;
                            }
                        },
                        [&] {
                            gap(14);
                            changed |= toggle("Automatic texture detail", &settings.dlss.automatic_mip_bias,
                                              "Updates texture mip bias when the actual render resolution changes.");
                        });
            ImGui::BeginDisabled(settings.dlss.quality == DlssQuality::Game);
            changed |= toggle("Reduce WorldToScreen / plugin wiggle (native jitter)", &settings.dlss.native_jitter,
                              "Uses FFXIV's native raster jitter amplitude instead of boosting to full +/-0.5 px "
                              "in fixed DLSS quality modes. Stops Dalamud WorldToScreen overlays (such as Avarice, "
                              "Splatoon, BossMod, and PixelPerfect) and nameplates from shaking, at a slight cost to "
                              "sub-pixel DLSS AA sharpness.");
            ImGui::EndDisabled();
            if (status.native_dlss_hooks && settings.dlss.enabled &&
                status.last_created_model != int(settings.dlss.model_preset))
                muted("Model change pending a new native DLSS feature.");
            ImGui::EndDisabled();
            ImGui::EndDisabled();
        });

        card("##xiv_preview", "Character preview DLSS", [&] {
            changed |= toggle("Enable character preview DLSS", &settings.preview.dlss,
                              "Upscale character previews and portraits with separate DLSS histories. Turn off to use the "
                              "game's native previews and retire preview DLSS resources. Main-scene DLSS is independent.");
            ImGui::BeginDisabled(!settings.preview.dlss);
            two_columns("##prev_cols",
                        [&] {
                            unsigned n = std::clamp(settings.preview.nr_instance_limit, 1u, 4u);
                            if (stepper("Maximum preview DLSS instances", n, 1, 4,
                                        "Limits preview DLSS instances only; the main scene is not included. One uses "
                                        "the least memory. Extra views use native rendering when the limit or memory "
                                        "budget is reached.")) {
                                settings.preview.nr_instance_limit = n;
                                changed = true;
                            }
                        },
                        [&] {
                            changed |= toggle("ReShade effects inside previews and portraits", &settings.preview.effects,
                                              "Uses the active preset with separate preview guides and history. Only "
                                              "character textures are processed; surrounding HUD is untouched. Requires "
                                              "preview DLSS and uses additional memory.");
                        });
            ImGui::EndDisabled();
            const bool preview_preset_taau =
                settings.preview.dlss && settings.dlss.enabled &&
                (settings.dlss.model_preset == DlssModelPreset::L || settings.dlss.model_preset == DlssModelPreset::M);
            status_line(preview::status(), settings.preview.dlss && !preview_health.failed);
            if (preview_preset_taau)
                colored_wrapped(C::Soft, "DLSS Preset L/M cannot share D3D11 NGX with concurrent preview instances; "
                                         "using built-in 2X TAAU + CAS upscaling for previews and portraits.");
            if (preview_health.failed && !preview_health.blocked && ImGui::SmallButton("Retry preview DLSS"))
                preview::retry();
        });
        break;
    }

    // =========================================================================
    case FrameGen: {
        card("##xiv_fg_ctrl", "Frame generation & pacing", [&] {
            if (toggle("Enable frame generation", &settings.fg.enabled)) {
                if (settings.fg.enabled && settings.fg.backend == FrameGeneration::Off)
                    settings.fg.backend = FrameGeneration::DlssG;
                changed = true;
            }
            gap(2);
            two_columns("##fg_cols",
                [&] {
                    section_label("Frame generation provider");
                    int fg_backend = std::clamp(int(settings.fg.backend), 0, 3);
                    const std::vector<Seg> providers{{"Off", "", true, nullptr}, {"DLSS-G", "NVIDIA", true, nullptr},
                                                     {"XeFG", "Intel", true, nullptr}, {"FSR FG", "AMD", true, nullptr}};
                    if (segmented("##provider", providers, fg_backend)) {
                        settings.fg.backend = static_cast<FrameGeneration>(fg_backend);
                        settings.fg.enabled = fg_backend != 0;
                        settings.fg.factor =
                            std::min(settings.fg.factor, fg_backend == 3 ? (settings.fg.fsr_mfg ? 6u : 2u) : 6u);
                        changed = true;
                    }
                    if (settings.fg.backend == FrameGeneration::FsrFG) {
                        if (toggle("FSR multi-frame generation (DLSS Enabler)", &settings.fg.fsr_mfg,
                                   "Enables 2X through 6X when supported by DLSS Enabler. Off keeps classic FidelityFX "
                                   "2X. MFG supports SDR and 10-bit HDR/PQ.")) {
                            if (!settings.fg.fsr_mfg)
                                settings.fg.factor = 2;
                            changed = true;
                        }
                        if (settings.fg.fsr_mfg && settings.hdr.enabled && settings.hdr.output == HdrOutput::ScRgb16Float)
                            colored_wrapped(C::WarnText, "FSR MFG needs 10-bit HDR/PQ. Classic FSR 2X also supports scRGB.");
                        changed |= toggle("Interpolate HUD & UI (FSR FG)", &settings.fg.fsr_hud_interpolation,
                                          "Off (default): passes HUDless color (Classic FSR 2X) or composites the native "
                                          "UI mask (FSR MFG) so HUD and nameplates stay crisp without ghosting (moving HUD "
                                          "updates at base FPS). On: omits HUDless/UI compositing so FSR interpolates the "
                                          "full backbuffer including HUD and nameplates at the full generated framerate. Changes live.");
                    }
                    if (settings.fg.backend == FrameGeneration::DlssG) {
                        const char *presets[]{"Automatic", "Preset A", "Preset B", "Preset C"};
                        int fg_preset = int(settings.fg.model_preset);
                        if (combo_row("DLSS-G model preset", &fg_preset, presets, 4,
                                      "Applies at a drained presentation boundary using verified native runtime hooks.")) {
                            settings.fg.model_preset = FgModelPreset(fg_preset);
                            changed = true;
                        }
                        if (!fg_state.preset_status.empty())
                            muted(fg_state.preset_status.c_str());
                        changed |= toggle("Interpolate HUD & UI (DLSS-G)", &settings.fg.dlssg_hud_interpolation,
                                          "Off (default): sends HUDless color + UI alpha mask to Streamline so HUD and "
                                          "nameplates stay crisp without ghosting (moving HUD updates at base FPS). On: "
                                          "omits HUDless/UI tags so DLSS-G interpolates the full backbuffer including HUD "
                                          "and nameplates at the full generated framerate. Changes live.");
                    }
                    if (settings.fg.backend == FrameGeneration::XeFG) {
                        changed |= toggle("Enable verified XeFG 6X unlock", &settings.fg.xefg_unlock,
                                          "Uses the verified 1.3.1.78 provider and generated-frame pacing. Changes retire "
                                          "and recreate the provider live.");
                        changed |= toggle("Interpolate HUD & UI (XeFG)", &settings.fg.xefg_hud_interpolation,
                                          "Off (default): enables XeFG UI Composition (BACKBUFFER_HUDLESS_UITEXTURE) "
                                          "with an explicit UI mask + HUDless layer so HUD, opaque panels, and "
                                          "nameplates stay crisp without ghosting or bleed-through (moving HUD updates "
                                          "at base FPS). On: disables XeFG UI Composition so XeFG interpolates HUD "
                                          "and nameplates at the full generated framerate (matches OptiScaler's "
                                          "HUDless UI). Changes live.");
                    }
                    changed |= toggle("Force borderless fullscreen", &settings.fg.force_borderless,
                                      "Converts exclusive fullscreen to borderless windowed (matching OptiScaler's Force "
                                      "Borderless). Prevents exclusive-fullscreen mode switches that disable XeFG/DLSS-G "
                                      "or break overlays. Applies live and on startup.");

                    const int fg_limit = overlay_ui::fg_factor_limit(settings, fg_state);
                    if (settings.fg.backend != FrameGeneration::Off) {
                        section_label("FG multiplier");
                        tooltip("Choosing a multiplier switches to manual control. Enable Dynamic frame generation to "
                                "choose the multiplier automatically.");
                        std::vector<Seg> factors;
                        for (int f = 2; f <= fg_limit; ++f)
                            factors.push_back({std::to_string(f) + "X", "", true,
                                               "Choosing a multiplier switches to manual control."});
                        int idx = std::clamp(int(settings.fg.factor), 2, fg_limit) - 2;
                        if (segmented("##factor", factors, idx)) {
                            settings.fg.factor = unsigned(idx + 2);
                            settings.fg.dynamic = false;
                            changed = true;
                        }
                    }
                    if (settings.fg.backend != FrameGeneration::FsrFG || settings.fg.fsr_mfg) {
                        changed |= toggle("Dynamic frame generation", &settings.fg.dynamic,
                                          "Automatically adjusts the multiplier to approach the target FPS.");
                        ImGui::BeginDisabled(!settings.fg.dynamic);
                        int target = int(settings.fg.target_fps);
                        if (slider_i("Target display FPS", &target, 30, 360, "%d")) {
                            settings.fg.target_fps = unsigned(target);
                            changed = true;
                        }
                        int dyn_min = std::clamp(int(settings.fg.dynamic_min_factor), 2, fg_limit);
                        int dyn_max = std::clamp(int(settings.fg.dynamic_max_factor), 2, fg_limit);
                        if (dyn_min > dyn_max) dyn_min = dyn_max;
                        if (slider_i("Dynamic min factor", &dyn_min, 2, fg_limit, "%dX",
                                     "Lowest multiplier Dynamic FG may use (default 2X). Enforced for both fractional DLSS-G and integer-stepped FG.")) {
                            settings.fg.dynamic_min_factor = unsigned(dyn_min);
                            if (settings.fg.dynamic_max_factor < settings.fg.dynamic_min_factor)
                                settings.fg.dynamic_max_factor = settings.fg.dynamic_min_factor;
                            changed = true;
                        }
                        if (slider_i("Dynamic max factor", &dyn_max, 2, fg_limit, "%dX",
                                     "Highest multiplier Dynamic FG may use (default max). Enforced for both fractional DLSS-G and integer-stepped FG.")) {
                            settings.fg.dynamic_max_factor = unsigned(dyn_max);
                            if (settings.fg.dynamic_min_factor > settings.fg.dynamic_max_factor)
                                settings.fg.dynamic_min_factor = settings.fg.dynamic_max_factor;
                            changed = true;
                        }
                        ImGui::EndDisabled();
                        std::string ctl = std::string("Multiplier control: ") +
                                          (settings.fg.dynamic
                                               ? (fg_state.native_dynamic ? "Automatic (NVIDIA fractional)" : "Automatic")
                                               : "Manual");
                        if (fg_state.available && fg_state.provider == settings.fg.backend) {
                            if (fg_state.native_dynamic && fg_state.rate_measured && fg_state.observed_ratio >= 1.0) {
                                char rbuf[32]{};
                                std::snprintf(rbuf, sizeof(rbuf), "  |  Active: %.1fX", double(fg_state.observed_ratio));
                                ctl += rbuf;
                            } else {
                                ctl += "  |  Active: " + std::to_string(fg_state.factor) + "X";
                            }
                        }
                        muted(ctl.c_str());
                    }
                },
                [&] {
                    float output_limit = settings.fg.max_output_fps;
                    const float x0 = ImGui::GetCursorPosX();
                    const float w = ImGui::GetContentRegionAvail().x;
                    section_label("Max output FPS");
                    tooltip("Caps the final output including generated frames. Zero is unlimited.");
                    char val[32]{};
                    if (output_limit > 0) std::snprintf(val, sizeof(val), "%.1f FPS", double(output_limit));
                    else std::snprintf(val, sizeof(val), "Unlimited");
                    ImGui::PushID("##maxout_value");
                    ImGui::SameLine(); ImGui::SetCursorPosX(x0 + w - value_field_width(val));
                    // Clickable like every slider value; 0 = Unlimited. Same rules as dragging below.
                    double typed = output_limit;
                    const bool typed_changed = value_field(val, typed, 0.0, 500.0, 1);
                    ImGui::PopID();
                    const float bw = ImGui::CalcTextSize("Auto VRR").x + ImGui::GetStyle().FramePadding.x * 2;
                    const float slider_w = std::max(40.0f * s, w - bw - ImGui::GetStyle().ItemSpacing.x);
                    bool limit_changed = track_slider("##maxout", &output_limit, 0.0f, 500.0f, slider_w);
                    if (typed_changed) {
                        output_limit = float(typed);
                        limit_changed = true;
                    }
                    if (limit_changed) {
                        // Shown with 1 decimal ("166.5 FPS"), so store 1 decimal, like Classic's slider.
                        output_limit = float(std::round(double(output_limit) * 10.0) / 10.0);
                        settings.fg.max_output_fps = output_limit > 0 ? std::max(30.f, output_limit) : 0;
                        changed = true;
                    }
                    tooltip("Caps the final output including generated frames. Zero is unlimited.");
                    ImGui::SameLine();
                    if (button_outline("Auto VRR")) {
                        const auto display = fg::display_timing();
                        const auto limit = fg::vrr_output_cap(display.refresh_hz);
                        if (limit > 0) {
                            settings.fg.max_output_fps = limit;
                            settings.fg.vrr_presentation = true;
                            changed = true;
                        }
                    }
                    tooltip("Reads the game display's refresh rate and leaves 0.3 ms of headroom, as in OptiScaler.");
                    changed |= toggle("VRR presentation", &settings.fg.vrr_presentation,
                                      "Uses unsynchronized flip presentation when supported in windowed/borderless mode.");
                    changed |= toggle("Override in-game VSync during FG", &settings.fg.override_game_vsync,
                                      "Automatically forces Present interval 0 when FFXIV's in-game VSync is active during "
                                      "Frame Generation in Borderless/Windowed mode. Setting FFXIV's Frame Rate Limit to "
                                      "None is still recommended.");
                    section_label("Latency reduction");
                    tooltip("Selects latency reduction separately for FSR and ordinary frames. Automatic uses Reflex.");
                    int latency = std::clamp(int(settings.fg.latency), 0, 4);
                    const char *ltip = "Selects latency reduction separately for FSR and ordinary frames. Automatic uses Reflex.";
                    const std::vector<Seg> lat{{"Automatic", "Uses Reflex", true, ltip}, {"Off", "None", true, ltip},
                                               {"Reflex", "NVIDIA", true, ltip},        {"XeLL", "Intel", true, ltip},
                                               {"Anti-Lag 2", "AMD", true, ltip}};
                    if (segmented("##latency", lat, latency)) {
                        settings.fg.latency = static_cast<LatencyReduction>(latency);
                        changed = true;
                    }
                    changed |= toggle("Keep latency reduction enabled with FG off", &settings.fg.reflex);
                    if (settings.fg.enabled && settings.fg.backend == FrameGeneration::XeFG)
                        muted("XeFG requires XeLL. Your latency selection is retained for FSR and FG off.");
                    if (settings.fg.enabled && settings.fg.backend == FrameGeneration::DlssG)
                        muted("DLSS-G uses Reflex. Your selection is retained for FSR and FG off.");
                    if (settings.fg.enabled && settings.hdr.enabled && settings.hdr.output == HdrOutput::ScRgb16Float &&
                        settings.fg.backend != FrameGeneration::FsrFG)
                        colored_wrapped(C::WarnText, "DLSS-G and XeFG require 10-bit PQ HDR. Select 10-bit HDR, or use "
                                                     "FSR FG for 16-bit scRGB.");
                });
        });

        card("##xiv_fg_stat", "Live FG telemetry & HUD isolation", [&] {
            if (!fg::output_requested())
                muted("Waiting for the presentation bridge; check status for initialization errors.");
            if (fg_state.available && fg_state.window_pause == fg::WindowPause::None) badge_on(fg_state.message);
            else badge_off(fg_state.message);
            if (!fg_state.transition.empty())
                muted(fg_state.transition.c_str());
            if (issues.fg_error && !fg_state.last_error.empty())
                draw_issue_callout("Frame Generation", fg_state.failure_category, fg_state.last_error,
                                   fg_state.failure_remediation, fg_state.retry_attempts, fg_state.max_retries,
                                   fg_state.retries_exhausted, "Retry FG", &fg::retry);
            if (settings.fg.backend == FrameGeneration::DlssG && !fg_state.compatibility.empty())
                muted(fg_state.compatibility.c_str());
            if (fg_state.lightwarden_hdr_own_hudless_bypassed)
                colored_wrapped(C::WarnText, "Lightwarden HdrOwn converts to HDR10 post-UI, so HUDless capture is bypassed to prevent brightness flashing. Enable HUD interpolation for smoother UI or switch off HdrOwn.");
            if (fg_state.lightwarden_lens_stack_paused)
                colored_wrapped(C::WarnText, "FG paused automatically while Lightwarden Stacked DoF is accumulating frames.");
            if (fg_state.available) {
                if (fg_state.rate_measured) {
                    char a[32]{}, b[32]{}, c[48]{};
                    std::snprintf(a, sizeof(a), "%.1f FPS", double(fg_state.real_fps));
                    std::snprintf(b, sizeof(b), "%.1f FPS", double(fg_state.displayed_fps));
                    std::snprintf(c, sizeof(c), "%.2fX (limit %uX)", double(fg_state.observed_ratio), fg_state.maximum);
                    stat_box_grid({{"Real", a}, {"Presented", b}, {"Ratio", c}});
                } else {
                    char buf[64]{};
                    std::snprintf(buf, sizeof(buf), "Measuring output rate (device limit: %uX)", fg_state.maximum);
                    colored_wrapped(C::Text, buf);
                }
                muted(("Latency: " + fg_state.latency_name).c_str());
            }
            char hud[96]{};
            std::snprintf(hud, sizeof(hud), "HUD isolation: always enabled  |  REST captures: %llu",
                          static_cast<unsigned long long>(fg_state.rest_captures));
            muted(hud);
            tooltip("Uses OptiScaler_Hudless or XIVRender_Hudless after scene effects in REST's pre-UI group.");
            if (fg_state.vsync_overridden)
                colored_wrapped(C::Ok, "In-game VSync detected and automatically overridden during FG (set FFXIV Frame Rate Limit to None for best results).");
            {
                const auto pace = pacing::snapshot();
                if (pace.count >= 5) {
                    gap(4);
                    ImGui::Separator();
                    section_label("Live frame pacing");
                    const auto &col = pace.grade == pacing::Snapshot::Grade::Smooth ? C::OkText
                                    : pace.grade == pacing::Snapshot::Grade::Fair   ? C::Warn
                                    : pace.grade == pacing::Snapshot::Grade::Choppy ? C::ErrText
                                                                                    : C::Muted;
                    char p1[32]{}, p2[32]{}, p3[32]{}, p4[32]{};
                    std::snprintf(p1, sizeof(p1), "%.2f ms", double(pace.avg_ms));
                    std::snprintf(p2, sizeof(p2), "%.1f FPS", double(pace.low_1pct_fps));
                    std::snprintf(p3, sizeof(p3), "%.2f ms", double(pace.jitter_ms));
                    std::snprintf(p4, sizeof(p4), "%u", pace.stutters);
                    stat_box_grid({{"Avg frame", p1}, {"1% low", p2}, {"Jitter", p3}, {"Stutters", p4}});
                    ImGui::PushStyleColor(ImGuiCol_PlotLines, col);
                    char overlay_lbl[64]{};
                    std::snprintf(overlay_lbl, sizeof(overlay_lbl), "%s  (max %.1f ms)",
                                  pacing::grade_name(pace.grade), double(pace.max_ms));
                    ImGui::PlotLines("##fg_pace_plot", pace.history_ms.data(), int(pace.count), 0, overlay_lbl,
                                     0.0f, std::max(33.3f, pace.max_ms * 1.15f),
                                     ImVec2(ImGui::GetContentRegionAvail().x, 48.0f * s));
                    ImGui::PopStyleColor();
                    if (ImGui::SmallButton("Reset pacing##fg"))
                        pacing::reset();
                }
            }
        });
        break;
    }

    // =========================================================================
    case NeuralRendering: {
        ImGui::BeginDisabled(status.conflict);
        card("##xiv_nr_core", "Neural Rendering core", [&] {
            two_columns("##nr_core_header",
                [&] {
                    changed |= toggle("Enable Neural Rendering", &settings.nr.enabled,
                                      "Runs NR over the game scene after native DLSS, before HUD and ReShade effects.");
                },
                [&] {
                    section_label("Live view");
                    int vm = std::clamp(int(settings.nr.view_mode), 0, 3);
                    const char *vmtip = "Live diagnostic view (resets to NR on launch; instant, no model reset).";
                    if (segmented("##nrview", {{"NR", "", true, vmtip}, {"Raw", "", true, vmtip},
                                               {"Motion", "", true, vmtip}, {"Depth", "", true, vmtip}},
                                  vm)) {
                        settings.nr.view_mode = static_cast<NrViewMode>(vm);
                        changed = true;
                    }
                });
            two_columns("##nr_core_cols",
                [&] {
                    changed |= nr_shortcut(settings, runtime);
                    changed |= toggle("PreSR: generate NR before DLSS, apply after",
                                      &settings.nr.generate_before_sr_apply_after,
                                      "Runs NR asynchronously on D3D12 at input resolution while D3D11 runs DLSS Super "
                                      "Resolution, overlapping GPU latency and transferring the matched edit with "
                                      "depth-aware upsampling.");
                    section_label("Temporal Edit Cache");
                    int cache = std::clamp(int(settings.nr.edit_cadence) - 1, 0, 3);
                    const char *ctip = "Skips heavy neural model evaluation on intermediate frames and reprojects the "
                                       "cached NR edit using native motion vectors with depth/luminance disocclusion "
                                       "rejection. Cuts NR GPU cost by 50-75%.";
                    if (segmented("##editcache", {{"Off", "every frame", true, ctip}, {"2X", "every 2nd", true, ctip},
                                                  {"3X", "every 3rd", true, ctip}, {"4X", "every 4th", true, ctip}},
                                  cache)) {
                        settings.nr.edit_cadence = unsigned(cache + 1);
                        changed = true;
                    }
                    changed |= toggle("Post-SR temporal residual filter", &settings.nr.post_sr_temporal_filter,
                                      "Off (recommended) applies Post-SR NR directly without double-accumulating over "
                                      "the model's own temporal history. Enable for multi-scale temporal stabilization "
                                      "of broad lighting and fine detail.");
                    changed |= toggle("Keep faces (twin-pass face protection)", &settings.nr.keep_faces,
                                      "Runs a twin Pass 1 with character masking to recover NVIDIA's face mask, "
                                      "preserving scene lighting on faces while stripping high-frequency face noise "
                                      "across all passes. Adds one extra Pass 1 GPU evaluation.");
                },
                [&] {
                    changed |= slider_f("Temporal residual history", &settings.nr.residual_history, 0, .95f, "%.2f",
                                        "Stabilizes PreSR residual edits (and Post-SR when the filter above is enabled) "
                                        "using motion, depth and clean-scene history.");
                    const char *match_names[]{"Off", "Subtle", "Balanced", "Strong"};
                    int match_mode = std::clamp(int(settings.nr.match_game_tones), 0, 3);
                    if (combo_row("Match game tones", &match_mode, match_names, IM_ARRAYSIZE(match_names),
                                  "Preserves the game's global scene exposure while keeping NR's local lighting "
                                  "and micro-detail.")) {
                        settings.nr.match_game_tones = static_cast<NrMatchTones>(match_mode);
                        changed = true;
                    }
                    changed |= slider_f("RCAS sharpening", &settings.nr.rcas_sharpening, 0.0f, 1.0f,
                                        settings.nr.rcas_sharpening <= 0.001f ? "Off" : "%.2f",
                                        "Contrast-adaptive sharpening applied right after NR in the same pipeline "
                                        "with anti-ringing clamping.");
                    section_label("VRAM buffering");
                    int vram_mode = std::clamp(int(settings.nr.vram_buffering), 0, 2);
                    const char *vram_tip = "Full uses double-buffered transfer surfaces for maximum throughput. "
                                           "Reduced halves transfer VRAM (single-buffered). Minimal also disables "
                                           "Post-SR temporal history to save extra VRAM on 8-10 GB cards.";
                    if (segmented("##nrvram", {{"Full", "", true, vram_tip}, {"Reduced", "", true, vram_tip},
                                               {"Minimal", "", true, vram_tip}},
                                  vram_mode)) {
                        settings.nr.vram_buffering = static_cast<NrVramBuffering>(vram_mode);
                        changed = true;
                    }
                    float nr_percent = settings.nr.model_scale * 100;
                    if (slider_f("NR model resolution", &nr_percent, 25, 200, "%.0f%%",
                                 "Lower values reduce NR cost. Hold Ctrl and click to enter an exact percentage.")) {
                        settings.nr.model_scale = nr_percent / 100;
                        changed = true;
                    }
                    changed |= toggle("Pause NR while game is unfocused", &settings.nr.pause_on_focus_loss);
                });
            ImGui::Separator();
            status_line(overlay_ui::steady_nr_status(rendering_status::nr(nr_status, settings.nr.enabled),
                                                     settings.nr.edit_cadence),
                        settings.nr.enabled && nr_status.active);
            if (!nr_status.active_runtime.empty()) {
                char buf[160]{};
                std::snprintf(buf, sizeof(buf), "Loaded: %s  |  Model: %u x %u  |  Passes: %u",
                              nr_status.active_runtime.c_str(), nr_status.width, nr_status.height, nr_status.passes);
                muted(buf);
            }
            if (nr_status.gpu_timing_valid) {
                const ImVec4 lat_col = nr_status.effective_ms <= 3.0f ? C::OkText
                                     : nr_status.effective_ms <= 7.0f ? C::Warn
                                                                      : C::Err;
                char buf[192]{};
                if (settings.nr.edit_cadence > 1)
                    std::snprintf(buf, sizeof(buf),
                                  "Added NR render latency: +%.2f ms/frame avg (model: %.2f ms GPU, Edit Cache %ux, "
                                  "CPU: %.2f ms)",
                                  nr_status.effective_ms, nr_status.gpu_ms, settings.nr.edit_cadence, nr_status.cpu_ms);
                else
                    std::snprintf(buf, sizeof(buf), "Added NR render latency: +%.2f ms GPU (CPU: %.2f ms)",
                                  nr_status.gpu_ms, nr_status.cpu_ms);
                live_text("##nr_latency", buf, lat_col);
                tooltip("Measured on the private D3D12 NR queue via GPU timestamp queries (zero-stall readback). "
                        "Reflects live pass count, model resolution, foveation, and Temporal Edit Cache.");
            } else if (nr_status.active) {
                char buf[96]{};
                std::snprintf(buf, sizeof(buf), "Added NR render latency: measuring GPU time... (CPU: %.2f ms)",
                              nr_status.cpu_ms);
                live_text("##nr_latency", buf, C::Muted);
            }
            if (nr_status.cached_frames || settings.nr.edit_cadence > 1) {
                char buf[128]{};
                std::snprintf(buf, sizeof(buf), "Edit Cache: %llu reprojected frames (%llu full NR evals)",
                              static_cast<unsigned long long>(nr_status.cached_frames),
                              static_cast<unsigned long long>(nr_status.evaluations));
                live_text("##nr_cache", buf, C::Muted);
            }
            if (nr_status.presr_storage_bytes) {
                char buf[64]{};
                std::snprintf(buf, sizeof(buf), "PreSR private images: %.1f MiB",
                              double(nr_status.presr_storage_bytes) / (1024 * 1024));
                muted(buf);
            }
            if (nr_status.failed)
                draw_issue_callout("Neural Rendering", nr_status.failure_category, nr_status.message,
                                   nr_status.failure_remediation, nr_status.retry_attempts, nr_status.max_retries,
                                   nr_status.retries_exhausted, "Retry NR", &native_nr::retry);
        });

        card("##xiv_nr_tune", "Pass tuning, strength & optimization", [&] {
            auto &n = settings.nr;
            static int pass_tab = 0;
            two_columns("##nr_tune_cols",
                [&] {
                    unsigned passes = n.passes;
                    if (stepper("NR passes", passes, 1, 8,
                                "Each pass has independent temporal history and uses additional GPU work and model "
                                "memory. Start with two passes at a reduced model resolution.")) {
                        n.passes = passes;
                        changed = true;
                    }
                    ImGui::BeginDisabled(n.passes < 2);
                    changed |= slider_f("Multipass feedback", &n.feedback, 0, 1, "%.3f",
                                        "How much of the previous pass reaches the next. 1 uses the full result; 0 runs "
                                        "each pass from the clean image. No frames are skipped.");
                    ImGui::EndDisabled();
                    pass_tab = std::clamp(pass_tab, 0, int(n.passes) - 1);
                    if (n.passes > 1) {
                        std::vector<Seg> tabs;
                        for (unsigned i = 0; i < n.passes; ++i)
                            tabs.push_back({"Pass " + std::to_string(i + 1), "", true, nullptr});
                        segmented("##passtabs", tabs, pass_tab);
                    } else {
                        section_label("Pass 1");
                    }
                    ImGui::PushID(pass_tab);
                    if (!pass_tab) {
                        changed |= nr_profile(n.profile);
                    } else {
                        auto &pass = n.later_passes[size_t(pass_tab - 1)];
                        if (toggle("Inherit pass 1", &pass.inherit)) {
                            if (!pass.inherit) {
                                pass.profile = n.profile;
                                pass.profile.tone = 0;
                            }
                            changed = true;
                        }
                        ImGui::BeginDisabled(pass.inherit);
                        if (pass.inherit) {
                            auto inherited = nr_pass_profile(n, unsigned(pass_tab));
                            nr_profile(inherited);
                        } else {
                            changed |= nr_profile(pass.profile);
                        }
                        ImGui::EndDisabled();
                    }
                    if (ImGui::SmallButton("Reset pass")) {
                        if (!pass_tab)
                            n.profile = {};
                        else
                            n.later_passes[size_t(pass_tab - 1)] = {};
                        changed = true;
                    }
                    ImGui::PopID();
                },
                [&] {
                    inset("##nr_strength", [&] {
                        section_label("Effect strength and color");
                        changed |= toggle("Show NR effect", &n.apply_model,
                                          "Hide the correction for comparison. The model continues running; disable NR "
                                          "to stop its GPU cost.");
                        changed |= slider_f("Detail strength", &n.detail_strength, 0, 2, "%.2f");
                        changed |= slider_f("Color strength", &n.colour_strength, 0, 4, "%.2f",
                                            "Scales the color component of the NR correction. 0 retains the source "
                                            "chroma; 1 applies the full correction.");
                        changed |= toggle("Separate skin and environment", &n.separate_skin,
                                          "Approximate color-based skin selection. Warm materials can also be selected.");
                        ImGui::BeginDisabled(!n.separate_skin);
                        changed |= toggle("Allow skin color changes", &n.skin_colour);
                        two_columns("##skin_env",
                                    [&] {
                                        changed |= slider_f("Skin detail", &n.skin_detail, 0, 1, "%.2f");
                                        changed |= slider_f("Environment detail", &n.environment_detail, 0, 1, "%.2f");
                                    },
                                    [&] {
                                        changed |= slider_f("Skin color", &n.skin_colour_strength, 0, 1, "%.2f");
                                        changed |= slider_f("Environment color", &n.environment_colour, 0, 1, "%.2f");
                                    });
                        ImGui::EndDisabled();
                        if (ImGui::SmallButton("Reset effect strength")) {
                            n.apply_model = true;
                            n.detail_strength = n.colour_strength = 1;
                            n.separate_skin = false;
                            n.skin_colour = true;
                            n.skin_detail = n.skin_colour_strength = n.environment_detail = n.environment_colour = 1;
                            changed = true;
                        }
                    });
                    gap(4);
                    changed |= toggle("Foveated NR / peripheral compression", &n.foveated,
                                      "Preserves central pixel density while reducing the NR grid at the edges. Color, "
                                      "depth, motion and residual composition use the same transform. The original DLSS "
                                      "image remains intact.");
                    if (n.foveated) {
                        if (slider_f("Central region", &n.central_fraction, .1f, .95f, "%.2f")) {
                            n.work_fraction = std::max({n.work_fraction, 0.25f, n.central_fraction + .01f});
                            changed = true;
                        }
                        const float min_work = std::max(0.25f, n.central_fraction + .01f);
                        changed |= slider_f("Peripheral work fraction", &n.work_fraction, min_work, 1.f,
                                            "%.2f");
                        char buf[64]{};
                        std::snprintf(buf, sizeof(buf), "NR grid: %.1f%% of uniform pixels",
                                      double(n.work_fraction * n.work_fraction * 100));
                        muted(buf);
                    }
                    section_label("NR bottleneck interval");
                    const char *btip = "1 computes every frame. 2 to 4 set the maximum refresh interval. On the verified "
                                       "310.9.16 runtime, each pass recomputes while coarse features are changing.";
                    tooltip(btip);
                    int interval = std::clamp(int(n.bottleneck_interval), 1, 4) - 1;
                    if (segmented("##bottleneck", {{"1", "", true, btip}, {"2", "", true, btip}, {"3", "", true, btip},
                                                   {"4", "", true, btip}}, interval)) {
                        n.bottleneck_interval = unsigned(interval + 1);
                        changed = true;
                    }
                    changed |= toggle("Reuse first NR pass only", &n.first_pass_reuse_only);
                    if (n.bottleneck_interval > 1) {
                        char buf[96]{};
                        std::snprintf(buf, sizeof(buf), "NR bottlenecks: %llu computed, %llu reused",
                                      static_cast<unsigned long long>(nr_status.bottleneck_computed),
                                      static_cast<unsigned long long>(nr_status.bottleneck_reused));
                        muted(buf);
                        if (nr_status.reuse_disabled)
                            muted("Using full computation for unverified bottleneck bindings or an unexpected kernel "
                                  "sequence.");
                        else if (!nr_status.bottleneck_computed)
                            muted("Waiting for a verified bottleneck; unsupported models keep full computation.");
                    }
                });
            ImGui::Separator();
            {
                auto &ft = n.fine_tune;
                const NrFineTuneSettings dft{};
                unsigned edited = 0;
                const auto diff = [](float a, float b) { return std::abs(a - b) > 1e-4f; };
                edited += diff(ft.edit_strength, dft.edit_strength);
                edited += diff(ft.brightening, dft.brightening);
                edited += diff(ft.darkening, dft.darkening);
                edited += diff(ft.max_brightening, dft.max_brightening);
                edited += diff(ft.max_darkening, dft.max_darkening);
                edited += diff(ft.shadows, dft.shadows);
                edited += diff(ft.midtones, dft.midtones);
                edited += diff(ft.highlights, dft.highlights);
                edited += diff(ft.color_change, dft.color_change);
                edited += diff(ft.hue_shift, dft.hue_shift);
                edited += diff(ft.max_color_change, dft.max_color_change);
                edited += diff(ft.halo_removal, dft.halo_removal);
                edited += diff(ft.dark_halos, dft.dark_halos);
                edited += diff(ft.texture, dft.texture);
                edited += diff(ft.clarity, dft.clarity);
                edited += diff(ft.large_scale_tone, dft.large_scale_tone);
                char title[64]{};
                if (edited)
                    std::snprintf(title, sizeof(title), "Fine-tune (%u edited)", edited);
                else
                    std::snprintf(title, sizeof(title), "Fine-tune");
                changed |= toggle(title, &ft.enabled,
                                  "Per-band, tonal-range, color/hue, and halo fine-tuning applied to the NR edit "
                                  "in OkLab space (zero extra passes; live while dragging).");
                if (ft.enabled) {
                    two_columns(
                        "##nr_fine_tune_cols",
                        [&] {
                            section_label("Strength & luminance limits");
                            changed |= slider_f("Edit strength", &ft.edit_strength, 0.f, 2.f, "%.2f");
                            changed |= slider_f("Brightening", &ft.brightening, 0.f, 2.f, "%.2f",
                                                "Scales positive luminance edits (brightening).");
                            changed |= slider_f("Darkening", &ft.darkening, 0.f, 2.f, "%.2f",
                                                "Scales negative luminance edits (darkening).");
                            changed |= slider_f("Max brightening", &ft.max_brightening, 0.f, 1.f,
                                                ft.max_brightening <= 0.f ? "Unlimited" : "%.2f",
                                                "Caps maximum positive luminance delta (0 = unlimited).");
                            changed |= slider_f("Max darkening", &ft.max_darkening, 0.f, 1.f,
                                                ft.max_darkening <= 0.f ? "Unlimited" : "%.2f",
                                                "Caps maximum negative luminance delta (0 = unlimited).");
                            gap(4);
                            section_label("Tonal range");
                            changed |= slider_f("Shadows", &ft.shadows, 0.f, 2.f, "%.2f",
                                                "Scales NR edits in dark/shadow areas.");
                            changed |= slider_f("Midtones", &ft.midtones, 0.f, 2.f, "%.2f",
                                                "Scales NR edits in midtone areas.");
                            changed |= slider_f("Highlights", &ft.highlights, 0.f, 2.f, "%.2f",
                                                "Scales NR edits in bright highlight areas.");
                        },
                        [&] {
                            section_label("Color & hue");
                            changed |= slider_f("Color change", &ft.color_change, 0.f, 2.f, "%.2f",
                                                "Scales overall chroma/saturation change from NR.");
                            changed |= slider_f("Hue shift", &ft.hue_shift, 0.f, 2.f, "%.2f",
                                                "Scales hue rotation independently of saturation (0 preserves original hue).");
                            changed |= slider_f("Max color change", &ft.max_color_change, 0.f, 1.f,
                                                ft.max_color_change <= 0.f ? "Unlimited" : "%.2f",
                                                "Caps maximum chroma shift in OkLab (0 = unlimited).");
                            gap(4);
                            section_label("Halos & spatial frequency");
                            changed |= slider_f("Halo removal", &ft.halo_removal, 0.f, 1.f, "%.2f",
                                                "Suppresses bright overshoot halos along high-contrast edges.");
                            changed |= slider_f("Dark halos", &ft.dark_halos, 0.f, 1.f, "%.2f",
                                                "Suppresses dark undershoot halos along high-contrast edges.");
                            changed |= slider_f("Texture", &ft.texture, 0.f, 2.f, "%.2f",
                                                "Scales fine high-frequency detail edits.");
                            changed |= slider_f("Clarity", &ft.clarity, 0.f, 2.f, "%.2f",
                                                "Scales medium-frequency local contrast edits.");
                            changed |= slider_f("Large-scale tone", &ft.large_scale_tone, 0.f, 2.f, "%.2f",
                                                "Scales broad low-frequency lighting/tone shifts.");
                        });
                    if (ImGui::SmallButton("Reset fine-tune")) {
                        ft = {};
                        ft.enabled = true;
                        changed = true;
                    }
                }
            }
            ImGui::Separator();
            muted("Tuning applies while dragging. Changing pass count or resolution reloads NR after settling.");
        });

        card("##xiv_nr_prof", "NR Presets", [&] {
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
            section_label("Active preset");
            ImGui::SetNextItemWidth(std::min(320.0f * g.s, ImGui::GetContentRegionAvail().x));
            if (ImGui::BeginCombo("##nrpreset_combo", selected.empty() ? "(none)" : selected.c_str())) {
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
            same_line_if_fits(button_width("Load"));
            if (button_primary("Load") && !selected.empty()) {
                std::string error;
                if (load_nr_preset(selected, settings.nr, error)) {
                    changed = true;
                    preset_msg = "Loaded \"" + selected + "\".";
                } else {
                    preset_msg = error;
                }
            }
            same_line_if_fits(button_width("Delete"));
            ImGui::BeginDisabled(selected.empty() || selected_builtin);
            if (button_outline("Delete")) {
                std::string error;
                if (delete_nr_preset(selected, error)) {
                    preset_msg = "Deleted \"" + selected + "\".";
                    refresh();
                } else {
                    preset_msg = error;
                }
            }
            ImGui::EndDisabled();
            same_line_if_fits(button_width("Restore defaults"));
            if (button_outline("Restore defaults")) {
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
            gap(4);
            section_label("Save current as named preset");
            ImGui::SetNextItemWidth(std::min(260.0f * g.s, ImGui::GetContentRegionAvail().x));
            ImGui::InputTextWithHint("##nr_preset_name", "New preset name...", preset_name, sizeof(preset_name));
            same_line_if_fits(button_width("Save preset"));
            if (button_outline("Save preset")) {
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
            same_line_if_fits(button_width("Refresh"));
            if (button_outline("Refresh"))
                refresh();
            if (!preset_msg.empty())
                colored_wrapped(g.t.accent_text, preset_msg);
            muted("Built-in presets are read-only. User presets (including legacy NR-1..NR-8) live in XIVRender/profiles/.");
        });
        ImGui::EndDisabled();
        break;
    }

    // =========================================================================
    case Hdr: {
        two_columns("##hdr_cols",
            [&] {
                card("##xiv_hdr_out", "RenoDX scene HDR output", [&] {
                    if (toggle("Enable scene HDR", &settings.hdr.enabled,
                               "Uses the game's original extended scene lighting through RenoDX FFXIV shaders. Saves an "
                               "SDR-compatible layer for existing ReShade effects. Enable Windows HDR before launching.")) {
                        if (settings.hdr.enabled) {
                            settings.dlss.hdr_input = true;
                            settings.nr.hdr_input = true;
                        }
                        changed = true;
                    }
                    changed |= toggle("Use display HDR format and peak brightness", &settings.hdr.automatic_display,
                                      "Follows the monitor containing the game window. Links above 10 bpc use 16-bit "
                                      "scRGB when the frame generation provider supports it.");
                    if (settings.hdr.automatic_display) {
                        // Information, not a health state: neutral text (as in Classic), so it
                        // doesn't look like a status line in the accent or the healthy green.
                        colored_wrapped(C::Soft, hdr::display_status());
                    } else {
                        section_label("HDR output");
                        const char *otip = "Applies at the next presentation boundary. 16-bit scRGB supports ordinary "
                                           "presentation and FSR FG. DLSS-G and XeFG require 10-bit HDR10/PQ.";
                        int output = settings.hdr.output == HdrOutput::ScRgb16Float ? 1 : 0;
                        if (segmented("##hdrout", {{"HDR10 / 10-bit PQ", "", true, otip},
                                                   {"16-bit floating point / scRGB", "", true, otip}}, output)) {
                            settings.hdr.output = output ? HdrOutput::ScRgb16Float : HdrOutput::Pq10;
                            changed = true;
                        }
                    }
                    live_text("##hdr_status", hdr::status(), C::Muted, 0.86f);
                    if (issues.hdr)
                        draw_issue_callout("HDR", hdr_health.category, hdr_health.detail, hdr_health.remediation,
                                           0, 0, true, "Retry HDR", &hdr::retry);
                    if (lightwarden::hdr_deferred() || hdr::external_passthrough())
                        colored_wrapped(C::Ok, lightwarden::present()
                                                   ? "Lightwarden's HDR swapchain is active; XIVRender passes it "
                                                     "through untouched (including for Frame Generation). Disable "
                                                     "Lightwarden HDR to use XIVRender HDR instead."
                                                   : "An external HDR swapchain is active; XIVRender passes it "
                                                     "through untouched to avoid double tone mapping.");
                    else if (hdr::display_settings(settings).enabled != hdr::active())
                        colored_wrapped(C::WarnText, "Output change is pending. If it cannot be applied, the previous "
                                                     "output is retained.");
                });
                card("##xiv_hdr_video", "Pre-rendered videos", [&] {
                    changed |= toggle("Video AutoHDR", &settings.hdr.video_boost,
                                      "Turns the game's pre-rendered videos into HDR with the PumboAutoHDR curve. Menus "
                                      "and gameplay are not changed.");
                    static const float d_video_peak = 600;
                    // Goes up to the HDR peak in use. A saved value above that stays until it is edited.
                    const float video_max = std::max(301.f, hdr::display_settings(settings).peak_nits);
                    float video_peak = std::min(settings.hdr.video_peak_nits, video_max);
                    if (slider_f("Video peak brightness", &video_peak, 300, video_max, "%.0f nits",
                                 "Brightness of the brightest parts of a video, up to your HDR peak brightness.",
                                 &d_video_peak)) {
                        settings.hdr.video_peak_nits = video_peak;
                        changed = true;
                    }
                    live_text("##video_status", !settings.hdr.video_boost ? std::string("Off")
                                                : !hdr::active() ? std::string("Needs HDR output")
                                                                 : hdr::video::status(), C::Muted, 0.86f);
                });
                card("##xiv_hdr_ss", "HDR screenshots", [&] {
                    changed |= toggle("HDR copy of ReShade screenshots", &settings.hdr.screenshot_enabled,
                                      "Use ReShade's configured screenshot key. Saves an additional -HDR.png in ReShade's "
                                      "screenshot folder, including effects and UI.");
                    section_label("HDR screenshot color profile");
                    int profile = int(settings.hdr.screenshot_profile);
                    if (segmented("##ssprof", {{"Standard PQ (cICP)", "", true, nullptr},
                                               {"ICC PQ compatibility", "", true, nullptr}}, profile)) {
                        settings.hdr.screenshot_profile = ScreenshotProfile(profile);
                        changed = true;
                    }
                    live_text("##ss_status", screenshots::status(), C::Muted);
                });
            },
            [&] {
                card("##xiv_hdr_cal", "Tone & color calibration", [&] {
                    static const float d_paper = 203, d_black = 0, d_one = 1, d_zero = 0;
                    // Reset goes to the display's reported peak (1000 nits if it reports none).
                    const float d_peak = overlay_ui::default_peak(settings);
                    if (!settings.hdr.automatic_display) {
                        float lo = std::max(203.f, std::max(settings.hdr.paper_white_nits, settings.hdr.ui_white_nits));
                        changed |= slider_f("Peak brightness", &settings.hdr.peak_nits, lo, 4000, "%.0f nits",
                                            "Sets the output range for scene highlights above paper white.", &d_peak);
                    }
                    changed |= slider_f("Paper white", &settings.hdr.paper_white_nits, 48,
                                        std::min(1000.f, settings.hdr.peak_nits), "%.0f nits",
                                        "Sets 3D scene diffuse white brightness. Default is 203 nits.", &d_paper);
                    changed |= slider_f("UI brightness", &settings.hdr.ui_white_nits, 48,
                                        std::min(1000.f, settings.hdr.peak_nits), "%.0f nits",
                                        "Sets UI and HUD brightness independently of scene Paper white. Set lower than "
                                        "Paper white for comfortable HUD brightness without dimming the 3D world.",
                                        &d_paper);
                    changed |= slider_f("Black level", &settings.hdr.black_nits, 0, 1, "%.3f nits", nullptr, &d_black);
                    changed |= slider_f("HDR saturation", &settings.hdr.saturation, 0, 2, "%.2f", nullptr, &d_one);
                    changed |= slider_f("HDR vibrance", &settings.hdr.vibrance, -1, 1, "%.2f", nullptr, &d_zero);
                    changed |= slider_f("HDR contrast", &settings.hdr.contrast, .5f, 1.5f, "%.2f", nullptr, &d_one);
                    ImGui::Separator();
                    changed |= slider_f("Bloom blur radius", &settings.hdr.bloom_radius, 0.0f, 1.0f, "%.2f",
                                        "Controls FFXIV's bloom blur radius (RenoDX BloomPass1/2). 0 eliminates bloom "
                                        "blur; 1 keeps vanilla bloom. Applies live in HDR and SDR.",
                                        &d_one);
                    changed |= slider_f("Vignette strength", &settings.hdr.vignette_strength, 0.0f, 1.0f, "%.2f",
                                        "Controls FFXIV's screen-edge vignette strength (RenoDX Vignette). 0 disables "
                                        "vignette; 1 keeps vanilla strength. Applies live in HDR and SDR.",
                                        &d_one);
                    ImGui::Separator();
                    changed |= toggle("RenoDX FFXIV scene grade", &settings.hdr.renodx_grade);
                    changed |= toggle("Preserve HDR highlights through ReShade", &settings.hdr.preserve_reshade_highlights,
                                      "ReShade effects receive bounded SDR. Their measured color edits are carried onto "
                                      "retained HDR scene highlights.");
                    changed |= toggle("Use scene HDR range for NR", &settings.nr.hdr_input,
                                      "Offers the extended scene range to NR through a bounded reversible proxy. Applies "
                                      "live and resets NR history.");
                    muted("HDR DLSS uses the native model with linear scene input and separate history.");
                });
            });
        break;
    }

    // =========================================================================
    case ReShadeProfiles: {
        card("##xiv_rs_depth", "ReShade depth & guides", [&] {
            changed |= toggle(lightwarden::present() ? "Automatic ReShade depth (Deferred to Lightwarden)" : "Automatic ReShade depth",
                              &settings.reshade.automatic_depth, nullptr,
                              "Use the active game depth region automatically. Existing manual depth transforms are retained.");
            changed |= toggle("Automatic RTGI DLSS scale", &settings.reshade.automatic_rtgi_scale, nullptr,
                              "Synchronizes RTGI and shared guides to the measured fixed DLSS ratio. Native DRS uses a "
                              "stable output-sized RTGI grid with automatic depth.");
            if (toggle("Native ReShade guides", &settings.reshade.native_guides, nullptr,
                       "Requires native game DLSS. Enable XIVRender_Guides before effects that consume its guides.")) {
                if (settings.reshade.native_guides)
                    settings.reshade.automatic_depth = true;
                changed = true;
            }
        });

        card("##xiv_profiles", "Whole-settings profiles", [&] {
            static int full_slot = 0;
            section_label("Slot");
            slot_combo("##fullslot", &full_slot, "Load profile", "Save profile");
            same_line_if_fits(button_width("Load profile"));
            if (button_primary("Load profile")) {
                std::string error;
                if (load_full_slot(unsigned(full_slot + 1), settings, error))
                    changed = true;
                else
                    save_message = error;
            }
            tooltip("Applies every XIVRender setting, including the NR shortcut. Save settings to use this profile at "
                    "startup.");
            same_line_if_fits(button_width("Save profile"));
            if (button_outline("Save profile")) {
                std::string error;
                save_message = save_full_slot(unsigned(full_slot + 1), settings, error) ? "Settings profile saved." : error;
            }
            muted("Applies every XIVRender setting, including the NR shortcut. Save settings to use this profile at "
                  "startup.");
        });
        break;
    }

    // =========================================================================
    case Diagnostics: {
        card("##xiv_diag", "Runtime & pipeline diagnostics", [&] {
            const std::string state = "State: " + status.phase;
            if (status.conflict)
                badge(state, C::ErrBg, C::ErrText, C::ErrBorder);
            else if (status.native_dlss_hooks)
                badge_on(state);
            else
                badge_off(state);
            ImGui::SameLine();
            if (status.native_dlss_hooks) badge_soft("DLSS hooks: Ready"); else badge_off("DLSS hooks: Not active");
            ImGui::SameLine();
            if (status.native_quality) badge_soft("Live quality: Ready"); else badge_off("Live quality: Not active");
            gap(2);
            stat_box_grid({{"DLSS evaluations", std::to_string(status.evaluations)},
                           {"Creates", std::to_string(status.creates)},
                           {"Failures", std::to_string(status.failures)},
                           {"Presents", std::to_string(status.real_presents)}});
            gap(2);
            if (ImGui::BeginTable("##diag_kv", 2, ImGuiTableFlags_SizingFixedFit)) {
                // At least as wide as the longest label, so wider fonts aren't cut off.
                const float key_w = std::max(150.0f * s, ImGui::CalcTextSize("Preview effects").x + 4.0f * s);
                ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, key_w);
                ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch);
                auto row = [](const char *k, const std::string &v) {
                    ImGui::TableNextColumn();
                    section_label(k);
                    ImGui::TableNextColumn();
                    live_text(k, v, C::Text);
                };
                char buf[160]{};
                std::snprintf(buf, sizeof(buf), "%llu evals, %llu applied, %llu skipped, %llu failures",
                              static_cast<unsigned long long>(nr_status.evaluations),
                              static_cast<unsigned long long>(nr_status.applied),
                              static_cast<unsigned long long>(nr_status.skipped),
                              static_cast<unsigned long long>(nr_status.failures));
                row("NR", buf);
                if (!nr_status.precision.empty())
                    row("NR kernels", nr_status.precision);
                if (status.evaluated_resolution) {
                    std::snprintf(buf, sizeof(buf), "%s  |  Allocation: %u x %u", status.resolution_source.c_str(),
                                  status.input_allocation_width, status.input_allocation_height);
                    row("Input source", buf);
                }
                row("Preview effects", preview::effects::status());
                row("DLSS runtime", local_dlss::status());
                row("FG recording", fg::diagnostics::enabled() ? fg::diagnostics::path() : std::string("Disabled"));
                if (!status.runtime.empty())
                    row("Runtime bundle", status.runtime);
                if (!status.signatures.empty())
                    row("Signatures", status.signatures);
                ImGui::EndTable();
            }
            if (fg::diagnostics::error()) {
                char buf[64]{};
                std::snprintf(buf, sizeof(buf), "FG log write error: %u", fg::diagnostics::error());
                colored_wrapped(C::ErrText, buf);
            }
        });
        card("##xiv_pacing_diag", "Frame pacing statistics", [&] {
            const auto pace = pacing::snapshot();
            const std::string grade = std::string("Pacing: ") + pacing::grade_name(pace.grade);
            if (pace.grade == pacing::Snapshot::Grade::Smooth)
                badge_on(grade);
            else if (pace.grade == pacing::Snapshot::Grade::Fair)
                badge(grade, C::WarnBg, C::WarnText, C::WarnBorder);
            else if (pace.grade == pacing::Snapshot::Grade::Choppy)
                badge(grade, C::ErrBg, C::ErrText, C::ErrBorder);
            else
                badge_off(grade);
            same_line_if_fits(button_width("Reset stats"));
            if (button_outline("Reset stats"))
                pacing::reset();
            if (pace.count < 5) {
                muted("Collecting real-frame timing samples...");
            } else {
                char a[32]{}, b[32]{}, c[32]{}, d[32]{};
                std::snprintf(a, sizeof(a), "%.2f ms (%.1f)", double(pace.avg_ms), double(pace.avg_fps));
                std::snprintf(b, sizeof(b), "%.1f FPS", double(pace.low_1pct_fps));
                std::snprintf(c, sizeof(c), "%.2f ms", double(pace.jitter_ms));
                std::snprintf(d, sizeof(d), "%.2f ms (%u)", double(pace.max_ms), pace.stutters);
                stat_box_grid({{"Avg (FPS)", a}, {"1% low", b}, {"Jitter", c}, {"Max (spikes)", d}});
                char sub[128]{};
                std::snprintf(sub, sizeof(sub), "P95: %.2f ms  |  P99: %.2f ms  |  Std dev: %.2f ms  |  Samples: %u",
                              double(pace.p95_ms), double(pace.p99_ms), double(pace.stddev_ms), pace.count);
                muted(sub);
                const auto &col = pace.grade == pacing::Snapshot::Grade::Smooth ? C::OkText
                                : pace.grade == pacing::Snapshot::Grade::Fair   ? C::Warn
                                : pace.grade == pacing::Snapshot::Grade::Choppy ? C::ErrText
                                                                                : C::Muted;
                ImGui::PushStyleColor(ImGuiCol_PlotLines, col);
                ImGui::PlotLines("##diag_pace_plot", pace.history_ms.data(), int(pace.count), 0,
                                 "Real-frame time (ms)", 0.0f, std::max(33.3f, pace.max_ms * 1.15f),
                                 ImVec2(ImGui::GetContentRegionAvail().x, 68.0f * s));
                ImGui::PopStyleColor();
            }
            muted("Measures real engine frames (not generated FG bursts). Loading screens and alt-tabs (>500 ms) are excluded.");
        });

        card("##xiv_sys_audit", "System & GPU driver recommendations", [&] {
            const auto &report = audit_report;
            if (report.warnings > 0) {
                char wb[48]{};
                std::snprintf(wb, sizeof(wb), "%u warning(s) - %s", report.warnings, report.vendor_name.c_str());
                badge(wb, C::WarnBg, C::WarnText, C::WarnBorder);
            } else {
                badge_on("All checks OK - " + report.vendor_name);
            }
            same_line_if_fits(button_width("Re-check"));
            if (button_outline("Re-check"))
                force_audit = true;
            gap(2);
            if (ImGui::BeginTable("##audit_kv", 2, ImGuiTableFlags_SizingFixedFit)) {
                const float key_w = std::max(180.0f * s, ImGui::CalcTextSize("NVIDIA Low Latency / Pre-rendered").x + 8.0f * s);
                ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, key_w);
                ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch);
                for (const auto &chk : report.checks) {
                    ImGui::TableNextColumn();
                    section_label(chk.name.c_str());
                    ImGui::TableNextColumn();
                    const auto &col = chk.severity == system_audit::Severity::Warn ? C::Warn
                                    : chk.severity == system_audit::Severity::Info ? C::Text
                                                                                   : C::OkText;
                    live_text((chk.name + "##val").c_str(), chk.value, col);
                    if (!chk.recommendation.empty())
                        muted(chk.recommendation.c_str());
                }
                ImGui::EndTable();
            }
            gap(3);
            section_label(("Recommended " + report.vendor_name + " driver settings (manual)").c_str());
            for (const auto &tip : report.driver_tips)
                muted(("- " + tip).c_str());
            muted("Read-only audit: XIVRender never modifies NVIDIA, AMD, or Intel driver profiles.");
        });

        card("##xiv_vram", "Memory & VRAM guard", [&] {
            changed |= toggle("Emergency VRAM mip cap (last resort)", &settings.vram_emergency_mip_cap,
                              "Strictly a last resort: only engages when DXGI local VRAM usage exceeds 96% of budget. "
                              "Drops mip 0 on newly loaded 2K/4K+ static compressed textures to prevent VRAM-paging lag spikes, "
                              "and disengages automatically once VRAM drops below 88%.");
            const auto vg = vram_guard::stats();
            if (vg.capped_textures > 0) {
                char buf[96]{};
                std::snprintf(buf, sizeof(buf), "Triggered: capped %llu textures (saved %.1f MB VRAM)%s",
                              static_cast<unsigned long long>(vg.capped_textures),
                              double(vg.saved_bytes) / (1024.0 * 1024.0),
                              vg.emergency_active ? " — currently active" : " — standby");
                muted(buf);
            } else {
                muted(vg.enabled
                          ? "Standby: inactive while VRAM stays within budget (engages only above 96% VRAM budget)."
                          : "Disabled: newly loaded textures are never mip-capped.");
            }
        });
        card("##xiv_log", "Logging", [&] {
            changed |= toggle("Enable logging", &settings.logging,
                              "Write XIVRender.log and detailed frame-generation logs. Takes effect immediately; use Save "
                              "settings to remember this choice.");
            muted("Writes XIVRender.log and detailed frame-generation logs. Takes effect immediately.");
        });
        break;
    }

    // =========================================================================
    case Appearance: {
        two_columns("##app_cols",
            [&] {
                card("##xiv_accent", "Accent color", [&] {
                    struct Preset { const char *name; unsigned rgb; };
                    static constexpr Preset presets[]{
                        {"NVIDIA green (default)", 0x76B900}, {"AMD red", 0xED1C24}, {"Intel blue", 0x0071C5},
                        {"Cyan", 0x22D3EE}, {"Teal", 0x14B8A6}, {"Purple", 0xA78BFA}, {"Pink", 0xF472B6},
                        {"Orange", 0xFB923C}, {"White", 0xE8ECE6}};
                    const int n = IM_ARRAYSIZE(presets);
                    const float w = ImGui::GetContentRegionAvail().x, gp = 7.0f * s;
                    const float sw = (w - gp * float(n - 1)) / float(n), sh = 36.0f * s;
                    auto *dl = ImGui::GetWindowDrawList();
                    const char *current = nullptr;
                    for (int i = 0; i < n; ++i) {
                        if (i)
                            ImGui::SameLine(0.0f, gp);
                        ImGui::PushID(i);
                        const ImVec2 p = ImGui::GetCursorScreenPos();
                        if (ImGui::InvisibleButton("##sw", ImVec2(sw, sh))) {
                            settings.ui_accent = presets[i].rgb;
                            changed = true;
                        }
                        tooltip(presets[i].name);
                        const bool sel = settings.ui_accent == presets[i].rgb;
                        if (sel)
                            current = presets[i].name;
                        dl->AddRectFilled(p, ImVec2(p.x + sw, p.y + sh), u32(hex4(presets[i].rgb)), 8.0f * s);
                        if (sel) {
                            dl->AddRect(p, ImVec2(p.x + sw, p.y + sh), u32(ImVec4(1, 1, 1, 1)), 8.0f * s, 0, 2.0f * s);
                            dl->AddRect(ImVec2(p.x + 3 * s, p.y + 3 * s), ImVec2(p.x + sw - 3 * s, p.y + sh - 3 * s),
                                        u32(C::Bg), 6.0f * s, 0, 1.5f * s);
                        } else {
                            dl->AddRect(p, ImVec2(p.x + sw, p.y + sh), u32(C::FrameBorder), 8.0f * s, 0, 1.0f);
                        }
                        ImGui::PopID();
                    }
                    char hexbuf[16]{};
                    std::snprintf(hexbuf, sizeof(hexbuf), "#%06X", settings.ui_accent & 0xFFFFFFu);
                    muted(current ? current : (std::string("Custom color ") + hexbuf).c_str());
                    ImGui::Separator();

                    // Custom color: hue circle + saturation and brightness sliders.
                    // HSV is kept between frames so the hue stays put for grays.
                    static unsigned synced = 0xFFFFFFFFu;
                    static float hue = 0.0f, sat = 1.0f, val = 1.0f;
                    if (synced != settings.ui_accent) {
                        const ImVec4 c = hex4(settings.ui_accent);
                        float h = 0, sv = 0, vv = 0;
                        ImGui::ColorConvertRGBtoHSV(c.x, c.y, c.z, h, sv, vv);
                        if (sv > 0.001f && vv > 0.001f)
                            hue = h;
                        sat = sv;
                        val = vv;
                        synced = settings.ui_accent;
                    }
                    bool hsv_changed = false;
                    const float ring_size = std::min(190.0f * s, w * 0.45f);
                    hsv_changed |= hue_ring("##hue", hue, g.t.accent, ring_size);
                    ImGui::SameLine(0.0f, 20.0f * s);
                    ImGui::BeginGroup();
                    {
                        const float gw = ImGui::GetContentRegionAvail().x;
                        ImGui::Dummy(ImVec2(gw, 0.0f));
                        float sat_pct = sat * 100.0f, val_pct = val * 100.0f;
                        if (slider_f("Saturation", &sat_pct, 0, 100, "%.0f%%")) {
                            sat = sat_pct / 100.0f;
                            hsv_changed = true;
                        }
                        if (slider_f("Brightness", &val_pct, 20, 100, "%.0f%%")) {
                            val = val_pct / 100.0f;
                            hsv_changed = true;
                        }
                        // Hex field.
                        static char hex_input[16]{};
                        static unsigned hex_shown = 0xFFFFFFFFu;
                        if (hex_shown != settings.ui_accent) {
                            std::snprintf(hex_input, sizeof(hex_input), "#%06X", settings.ui_accent & 0xFFFFFFu);
                            hex_shown = settings.ui_accent;
                        }
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextDisabled("Hex");
                        ImGui::SameLine();
                        ImGui::SetNextItemWidth(std::min(130.0f * s, gw * 0.6f));
                        if (ImGui::InputText("##hex", hex_input, sizeof(hex_input), ImGuiInputTextFlags_CharsUppercase)) {
                            const char *hx = hex_input[0] == '#' ? hex_input + 1 : hex_input;
                            if (std::strlen(hx) == 6 && std::strspn(hx, "0123456789ABCDEF") == 6) {
                                settings.ui_accent = unsigned(std::strtoul(hx, nullptr, 16)) & 0xFFFFFFu;
                                hex_shown = settings.ui_accent;
                                changed = true;
                            }
                        }
                        if (ImGui::Button("Reset to default")) {
                            settings.ui_accent = 0x76B900u;
                            changed = true;
                        }
                    }
                    ImGui::EndGroup();
                    if (hsv_changed) {
                        float rgb[3]{};
                        ImGui::ColorConvertHSVtoRGB(hue, sat, val, rgb[0], rgb[1], rgb[2]);
                        settings.ui_accent = to_hex(rgb);
                        synced = settings.ui_accent;
                        changed = true;
                    }
                    gap(2);
                    inset("##readability", [&] {
                        char buf[96]{};
                        std::snprintf(buf, sizeof(buf), "Text on accent: %s (%.1f:1 contrast)",
                                      luminance(g.t.on_accent) < 0.5f ? "black" : "white", double(g.t.on_contrast));
                        colored_wrapped(C::Text, buf);
                        muted("Picked automatically so labels on buttons stay readable with any color. Hover and "
                              "selected shades are worked out from your accent. Status lines and NR latency stay green when healthy, warnings amber and errors red.");
                    });
                });
            },
            [&] {
                card("##xiv_font", "Menu font", [&] {
                    int font_choice = settings.ui_font == 1 ? 1 : 0;
                    const char *ftip = "Inter is bundled with XIVRender. ReShade loads it through its editor font slot, "
                                       "so only XIVRender's tab (and ReShade's shader code editor) use it.";
                    if (segmented("##menufont", {{"ReShade default", "", true, ftip}, {"Inter", "", true, ftip}},
                                  font_choice)) {
                        settings.ui_font = unsigned(font_choice);
                        if (font_choice == 1)
                            request_inter(runtime);
                        changed = true;
                    }
                    if (settings.ui_font == 1) {
                        if (inter_file_size() <= 0)
                            colored_wrapped(C::ErrText, "Inter-Regular.ttf is missing from XIVRender\\fonts. Reinstall "
                                                        "XIVRender's files.");
                        else if (menu_font)
                            status_line("Using Inter.", true);
                        else if (!inter_requested(runtime)) {
                            // The choice can come from a settings profile or a copied XIVRender.ini.
                            colored_wrapped(C::WarnText, "ReShade isn't set up to load Inter yet.");
                            if (button_primary("Set up Inter"))
                                request_inter(runtime);
                            tooltip("Sets ReShade's editor font to Inter. Restart the game afterwards.");
                        } else {
                            colored_wrapped(C::WarnText, "Restart the game to load Inter. ReShade loads fonts at startup.");
                            muted(("ReShade has loaded: " + atlas_font_names()).c_str());
                        }
                    }
                    muted("Inter is bundled with XIVRender and only changes this tab. ReShade's other tabs keep their font.");
                });
                card("##xiv_preview_theme", "Preview", [&] {
                    static bool demo_on = true;
                    static int demo_seg = 1;
                    static float demo_slider = 203.0f;
                    toggle("Example switch", &demo_on);
                    segmented("##demo_seg", {{"Quality", "", true, nullptr}, {"Balanced", "", true, nullptr},
                                             {"Performance", "", true, nullptr}}, demo_seg);
                    slider_f("Example slider", &demo_slider, 48, 500, "%.0f nits");
                    badge_on("Receiving native DLSS frames");
                    ImGui::SameLine();
                    badge_soft("Preview DLSS ready");
                    button_primary("Primary");
                    ImGui::SameLine();
                    button_outline("Secondary");
                    ImGui::Separator();
                    section_label("Fixed status colors");
                    ImGui::TextColored(C::OkText, "Healthy");
                    ImGui::SameLine(0.0f, 20.0f * s);
                    ImGui::TextColored(C::WarnText, "Warning");
                    ImGui::SameLine(0.0f, 20.0f * s);
                    ImGui::TextColored(C::ErrText, "Error");
                });
            });
        break;
    }
    default:
        section = DlssPreviews;
        break;
    }

    ImGui::EndChild(); // content
    ImGui::PopStyleColor();

    if (changed) {
        request_settings(settings);
        has_unsaved_changes = true;
        save_message.clear();
    }

    // --- Footer ------------------------------------------------------------------
    {
        gap(8);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y - 4.0f * s),
                                            ImVec2(p.x + ImGui::GetContentRegionAvail().x, p.y - 4.0f * s),
                                            u32(C::Divider), 1.0f);
        gap(4);
        if (button_primary("Save settings")) {
            std::string error;
            if (save_requested_settings(error)) {
                has_unsaved_changes = false;
                save_message = "Settings saved.";
            } else {
                save_message = "Could not save settings: " + error;
            }
        }
        same_line_if_fits(button_width("Check runtime files"));
        if (ImGui::Button("Check runtime files")) {
            request_rescan();
            save_message = "Checking runtime files. The result is on the Diagnostics page.";
        }
        tooltip("Read file versions and availability without reloading libraries.");
        same_line_if_fits(button_width("Copy rendering status"));
        if (ImGui::Button("Copy rendering status")) {
            ImGui::SetClipboardText(overlay_ui::copy_status_text(settings, issues, status, fg_state, nr_status,
                                                                 hdr_health).c_str());
            save_message = "Rendering status copied to clipboard.";
        }
        tooltip("Copy the current rendering state and any failure diagnosis to the clipboard.");
        if (const std::string message = footer_message(); !message.empty()) {
            // Beside the buttons when it fits, otherwise wrapped on its own line.
            const float room = content_right() - ImGui::GetItemRectMax().x - 16.0f * s;
            if (tab_width(message.c_str()) <= room) {
                ImGui::SameLine(0.0f, 16.0f * s);
                // colored_wrapped draws at the cursor, so move it down to the buttons' text line.
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetStyle().FramePadding.y);
            }
            colored_wrapped(has_unsaved_changes ? C::WarnText : C::Muted, message);
        }
    }

    ImGui::EndChild(); // root
    ImGui::PopStyleColor();
}

} // namespace xivrender
