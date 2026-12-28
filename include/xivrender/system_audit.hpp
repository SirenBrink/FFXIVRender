#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <nvapi.h>
#include <NvApiDriverSettings.h>
#include "settings.hpp"
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace xivrender::system_audit {

enum class Severity { Ok, Info, Warn };

struct Check {
    std::string name;
    std::string value;
    Severity severity = Severity::Ok;
    std::string recommendation;
};

struct Report {
    unsigned vendor_id = 0;
    std::string vendor_name = "Unknown";
    bool hags_enabled = false;
    bool hags_known = false;
    bool nvapi_checked = false;
    std::vector<Check> checks;
    std::vector<std::string> driver_tips;
    unsigned warnings = 0;
};

namespace detail {

inline bool read_reg_dword(HKEY root, const wchar_t *subkey, const wchar_t *name, DWORD &out) {
    DWORD type = 0;
    DWORD size = sizeof(out);
    const auto status = RegGetValueW(root, subkey, name, RRF_RT_REG_DWORD, &type, &out, &size);
    return status == ERROR_SUCCESS && type == REG_DWORD;
}

inline bool read_reg_string(HKEY root, const wchar_t *subkey, const wchar_t *name, std::wstring &out) {
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegGetValueW(root, subkey, name, RRF_RT_REG_SZ, &type, nullptr, &bytes) != ERROR_SUCCESS ||
        type != REG_SZ || bytes < sizeof(wchar_t))
        return false;
    out.assign(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(root, subkey, name, RRF_RT_REG_SZ, &type, out.data(), &bytes) != ERROR_SUCCESS)
        return false;
    while (!out.empty() && out.back() == L'\0')
        out.pop_back();
    return true;
}

inline void audit_nvidia_drs_readonly(bool fg_enabled, bool has_xiv_fps_cap, Report &report) {
    // Strictly read-only inspection via nvapi64.dll DRS. Never calls
    // SetSetting/SaveSettings and never calls NvAPI_Unload.
    HMODULE api = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!api)
        return;
    using QueryFn = void *(__cdecl *)(unsigned);
    auto query = reinterpret_cast<QueryFn>(GetProcAddress(api, "nvapi_QueryInterface"));
    if (!query)
        return;

    using InitFn = NvAPI_Status(__cdecl *)();
    using CreateSessionFn = NvAPI_Status(__cdecl *)(NvDRSSessionHandle *);
    using DestroySessionFn = NvAPI_Status(__cdecl *)(NvDRSSessionHandle);
    using LoadSettingsFn = NvAPI_Status(__cdecl *)(NvDRSSessionHandle);
    using GetBaseProfileFn = NvAPI_Status(__cdecl *)(NvDRSSessionHandle, NvDRSProfileHandle *);
    using FindAppFn = NvAPI_Status(__cdecl *)(NvDRSSessionHandle, NvAPI_UnicodeString, NvDRSProfileHandle *,
                                              NVDRS_APPLICATION *);
    using GetSettingFn = NvAPI_Status(__cdecl *)(NvDRSSessionHandle, NvDRSProfileHandle, NvU32,
                                                 NVDRS_SETTING *);

    const auto nv_init = reinterpret_cast<InitFn>(query(0x0150e828));
    const auto create_session = reinterpret_cast<CreateSessionFn>(query(0x0694d52e));
    const auto destroy_session = reinterpret_cast<DestroySessionFn>(query(0xdad9cff8));
    const auto load_settings = reinterpret_cast<LoadSettingsFn>(query(0x375dbd6b));
    const auto get_base_profile = reinterpret_cast<GetBaseProfileFn>(query(0xda8466a0));
    const auto find_app = reinterpret_cast<FindAppFn>(query(0xeee566b2));
    const auto get_setting = reinterpret_cast<GetSettingFn>(query(0x73bf8338));

    if (!nv_init || !create_session || !destroy_session || !load_settings || !get_base_profile ||
        !get_setting)
        return;
    if (nv_init() != NVAPI_OK)
        return;

    NvDRSSessionHandle session = nullptr;
    if (create_session(&session) != NVAPI_OK || !session)
        return;

    if (load_settings(session) == NVAPI_OK) {
        NvDRSProfileHandle app_profile = nullptr;
        NvDRSProfileHandle base_profile = nullptr;
        (void)get_base_profile(session, &base_profile);

        if (find_app) {
            static_assert(sizeof(NvU16) == sizeof(wchar_t));
            NvAPI_UnicodeString app_name{};
            constexpr wchar_t kExeName[] = L"ffxiv_dx11.exe";
            std::memcpy(app_name, kExeName, sizeof(kExeName));
            NVDRS_APPLICATION app{};
            app.version = NVDRS_APPLICATION_VER;
            if (find_app(session, app_name, &app_profile, &app) != NVAPI_OK)
                app_profile = nullptr;
        }

        const auto read_u32 = [&](NvU32 setting_id, NvU32 &value, bool &from_app) -> bool {
            from_app = false;
            NVDRS_SETTING s{};
            s.version = NVDRS_SETTING_VER;
            if (app_profile && get_setting(session, app_profile, setting_id, &s) == NVAPI_OK &&
                s.settingType == NVDRS_DWORD_TYPE) {
                value = s.u32CurrentValue;
                from_app = true;
                return true;
            }
            s = {};
            s.version = NVDRS_SETTING_VER;
            if (base_profile && get_setting(session, base_profile, setting_id, &s) == NVAPI_OK &&
                s.settingType == NVDRS_DWORD_TYPE) {
                value = s.u32CurrentValue;
                return true;
            }
            return false;
        };

        report.nvapi_checked = true;

        // 1. V-Sync Mode
        NvU32 vsync = 0;
        bool from_app = false;
        if (read_u32(VSYNCMODE_ID, vsync, from_app)) {
            const char *scope = from_app ? " (FFXIV profile)" : " (global)";
            std::string label = "Other";
            Severity sev = Severity::Ok;
            std::string rec;
            switch (vsync) {
            case VSYNCMODE_PASSIVE:
                label = "Application-controlled";
                break;
            case VSYNCMODE_FORCEOFF:
                label = "Force Off";
                break;
            case VSYNCMODE_FORCEON:
                label = "Force On";
                break;
            case VSYNCMODE_VIRTUAL:
                label = "Fast Sync";
                if (fg_enabled) {
                    sev = Severity::Info;
                    rec = "Fast Sync is generally unnecessary with VRR + FG; use On (with G-Sync) or Application-controlled.";
                }
                break;
            case VSYNCMODE_FLIPINTERVAL2:
            case VSYNCMODE_FLIPINTERVAL3:
            case VSYNCMODE_FLIPINTERVAL4:
                label = "Adaptive / Fractional interval";
                if (fg_enabled) {
                    sev = Severity::Warn;
                    rec = "Fractional-refresh driver V-Sync breaks Frame Generation pacing; set to Application-controlled or On (with G-Sync).";
                }
                break;
            default:
                label = "Custom (" + std::to_string(vsync) + ")";
                break;
            }
            report.checks.push_back({"NVIDIA V-Sync", label + scope, sev, rec});
        } else {
            report.checks.push_back({"NVIDIA V-Sync", "Application-controlled (default)", Severity::Ok, ""});
        }

        // 2. Max Frame Rate (FRL)
        NvU32 frl = 0;
        if (read_u32(FRL_FPS_ID, frl, from_app) && frl > 0) {
            const char *scope = from_app ? " (FFXIV profile)" : " (global)";
            const bool conflict = fg_enabled || has_xiv_fps_cap;
            report.checks.push_back({
                "NVIDIA Max Frame Rate",
                std::to_string(frl) + " FPS" + scope,
                conflict ? Severity::Warn : Severity::Info,
                conflict ? "Driver FPS cap active alongside FG/XIVRender cap can cause microstutter. Set Max Frame Rate to Off in NVIDIA Control Panel and use XIVRender's cap instead."
                         : "Consider turning off if you enable Frame Generation or XIVRender's output cap."});
        } else {
            report.checks.push_back({"NVIDIA Max Frame Rate", "Off", Severity::Ok, ""});
        }

        // 3. Low Latency Mode (Max Pre-Rendered Frames)
        NvU32 prerender = 0;
        if (read_u32(PRERENDERLIMIT_ID, prerender, from_app) && prerender > 0) {
            const char *scope = from_app ? " (FFXIV profile)" : " (global)";
            report.checks.push_back({
                "NVIDIA Low Latency / Pre-rendered",
                std::to_string(prerender) + scope,
                fg_enabled ? Severity::Warn : Severity::Info,
                fg_enabled ? "Driver Low Latency Mode can conflict with Reflex / XeLL / Anti-Lag 2. Set Low Latency Mode to Off in NVIDIA Control Panel."
                           : "Let Reflex / XeLL manage latency instead of forcing pre-rendered frames."});
        } else {
            report.checks.push_back({"NVIDIA Low Latency / Pre-rendered", "Off / App-controlled", Severity::Ok, ""});
        }

        // 4. Power Management Mode
        NvU32 pstate = 0;
        if (read_u32(PREFERRED_PSTATE_ID, pstate, from_app)) {
            const char *scope = from_app ? " (FFXIV profile)" : " (global)";
            std::string label = "Normal / Optimal";
            Severity sev = Severity::Ok;
            std::string rec;
            if (pstate == PREFERRED_PSTATE_PREFER_MAX)
                label = "Prefer maximum performance";
            else if (pstate == PREFERRED_PSTATE_ADAPTIVE)
                label = "Adaptive";
            else if (pstate == PREFERRED_PSTATE_PREFER_CONSISTENT_PERFORMANCE)
                label = "Consistent performance";
            else if (pstate == PREFERRED_PSTATE_PREFER_MIN) {
                label = "Prefer minimum power";
                sev = Severity::Warn;
                rec = "Minimum-power mode causes clock down-scaling stutter. Set Power management mode to Normal or Prefer maximum performance.";
            }
            report.checks.push_back({"NVIDIA Power Management", label + scope, sev, rec});
        }
    }

    destroy_session(session);
}

inline void populate_vendor_tips(unsigned vendor_id, Report &report) {
    if (vendor_id == 0x10DE) {
        report.vendor_name = "NVIDIA";
        report.driver_tips = {
            "Low Latency Mode: Off (let Reflex / XeLL manage pacing).",
            "Max Frame Rate: Off when using XIVRender's output cap / Auto VRR.",
            "V-Sync: On (with G-Sync + Auto VRR cap) or Application-controlled.",
            "Shader Cache Size: 10 GB or Unlimited (reduces DX11/NR compilation stutters).",
            "FFXIV in-game Frame Rate Limit: None (Borderless Windowed)."};
    } else if (vendor_id == 0x1002) {
        report.vendor_name = "AMD";
        report.driver_tips = {
            "Radeon Anti-Lag: Off in Adrenalin (let XIVRender Anti-Lag 2 / XeLL handle it).",
            "Radeon Chill & Frame Rate Target Control (FRTC): Off.",
            "Enhanced Sync: Off (can cause pacing spikes with Frame Generation).",
            "FreeSync: On with Borderless Windowed and XIVRender Auto VRR cap.",
            "FFXIV in-game Frame Rate Limit: None."};
    } else if (vendor_id == 0x8086) {
        report.vendor_name = "Intel";
        report.driver_tips = {
            "Low Latency Mode: Off in Intel Graphics Software (let XeLL handle it).",
            "Adaptive Sync: On with Borderless Windowed and XIVRender Auto VRR cap.",
            "FFXIV in-game Frame Rate Limit: None."};
    } else {
        report.vendor_name = "Unknown";
        report.driver_tips = {
            "Disable driver-level frame limiters and low-latency overrides when using Frame Generation.",
            "Use Borderless Windowed with FFXIV's in-game Frame Rate Limit set to None."};
    }
}

} // namespace detail

inline Report audit(unsigned vendor_id, bool fg_enabled, FrameGeneration fg_backend, bool has_xiv_fps_cap,
                    bool vsync_overridden, bool vsync_conflict, bool exclusive_fullscreen,
                    bool force_refresh = false) {
    static std::mutex s_mutex;
    static Report s_cached;
    static ULONGLONG s_last_tick = 0;
    static unsigned s_last_vendor = 0;
    static bool s_last_fg = false;
    static FrameGeneration s_last_backend = FrameGeneration::Off;
    static bool s_last_cap = false;
    static bool s_last_ov = false;
    static bool s_last_conf = false;
    static bool s_last_excl = false;

    std::lock_guard lock(s_mutex);
    const ULONGLONG now = GetTickCount64();
    const bool state_changed = vendor_id != s_last_vendor || fg_enabled != s_last_fg ||
                               fg_backend != s_last_backend || has_xiv_fps_cap != s_last_cap ||
                               vsync_overridden != s_last_ov || vsync_conflict != s_last_conf ||
                               exclusive_fullscreen != s_last_excl;
    if (!force_refresh && !state_changed && s_last_tick != 0 && (now - s_last_tick) < 10000)
        return s_cached;

    Report r;
    r.vendor_id = vendor_id;
    detail::populate_vendor_tips(vendor_id, r);

    // 1. Windows Hardware-Accelerated GPU Scheduling (HAGS)
    DWORD hags = 0;
    if (detail::read_reg_dword(HKEY_LOCAL_MACHINE,
                               L"SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers", L"HwSchMode", hags)) {
        r.hags_known = true;
        r.hags_enabled = (hags == 2);
        if (r.hags_enabled) {
            r.checks.push_back({"Windows HAGS", "Enabled", Severity::Ok, ""});
        } else {
            const bool need_hags = fg_enabled && fg_backend == FrameGeneration::DlssG;
            r.checks.push_back({
                "Windows HAGS", "Disabled",
                need_hags ? Severity::Warn : Severity::Info,
                need_hags ? "DLSS Frame Generation requires Hardware-Accelerated GPU Scheduling. Enable in Windows Settings > Display > Graphics and reboot."
                          : "Recommended On for Frame Generation (required by DLSS-G)."});
        }
    } else {
        r.checks.push_back({"Windows HAGS", "Default / Unavailable", Severity::Info,
                            "Verify Hardware-Accelerated GPU Scheduling is On in Windows Display > Graphics settings."});
    }

    // 2. Optimizations for Windowed Games
    std::wstring dx_prefs;
    if (detail::read_reg_string(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences",
                                L"DirectXUserGlobalSettings", dx_prefs) &&
        dx_prefs.find(L"SwapEffectUpgradeEnable=0") != std::wstring::npos) {
        r.checks.push_back({
            "Optimizations for Windowed Games", "Disabled", Severity::Warn,
            "Enable in Windows Settings > Display > Graphics > Default graphics settings for lowest-latency flip-model presentation."});
    } else {
        r.checks.push_back({"Optimizations for Windowed Games", "Enabled / Default", Severity::Ok, ""});
    }

    // 3. Windows Game Mode
    DWORD game_mode = 0;
    if (detail::read_reg_dword(HKEY_CURRENT_USER, L"Software\\Microsoft\\GameBar", L"AutoGameModeEnabled",
                               game_mode) &&
        game_mode == 0) {
        r.checks.push_back({
            "Windows Game Mode", "Disabled", Severity::Info,
            "Enable Windows Game Mode for steadier CPU scheduling and fewer background frame-time spikes."});
    } else {
        r.checks.push_back({"Windows Game Mode", "Enabled / Default", Severity::Ok, ""});
    }

    // 4. Display Mode
    if (exclusive_fullscreen) {
        r.checks.push_back({
            "Display Mode", "Exclusive Fullscreen", Severity::Warn,
            "Switch FFXIV to Borderless Windowed (or enable Force borderless in the Frame Gen tab) for XeFG, HDR, VRR, and VSync override compatibility."});
    } else {
        r.checks.push_back({"Display Mode", "Borderless / Windowed", Severity::Ok, ""});
    }

    // 5. In-Game VSync
    if (vsync_conflict) {
        r.checks.push_back({
            "In-Game VSync", "Active (conflicting)", Severity::Warn,
            "FFXIV is presenting with VSync while Frame Generation is active. Enable 'Override in-game VSync during FG' or set FFXIV Frame Rate Limit to None."});
    } else if (vsync_overridden) {
        r.checks.push_back({
            "In-Game VSync", "Auto-overridden during FG", Severity::Info,
            "XIVRender is overriding FFXIV's Present interval to 0 for smooth FG pacing. Setting FFXIV's Frame Rate Limit to None is still recommended."});
    } else {
        r.checks.push_back({"In-Game VSync", "Not conflicting", Severity::Ok, ""});
    }

    // 6. Read-only NVIDIA Driver Settings (DRS)
    if (vendor_id == 0x10DE)
        detail::audit_nvidia_drs_readonly(fg_enabled, has_xiv_fps_cap, r);

    unsigned warns = 0;
    for (const auto &c : r.checks) {
        if (c.severity == Severity::Warn)
            ++warns;
    }
    r.warnings = warns;

    s_cached = r;
    s_last_tick = now;
    s_last_vendor = vendor_id;
    s_last_fg = fg_enabled;
    s_last_backend = fg_backend;
    s_last_cap = has_xiv_fps_cap;
    s_last_ov = vsync_overridden;
    s_last_conf = vsync_conflict;
    s_last_excl = exclusive_fullscreen;
    return s_cached;
}

} // namespace xivrender::system_audit
