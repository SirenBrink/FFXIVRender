#pragma once
#include <windows.h>
#include <dxgiformat.h>
#include <atomic>
#include <cctype>
#include <cwctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

namespace xivrender::lightwarden {

// Live read-only snapshot of Lightwarden's in-process shared-memory blocks.
// Offsets verified against FFXIV-Lightwarden v1.207.0 plugin/SharedLayout.g.cs.
struct LiveState {
    bool dof_bridge_valid = false;
    bool atmos_valid = false;
    std::uint32_t addon_minor = 0;

    // Local\FFXIVDofBridge.v1 (Settings block at offset 256, magic 'LWSH')
    std::uint32_t scene_flags = 0;
    std::uint32_t post_flags = 0;
    std::uint32_t post_status = 0;
    std::uint32_t scene_status = 0;
    std::uint32_t tone_status = 0;
    bool follow_scene_size = false;
    bool post_before_ui = false;
    bool post_scene = false;
    bool rest_blocking = false;
    bool second_runtime_blocked = false;
    bool tonemap_active = false;

    // Local\Lightwarden.Atmos.v1 (Fog magic 'LWAT' at 0, Camera at 512, Stack at 768)
    std::uint32_t hdr_flags = 0;
    std::uint32_t dlss_ctl = 0;
    std::uint32_t hdr_status = 0;
    std::uint32_t hdr_own_status = 0;
    std::uint32_t dlss_status = 0;
    std::uint32_t stack_state = 0;
    bool hdr_output = false;
    bool hdr_own_flag = false;
    bool hdr_own_active = false;
    bool hdr_own_hdr10 = false;
    bool hdr_signal_pq = false;
    bool hdr_signal_g22 = false;
    bool dlss_controls_flag = false;
    bool dlss_installed = false;
    bool lens_stack_accumulating = false;
};

namespace detail {
inline constexpr std::uint32_t kLwshMagic = 0x4853574Cu; // 'LWSH'
inline constexpr std::uint32_t kLwatMagic = 0x5441574Cu; // 'LWAT'
inline constexpr std::size_t kMinMappingSize = 4096;

// Local\FFXIVDofBridge.v1 absolute offsets (Settings RegionBase = 256)
inline constexpr std::size_t kDofSettingsBase = 256;
inline constexpr std::size_t kDofMagic = kDofSettingsBase + 0;
inline constexpr std::size_t kDofAddonMinor = kDofSettingsBase + 1244;
inline constexpr std::size_t kDofSceneFlags = kDofSettingsBase + 2716;
inline constexpr std::size_t kDofPostFlags = kDofSettingsBase + 3744;
inline constexpr std::size_t kDofPostStatus = kDofSettingsBase + 3748;
inline constexpr std::size_t kDofSceneStatus = kDofSettingsBase + 3768;
inline constexpr std::size_t kDofToneStatus = kDofSettingsBase + 3784;

// Local\Lightwarden.Atmos.v1 absolute offsets
inline constexpr std::size_t kAtmosMagic = 0;
inline constexpr std::size_t kAtmosHdrFlags = 588;
inline constexpr std::size_t kAtmosDlssCtl = 612;
inline constexpr std::size_t kAtmosHdrStatus = 680;
inline constexpr std::size_t kAtmosDlssStatus = 740;
inline constexpr std::size_t kAtmosHdrOwnStatus = 756;
inline constexpr std::size_t kAtmosStackState = 784;

inline std::uint32_t read_u32(const std::uint8_t *base, std::size_t offset) {
    // Acquire-ordered aligned 32-bit read on concurrently updated shared memory.
    return *reinterpret_cast<const volatile std::uint32_t *>(base + offset);
}

inline std::atomic<bool> g_dlss_yielded{false};
inline std::atomic<bool> g_hdr_deferred{false};
inline std::mutex g_live_mutex;
inline LiveState g_live_state{};
inline ULONGLONG g_last_poll_tick = 0;

inline LiveState parse_blocks(const std::uint8_t *dof, std::size_t dof_size,
                              const std::uint8_t *atmos, std::size_t atmos_size) {
    LiveState st{};
    if (dof && dof_size >= (kDofToneStatus + 4) && read_u32(dof, kDofMagic) == kLwshMagic) {
        st.dof_bridge_valid = true;
        st.addon_minor = read_u32(dof, kDofAddonMinor);
        st.scene_flags = read_u32(dof, kDofSceneFlags);
        st.post_flags = read_u32(dof, kDofPostFlags);
        st.post_status = read_u32(dof, kDofPostStatus);
        st.scene_status = read_u32(dof, kDofSceneStatus);
        st.tone_status = read_u32(dof, kDofToneStatus);
        st.follow_scene_size = (st.scene_flags & 1u) != 0;
        st.post_before_ui = (st.post_flags & 1u) != 0;
        st.post_scene = (st.post_flags & 8u) != 0;
        const auto post_low = st.post_status & 0xFFu;
        const auto scene_low = st.scene_status & 0xFFu;
        st.rest_blocking = (post_low == 3u) || (scene_low == 3u);
        st.second_runtime_blocked = (post_low == 7u) || (scene_low == 11u);
        st.tonemap_active = (st.tone_status & 0xFFu) == 1u;
    }
    if (atmos && atmos_size >= (kAtmosStackState + 4) && read_u32(atmos, kAtmosMagic) == kLwatMagic) {
        st.atmos_valid = true;
        st.hdr_flags = read_u32(atmos, kAtmosHdrFlags);
        st.dlss_ctl = read_u32(atmos, kAtmosDlssCtl);
        st.hdr_status = read_u32(atmos, kAtmosHdrStatus);
        st.dlss_status = read_u32(atmos, kAtmosDlssStatus);
        st.hdr_own_status = read_u32(atmos, kAtmosHdrOwnStatus);
        st.stack_state = read_u32(atmos, kAtmosStackState);
        st.hdr_output = (st.hdr_flags & 1u) != 0;
        st.hdr_own_flag = (st.hdr_flags & 8u) != 0;
        st.dlss_controls_flag = (st.dlss_ctl & 1u) != 0;
        st.hdr_signal_pq = (st.hdr_status & 64u) != 0;
        st.hdr_signal_g22 = (st.hdr_status & 256u) != 0;
        st.hdr_own_active = (st.hdr_status & 512u) != 0;
        st.dlss_installed = (st.dlss_status & 1u) != 0;
        st.hdr_own_hdr10 = (st.hdr_own_status & (1u << 7)) != 0;
        st.lens_stack_accumulating = (st.stack_state == 1u);
    }
    return st;
}
} // namespace detail

// Detects whether Lightwarden.addon64 is loaded in the current process.
// Dynamically retries while absent so late addon load orders are still caught.
inline bool present() {
    static std::atomic<int> cached{0};
    if (cached.load(std::memory_order_acquire) != 0)
        return true;
    const bool found = GetModuleHandleW(L"Lightwarden.addon64") != nullptr ||
                       GetModuleHandleW(L"Lightwarden.addon") != nullptr;
    if (found)
        cached.store(1, std::memory_order_release);
    return found;
}

inline std::filesystem::path game_exe_directory() {
    wchar_t buf[32768]{};
    const auto len = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
    if (!len || len >= std::size(buf))
        return {};
    return std::filesystem::path(std::wstring(buf, len)).parent_path();
}

inline bool marker_enabled(const std::filesystem::path &path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec)
        return false;
    std::ifstream in(path);
    if (!in.is_open())
        return false;
    std::string token;
    if (!(in >> token))
        return false;
    for (char &c : token)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (token == "0" || token == "off" || token == "false" || token == "no" || token == "tripped" ||
        token == "pending" || token == "none")
        return false;
    // Key/value formats like "enabled=0", "state=off", "hdr_own=0" should not
    // falsely read as enabled.
    const auto eq = token.find('=');
    if (eq != std::string::npos) {
        const auto val = token.substr(eq + 1);
        if (val == "0" || val == "off" || val == "false" || val == "no" || val == "tripped")
            return false;
    }
    return true;
}

inline bool marker_enabled_any_dir(const std::filesystem::path &addon_dir, const wchar_t *filename) {
    const auto exe_dir = game_exe_directory();
    if (!exe_dir.empty() && marker_enabled(exe_dir / filename))
        return true;
    if (!addon_dir.empty() && addon_dir != exe_dir && marker_enabled(addon_dir / filename))
        return true;
    return false;
}

// Lightwarden writes these startup marker files beside ffxiv_dx11.exe when its
// own DLSS controls or own 10-bit/HDR10 swapchain are enabled for this launch.
inline bool dlss_controls_requested(const std::filesystem::path &addon_dir) {
    return present() && marker_enabled_any_dir(addon_dir, L"Lightwarden-dlss-probe.txt");
}

inline bool hdr_swapchain_requested(const std::filesystem::path &addon_dir) {
    return present() && marker_enabled_any_dir(addon_dir, L"Lightwarden-backbuffer.txt");
}

inline void poll_live(bool force = false) {
    if (!present())
        return;
    const auto now = GetTickCount64();
    {
        std::lock_guard lock(detail::g_live_mutex);
        if (!force && detail::g_last_poll_tick != 0 && now - detail::g_last_poll_tick < 250)
            return;
        detail::g_last_poll_tick = now;
    }
    const auto map_readonly = [](const wchar_t *name, HANDLE &h, const void *&view, std::size_t &size_out) {
        size_out = 0;
        h = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
        if (!h)
            return false;
        view = MapViewOfFile(h, FILE_MAP_READ, 0, 0, 0);
        if (!view) {
            CloseHandle(h);
            h = nullptr;
            return false;
        }
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(view, &mbi, sizeof(mbi)) == sizeof(mbi))
            size_out = mbi.RegionSize;
        if (!size_out) {
            UnmapViewOfFile(view);
            CloseHandle(h);
            view = nullptr;
            h = nullptr;
            return false;
        }
        return true;
    };
    HANDLE dof_h = nullptr, atmos_h = nullptr;
    const void *dof_v = nullptr, *atmos_v = nullptr;
    std::size_t dof_sz = 0, atmos_sz = 0;
    map_readonly(L"Local\\FFXIVDofBridge.v1", dof_h, dof_v, dof_sz);
    map_readonly(L"Local\\Lightwarden.Atmos.v1", atmos_h, atmos_v, atmos_sz);
    const LiveState next = detail::parse_blocks(
        static_cast<const std::uint8_t *>(dof_v), dof_sz,
        static_cast<const std::uint8_t *>(atmos_v), atmos_sz);
    if (dof_v)
        UnmapViewOfFile(dof_v);
    if (dof_h)
        CloseHandle(dof_h);
    if (atmos_v)
        UnmapViewOfFile(atmos_v);
    if (atmos_h)
        CloseHandle(atmos_h);
    {
        std::lock_guard lock(detail::g_live_mutex);
        detail::g_live_state = next;
    }
    if (next.dlss_installed)
        detail::g_dlss_yielded.store(true, std::memory_order_release);
}

inline LiveState live() {
    std::lock_guard lock(detail::g_live_mutex);
    return detail::g_live_state;
}

inline void set_dlss_yielded(bool v) { detail::g_dlss_yielded.store(v, std::memory_order_release); }
inline bool dlss_yielded() { return detail::g_dlss_yielded.load(std::memory_order_acquire); }
inline bool dlss_active_in_lightwarden() {
    return dlss_yielded() || (present() && live().dlss_installed);
}

inline void set_hdr_deferred(bool v) { detail::g_hdr_deferred.store(v, std::memory_order_release); }
inline bool hdr_deferred() { return detail::g_hdr_deferred.load(std::memory_order_acquire); }

inline bool rest_dll_loaded() {
    return GetModuleHandleW(L"ReshadeEffectShaderToggler.addon64") != nullptr ||
           GetModuleHandleW(L"ReshadeEffectShaderToggler.addon") != nullptr;
}

inline bool rest_blocking_lightwarden() {
    return present() && (live().rest_blocking || rest_dll_loaded());
}

inline bool tonemap_conflict_with_hdr(bool xivrender_hdr_active) {
    if (!present() || !xivrender_hdr_active)
        return false;
    const auto st = live();
    return st.tonemap_active || (st.dof_bridge_valid && st.post_scene);
}

inline bool hdr_output_active() {
    if (!present())
        return false;
    const auto st = live();
    return st.hdr_output || st.hdr_own_hdr10 || st.hdr_own_active;
}

inline bool hdr_own_hdr10_active() {
    if (!present())
        return false;
    const auto st = live();
    return st.hdr_own_hdr10 || st.hdr_own_active;
}

inline bool lens_stack_active() {
    return present() && live().lens_stack_accumulating;
}

inline bool post_before_ui_disabled() {
    if (!present())
        return false;
    const auto st = live();
    return st.dof_bridge_valid && !st.post_before_ui;
}

inline bool follow_scene_size_disabled() {
    if (!present())
        return false;
    const auto st = live();
    return st.dof_bridge_valid && !st.follow_scene_size;
}

inline std::string rest_addon_filename() {
    if (GetModuleHandleW(L"ReshadeEffectShaderToggler.addon") != nullptr &&
        GetModuleHandleW(L"ReshadeEffectShaderToggler.addon64") == nullptr)
        return "ReshadeEffectShaderToggler.addon";
    return "ReshadeEffectShaderToggler.addon64";
}

// ReShade matches [ADDON] DisabledAddons entries split on '@': entries with a
// leading '@' match by filename (e.g. "@ReshadeEffectShaderToggler.addon64").
// Callers with a ReShade runtime should update via reshade::set_config_value so
// ReShade does not overwrite the change on exit; this helper updates the file
// directly as a fallback.
inline bool disable_rest_in_reshade_ini(const std::filesystem::path &addon_dir, std::string &status_out) {
    const auto exe_dir = game_exe_directory();
    std::filesystem::path ini;
    std::error_code ec;
    if (!exe_dir.empty() && std::filesystem::is_regular_file(exe_dir / L"ReShade.ini", ec))
        ini = exe_dir / L"ReShade.ini";
    else if (!addon_dir.empty() && std::filesystem::is_regular_file(addon_dir / L"ReShade.ini", ec))
        ini = addon_dir / L"ReShade.ini";
    else {
        status_out = "ReShade.ini not found beside ffxiv_dx11.exe";
        return false;
    }
    std::ifstream in(ini, std::ios::binary);
    if (!in.is_open()) {
        status_out = "Failed to read ReShade.ini";
        return false;
    }
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    const bool has_bom = raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
                         static_cast<unsigned char>(raw[1]) == 0xBB && static_cast<unsigned char>(raw[2]) == 0xBF;
    std::string content = has_bom ? raw.substr(3) : raw;
    const std::string entry = "@" + rest_addon_filename();
    std::string entry_lower = entry;
    for (char &c : entry_lower)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    std::vector<std::string> lines;
    std::size_t pos = 0;
    while (pos <= content.size()) {
        const auto nl = content.find('\n', pos);
        std::string line = nl == std::string::npos ? content.substr(pos) : content.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (nl != std::string::npos || !line.empty())
            lines.push_back(std::move(line));
        if (nl == std::string::npos)
            break;
        pos = nl + 1;
    }
    bool in_addon = false;
    int addon_header = -1;
    int disabled_line = -1;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto s = lines[i].find_first_not_of(" \t");
        if (s == std::string::npos || lines[i][s] == ';' || lines[i][s] == '#')
            continue;
        if (lines[i][s] == '[') {
            const auto e = lines[i].find(']', s + 1);
            std::string sec = e != std::string::npos ? lines[i].substr(s + 1, e - s - 1) : std::string{};
            for (char &c : sec)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            in_addon = (sec == "addon");
            if (in_addon && addon_header < 0)
                addon_header = static_cast<int>(i);
            continue;
        }
        if (!in_addon)
            continue;
        const auto eq = lines[i].find('=');
        if (eq == std::string::npos)
            continue;
        std::string key = lines[i].substr(s, eq - s);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
            key.pop_back();
        for (char &c : key)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (key == "disabledaddons") {
            disabled_line = static_cast<int>(i);
            std::string val = lines[i].substr(eq + 1);
            std::string vlower = val;
            for (char &c : vlower)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (vlower.find(entry_lower) != std::string::npos) {
                status_out = "REST is already listed in DisabledAddons (restart FFXIV to apply)";
                return true;
            }
            if (!val.empty() && val.back() != ',')
                val += ',';
            val += entry;
            lines[i] = lines[i].substr(0, eq + 1) + val;
            break;
        }
    }
    if (disabled_line < 0) {
        if (addon_header >= 0) {
            lines.insert(lines.begin() + addon_header + 1, "DisabledAddons=" + entry);
        } else {
            if (!lines.empty() && !lines.back().empty())
                lines.emplace_back();
            lines.emplace_back("[ADDON]");
            lines.emplace_back("DisabledAddons=" + entry);
        }
    }
    std::ofstream out(ini, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        status_out = "Failed to write ReShade.ini (check folder permissions)";
        return false;
    }
    if (has_bom)
        out.write("\xEF\xBB\xBF", 3);
    for (const auto &l : lines)
        out << l << "\r\n";
    out.flush();
    if (!out) {
        status_out = "Failed to write ReShade.ini (check folder permissions)";
        return false;
    }
    status_out = "Added " + entry + " to ReShade.ini DisabledAddons — restart FFXIV to apply";
    return true;
}

// Lightwarden runs two ReShade passes per frame when "Draw light effects
// before the game's tonemap" is enabled: Pass 1 targets the linear float HDR
// light buffer, and Pass 2 targets the post-tonemap UNORM backbuffer right
// before FFXIV draws its UI. Only Pass 2 is a valid HUDless display frame.
inline bool is_display_unorm_format(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return true;
    default:
        return false;
    }
}

} // namespace xivrender::lightwarden
