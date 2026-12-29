#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <nvapi.h>
#include <NvApiDriverSettings.h>
#include "ffxiv_config.hpp"
#include "settings.hpp"
#include <algorithm>
#include <cstring>
#include <cwctype>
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

struct AuditContext {
    unsigned vendor_id = 0;
    bool fg_enabled = false;
    FrameGeneration fg_backend = FrameGeneration::Off;
    bool has_xiv_fps_cap = false;
    bool vsync_overridden = false;
    bool vsync_conflict = false;
    bool exclusive_fullscreen = false;
    bool nr_enabled = false;
    bool hdr_enabled = false;
    bool dlss_enabled = false;
    int live_upscaler_mode = -1; // From settings_global +0x54 (1=FSR, 2=DLSS, -1=unknown)
    int live_drs_enabled = -1;   // From settings_global +0x44 (0=Off, 1=On, -1=unknown)
    bool force_refresh = false;
};

struct Report {
    unsigned vendor_id = 0;
    std::string vendor_name = "Unknown";
    bool hags_enabled = false;
    bool hags_known = false;
    bool nvapi_checked = false;
    bool amd_checked = false;
    bool intel_checked = false;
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

inline std::wstring to_lower(std::wstring s) {
    for (auto &ch : s)
        ch = static_cast<wchar_t>(std::towlower(ch));
    return s;
}

inline std::wstring game_exe_path_lower() {
    wchar_t buf[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (!n || n >= MAX_PATH)
        return {};
    return to_lower(std::wstring(buf, n));
}

inline std::wstring read_per_app_dx_pref() {
    const std::wstring exe = game_exe_path_lower();
    if (exe.empty())
        return {};
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", 0, KEY_READ,
                      &key) != ERROR_SUCCESS)
        return {};
    std::wstring result;
    wchar_t name_buf[1024]{};
    DWORD idx = 0;
    for (;;) {
        DWORD name_len = 1024;
        DWORD type = 0;
        DWORD data_bytes = 0;
        const LONG st = RegEnumValueW(key, idx++, name_buf, &name_len, nullptr, &type, nullptr, &data_bytes);
        if (st == ERROR_NO_MORE_ITEMS)
            break;
        if (st != ERROR_SUCCESS || type != REG_SZ)
            continue;
        const std::wstring lower_name = to_lower(std::wstring(name_buf, name_len));
        if (lower_name == exe || lower_name.find(L"ffxiv_dx11.exe") != std::wstring::npos) {
            std::wstring val(data_bytes / sizeof(wchar_t), L'\0');
            if (RegQueryValueExW(key, name_buf, nullptr, &type, reinterpret_cast<LPBYTE>(val.data()),
                                 &data_bytes) == ERROR_SUCCESS) {
                while (!val.empty() && val.back() == L'\0')
                    val.pop_back();
                result = std::move(val);
                break;
            }
        }
    }
    RegCloseKey(key);
    return result;
}

struct NvDrsApi {
    using QueryFn = void *(__cdecl *)(unsigned);
    using InitFn = NvAPI_Status(__cdecl *)();
    using CreateSessionFn = NvAPI_Status(__cdecl *)(NvDRSSessionHandle *);
    using DestroySessionFn = NvAPI_Status(__cdecl *)(NvDRSSessionHandle);
    using LoadSettingsFn = NvAPI_Status(__cdecl *)(NvDRSSessionHandle);
    using GetBaseProfileFn = NvAPI_Status(__cdecl *)(NvDRSSessionHandle, NvDRSProfileHandle *);
    using FindAppFn = NvAPI_Status(__cdecl *)(NvDRSSessionHandle, NvAPI_UnicodeString, NvDRSProfileHandle *,
                                              NVDRS_APPLICATION *);
    using GetSettingFn = NvAPI_Status(__cdecl *)(NvDRSSessionHandle, NvDRSProfileHandle, NvU32,
                                                 NVDRS_SETTING *);

    HMODULE module = nullptr;
    InitFn init = nullptr;
    CreateSessionFn create_session = nullptr;
    DestroySessionFn destroy_session = nullptr;
    LoadSettingsFn load_settings = nullptr;
    GetBaseProfileFn get_base_profile = nullptr;
    FindAppFn find_app = nullptr;
    GetSettingFn get_setting = nullptr;
    bool initialized = false;
    bool tried = false;

    bool ensure_loaded() {
        if (tried)
            return initialized;
        tried = true;
        module = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module)
            return false;
        const auto query = reinterpret_cast<QueryFn>(GetProcAddress(module, "nvapi_QueryInterface"));
        if (!query)
            return false;
        init = reinterpret_cast<InitFn>(query(0x0150e828));
        create_session = reinterpret_cast<CreateSessionFn>(query(0x0694d52e));
        destroy_session = reinterpret_cast<DestroySessionFn>(query(0xdad9cff8));
        load_settings = reinterpret_cast<LoadSettingsFn>(query(0x375dbd6b));
        get_base_profile = reinterpret_cast<GetBaseProfileFn>(query(0xda8466a0));
        find_app = reinterpret_cast<FindAppFn>(query(0xeee566b2));
        get_setting = reinterpret_cast<GetSettingFn>(query(0x73bf8338));
        if (!init || !create_session || !destroy_session || !load_settings || !get_base_profile || !get_setting)
            return false;
        initialized = (init() == NVAPI_OK);
        return initialized;
    }
};

inline void audit_nvidia_drs_readonly(const AuditContext &ctx, Report &report) {
    // Strictly read-only inspection via nvapi64.dll DRS. Never calls
    // SetSetting/SaveSettings and never calls NvAPI_Unload.
    static NvDrsApi api;
    if (!api.ensure_loaded())
        return;

    NvDRSSessionHandle session = nullptr;
    if (api.create_session(&session) != NVAPI_OK || !session)
        return;

    if (api.load_settings(session) == NVAPI_OK) {
        NvDRSProfileHandle app_profile = nullptr;
        NvDRSProfileHandle base_profile = nullptr;
        (void)api.get_base_profile(session, &base_profile);

        if (api.find_app) {
            static_assert(sizeof(NvU16) == sizeof(wchar_t));
            NvAPI_UnicodeString app_name{};
            constexpr wchar_t kExeName[] = L"ffxiv_dx11.exe";
            std::memcpy(app_name, kExeName, sizeof(kExeName));
            NVDRS_APPLICATION app{};
            app.version = NVDRS_APPLICATION_VER;
            if (api.find_app(session, app_name, &app_profile, &app) != NVAPI_OK)
                app_profile = nullptr;
        }

        const auto read_u32 = [&](NvU32 setting_id, NvU32 &value, bool &from_app, bool &is_predefined) -> bool {
            from_app = false;
            is_predefined = false;
            NVDRS_SETTING s{};
            s.version = NVDRS_SETTING_VER;
            if (app_profile && api.get_setting(session, app_profile, setting_id, &s) == NVAPI_OK &&
                s.settingType == NVDRS_DWORD_TYPE) {
                value = s.u32CurrentValue;
                from_app = (s.settingLocation == NVDRS_CURRENT_PROFILE_LOCATION);
                is_predefined = (s.isCurrentPredefined != 0);
                return true;
            }
            s = {};
            s.version = NVDRS_SETTING_VER;
            if (base_profile && api.get_setting(session, base_profile, setting_id, &s) == NVAPI_OK &&
                s.settingType == NVDRS_DWORD_TYPE) {
                value = s.u32CurrentValue;
                from_app = false;
                is_predefined = (s.isCurrentPredefined != 0);
                return true;
            }
            return false;
        };

        report.nvapi_checked = true;
        NvU32 v = 0;
        bool from_app = false;
        bool predefined = false;

        // 1. V-Sync Mode + Adaptive/Tear Control
        NvU32 tear_ctl = 0;
        bool tear_app = false, tear_pre = false;
        const bool has_tear = read_u32(VSYNCTEARCONTROL_ID, tear_ctl, tear_app, tear_pre);
        if (read_u32(VSYNCMODE_ID, v, from_app, predefined)) {
            const char *scope = from_app ? " (FFXIV profile)" : " (global)";
            std::string label = "Other";
            Severity sev = Severity::Ok;
            std::string rec;
            switch (v) {
            case VSYNCMODE_PASSIVE:
                label = "Application-controlled";
                break;
            case VSYNCMODE_FORCEOFF:
                label = "Force Off";
                break;
            case VSYNCMODE_FORCEON:
                label = (has_tear && tear_ctl == VSYNCTEARCONTROL_ENABLE) ? "Adaptive" : "Force On";
                if (has_tear && tear_ctl == VSYNCTEARCONTROL_ENABLE && ctx.fg_enabled) {
                    sev = Severity::Warn;
                    rec = "Adaptive V-Sync can interrupt Frame Generation pacing at refresh boundaries; use On (with G-Sync) or Application-controlled.";
                }
                break;
            case VSYNCMODE_VIRTUAL:
                label = "Fast Sync";
                if (ctx.fg_enabled) {
                    sev = Severity::Info;
                    rec = "Fast Sync is generally unnecessary with VRR + FG; use On (with G-Sync) or Application-controlled.";
                }
                break;
            case VSYNCMODE_FLIPINTERVAL2:
            case VSYNCMODE_FLIPINTERVAL3:
            case VSYNCMODE_FLIPINTERVAL4:
                label = "Adaptive / Fractional interval";
                if (ctx.fg_enabled) {
                    sev = Severity::Warn;
                    rec = "Fractional-refresh driver V-Sync breaks Frame Generation pacing; set to Application-controlled or On (with G-Sync).";
                }
                break;
            default:
                label = "Custom (" + std::to_string(v) + ")";
                break;
            }
            report.checks.push_back({"NVIDIA V-Sync", label + scope, sev, rec});
        } else {
            report.checks.push_back({"NVIDIA V-Sync", "Application-controlled (default)", Severity::Ok, ""});
        }

        // 2. Max Frame Rate (FRL)
        if (read_u32(FRL_FPS_ID, v, from_app, predefined) && v > 0) {
            const char *scope = from_app ? " (FFXIV profile)" : " (global)";
            const bool conflict = ctx.fg_enabled || ctx.has_xiv_fps_cap;
            report.checks.push_back({
                "NVIDIA Max Frame Rate",
                std::to_string(v) + " FPS" + scope,
                conflict ? Severity::Warn : Severity::Info,
                conflict ? "Driver FPS cap active alongside FG/XIVRender cap can cause microstutter. Set Max Frame Rate to Off in NVIDIA Control Panel and use XIVRender's cap instead."
                         : "Consider turning off if you enable Frame Generation or XIVRender's output cap."});
        } else {
            report.checks.push_back({"NVIDIA Max Frame Rate", "Off", Severity::Ok, ""});
        }

        // 3. Low Latency Mode (Ultra Low Latency 0x0005F543 + Max Pre-Rendered Frames)
        NvU32 ull_mode = 0;
        bool ull_app = false, ull_pre = false;
        const bool has_ull = read_u32(0x0005F543u, ull_mode, ull_app, ull_pre);
        const bool has_prerender = read_u32(PRERENDERLIMIT_ID, v, from_app, predefined);
        if ((has_ull && ull_mode != 0 && !ull_pre) || (has_prerender && v > 0)) {
            const char *scope = (from_app || ull_app) ? " (FFXIV profile)" : " (global)";
            const std::string desc = (has_ull && ull_mode == 2) ? "Ultra"
                                   : (has_ull && ull_mode == 1) ? "On"
                                                                : ("Pre-rendered " + std::to_string(v));
            report.checks.push_back({
                "NVIDIA Low Latency",
                desc + scope,
                ctx.fg_enabled ? Severity::Warn : Severity::Info,
                ctx.fg_enabled ? "Driver Low Latency Mode conflicts with Reflex / XeLL / Anti-Lag 2. Set Low Latency Mode to Off in NVIDIA Control Panel."
                               : "Let Reflex / XeLL manage latency instead of forcing driver Low Latency Mode."});
        } else {
            report.checks.push_back({"NVIDIA Low Latency", "Off / App-controlled", Severity::Ok, ""});
        }

        // 4. Power Management Mode
        if (read_u32(PREFERRED_PSTATE_ID, v, from_app, predefined)) {
            const char *scope = from_app ? " (FFXIV profile)" : " (global)";
            std::string label = "Normal / Optimal";
            Severity sev = Severity::Ok;
            std::string rec;
            if (v == PREFERRED_PSTATE_PREFER_MAX)
                label = "Prefer maximum performance";
            else if (v == PREFERRED_PSTATE_ADAPTIVE)
                label = "Adaptive";
            else if (v == PREFERRED_PSTATE_PREFER_CONSISTENT_PERFORMANCE)
                label = "Consistent performance";
            else if (v == PREFERRED_PSTATE_PREFER_MIN) {
                label = "Prefer minimum power";
                sev = Severity::Warn;
                rec = "Minimum-power mode causes clock down-scaling stutter. Set Power management mode to Normal or Prefer maximum performance.";
            }
            report.checks.push_back({"NVIDIA Power Management", label + scope, sev, rec});
        }

        // 5. Driver DLSS SR / FG Overrides (NVIDIA App)
        const bool sr_ovr = (read_u32(NGX_DLSS_SR_OVERRIDE_ID, v, from_app, predefined) && v != 0 && !predefined);
        const bool sr_preset = (read_u32(NGX_DLSS_SR_OVERRIDE_RENDER_PRESET_SELECTION_ID, v, from_app, predefined) && v != 0 && !predefined);
        const bool sr_ratio = (read_u32(NGX_DLSS_SR_OVERRIDE_SCALING_RATIO_ID, v, from_app, predefined) && v != 0 && !predefined);
        const bool sr_mode = (read_u32(NGX_DLSS_SR_MODE_ID, v, from_app, predefined) && v != 0 && !predefined);
        const bool dlaa_ovr = (read_u32(NGX_DLAA_OVERRIDE_ID, v, from_app, predefined) && v != 0 && !predefined);
        const bool fg_ovr = (read_u32(NGX_DLSS_FG_OVERRIDE_ID, v, from_app, predefined) && v != 0 && !predefined);
        const bool fg_preset = (read_u32(NGX_DLSS_FG_OVERRIDE_RENDER_PRESET_SELECTION_ID, v, from_app, predefined) && v != 0 && !predefined);
        const bool fg_mfg = (read_u32(NGX_DLSSG_MULTI_FRAME_COUNT_ID, v, from_app, predefined) && v != 0 && !predefined);
        const bool fg_mode = (read_u32(NGX_DLSSG_MODE_ID, v, from_app, predefined) && v != 0 && !predefined);
        if (sr_ovr || sr_preset || sr_ratio || sr_mode || dlaa_ovr) {
            report.checks.push_back({
                "NVIDIA DLSS SR Override", "Active in driver/NVIDIA App",
                ctx.dlss_enabled ? Severity::Warn : Severity::Info,
                "Driver DLSS SR preset/scaling overrides can fight XIVRender's preset and quality controls. Set DLSS Override to Use the 3D application setting in NVIDIA App."});
        }
        if (fg_ovr || fg_preset || fg_mfg || fg_mode) {
            report.checks.push_back({
                "NVIDIA DLSS FG Override", "Active in driver/NVIDIA App",
                ctx.fg_enabled ? Severity::Warn : Severity::Info,
                "Driver DLSS-G overrides can fight XIVRender's MFG / dMFG factor controls. Set DLSS Frame Generation Override to Use the 3D application setting in NVIDIA App."});
        }

        // 6. Smooth Motion (driver-level frame gen, 0x10B4A1A5)
        if (read_u32(0x10B4A1A5u, v, from_app, predefined) && v != 0 && !predefined) {
            report.checks.push_back({
                "NVIDIA Smooth Motion", "Enabled",
                ctx.fg_enabled ? Severity::Warn : Severity::Info,
                "NVIDIA Smooth Motion conflicts with in-app Frame Generation and causes double-FG stutter or crashes. Disable Smooth Motion for FFXIV."});
        }

        // 7. Texture Filtering Negative LOD Bias
        if (read_u32(PS_TEXFILTER_NO_NEG_LODBIAS_ID, v, from_app, predefined) && v == 1 && !predefined) {
            report.checks.push_back({
                "NVIDIA Neg LOD Bias", "Clamp",
                ctx.dlss_enabled ? Severity::Info : Severity::Ok,
                ctx.dlss_enabled ? "Clamping negative LOD bias can blur textures with DLSS upscaling; Allow is preferred when using XIVRender's automatic texture detail." : ""});
        }

        // 8. Shader Cache Size
        if (read_u32(PS_SHADERDISKCACHE_ID, v, from_app, predefined) && v == 0 && !predefined) {
            report.checks.push_back({
                "NVIDIA Shader Cache", "Disabled", Severity::Warn,
                "Disabling the shader cache causes heavy DX11/NR compilation stutters. Set Shader Cache Size to 10 GB or Unlimited."});
        } else if (read_u32(PS_SHADERDISKCACHE_MAX_SIZE_ID, v, from_app, predefined) && !predefined && v > 0 && v < 4096) {
            report.checks.push_back({
                "NVIDIA Shader Cache Size", std::to_string(v) + " MB", Severity::Info,
                "Consider increasing Shader Cache Size to 10 GB or Unlimited to avoid recurring stutters."});
        }

        // 9. G-SYNC / VRR
        if (read_u32(VRR_APP_OVERRIDE_ID, v, from_app, predefined) && !predefined && v == 2) {
            report.checks.push_back({
                "NVIDIA G-SYNC (FFXIV)", "Fixed refresh override",
                ctx.fg_enabled ? Severity::Info : Severity::Ok,
                ctx.fg_enabled ? "VRR/G-SYNC is recommended with Frame Generation + Auto VRR cap for tear-free pacing." : ""});
        } else if (read_u32(VRR_MODE_ID, v, from_app, predefined) && !predefined && v == 0) {
            report.checks.push_back({
                "NVIDIA G-SYNC", "Disabled", Severity::Info,
                "Enable G-SYNC for Windowed & Fullscreen if your display supports VRR."});
        }

        // 10. Battery Boost
        if (read_u32(BATTERY_BOOST_APP_FPS_ID, v, from_app, predefined) && !predefined && v > 0) {
            report.checks.push_back({
                "NVIDIA Battery Boost", std::to_string(v) + " FPS cap",
                ctx.fg_enabled ? Severity::Warn : Severity::Info,
                "Battery Boost caps frame rate externally and conflicts with FG pacing."});
        }
    }

    api.destroy_session(session);
}

inline void audit_amd_readonly(const AuditContext &ctx, Report &report) {
    // Strictly read-only registry inspection under AMD Display Class \UMD and HKCU\Software\AMD\CN.
    HKEY cn = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\AMD\\CN", 0, KEY_READ, &cn) == ERROR_SUCCESS) {
        report.amd_checked = true;
        DWORD val = 0;
        if (read_reg_dword(cn, nullptr, L"FRTC_Enabled", val) && val != 0) {
            report.checks.push_back({
                "AMD FRTC", "Enabled",
                ctx.fg_enabled ? Severity::Warn : Severity::Info,
                "Frame Rate Target Control conflicts with FG pacing. Disable FRTC in Adrenalin and use XIVRender's cap instead."});
        }
        RegCloseKey(cn);
    }
    HKEY cls = nullptr;
    constexpr wchar_t kDisplayClass[] = L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kDisplayClass, 0, KEY_READ, &cls) == ERROR_SUCCESS) {
        wchar_t sub[32]{};
        DWORD idx = 0;
        for (;;) {
            DWORD len = 32;
            if (RegEnumKeyExW(cls, idx++, sub, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
                break;
            if (len != 4 || !std::iswdigit(sub[0]))
                continue;
            std::wstring desc;
            if (!read_reg_string(cls, sub, L"DriverDesc", desc))
                continue;
            if (to_lower(desc).find(L"amd") == std::wstring::npos && to_lower(desc).find(L"radeon") == std::wstring::npos)
                continue;
            const std::wstring umd = std::wstring(sub) + L"\\UMD";
            std::wstring s;
            if (read_reg_string(cls, umd.c_str(), L"AntiLag_NA", s)) {
                report.amd_checked = true;
                if (s == L"1" || (s.size() >= 2 && s[0] == L'1')) {
                    report.checks.push_back({
                        "AMD Driver Anti-Lag", "Enabled (global)",
                        ctx.fg_enabled ? Severity::Warn : Severity::Info,
                        "Global Radeon Anti-Lag can conflict with XIVRender's Anti-Lag 2 / XeLL integration. Disable it for FFXIV in Adrenalin."});
                }
            }
            if (read_reg_string(cls, umd.c_str(), L"Chill_NA", s) && (s == L"1")) {
                report.amd_checked = true;
                report.checks.push_back({
                    "AMD Radeon Chill", "Enabled",
                    ctx.fg_enabled ? Severity::Warn : Severity::Info,
                    "Radeon Chill dynamically alters frame times and causes FG stutter. Turn Chill Off for FFXIV."});
            }
            if (read_reg_string(cls, umd.c_str(), L"EnhancedSync_NA", s) && (s == L"1")) {
                report.amd_checked = true;
                report.checks.push_back({
                    "AMD Enhanced Sync", "Enabled",
                    ctx.fg_enabled ? Severity::Warn : Severity::Info,
                    "Enhanced Sync can cause pacing spikes with Frame Generation. Turn it Off for FFXIV."});
            }
            break;
        }
        RegCloseKey(cls);
    }
    if (!report.amd_checked) {
        report.checks.push_back({"AMD Adrenalin Profile", "Manual check (read-only)", Severity::Info,
                                 "Verify Radeon Anti-Lag, Chill, FRTC, Enhanced Sync, and AFMF are Off for FFXIV."});
    }
}

inline void audit_intel_readonly(const AuditContext &, Report &report) {
    // Graceful read-only probe for Intel Graphics Control Library (ControlLib.dll).
    HMODULE ctl = GetModuleHandleW(L"ControlLib.dll");
    report.intel_checked = (ctl != nullptr);
    report.checks.push_back({
        "Intel Graphics Software", report.intel_checked ? "ControlLib loaded (manual profile check)" : "Manual check",
        Severity::Info,
        "Verify Low Latency Mode is Off in Intel Graphics Software (let XeLL handle pacing) and Adaptive Sync is On."});
}

inline void audit_ffxiv_settings(const AuditContext &ctx, Report &report) {
    const auto cfg = ffxiv_config::read(ctx.force_refresh);
    // Live memory overrides file when available (FFXIV.cfg: 0=FSR, 1=DLSS; live +0x54: 1=FSR, 2=DLSS).
    if (ctx.live_upscaler_mode >= 0) {
        const bool is_dlss = (ctx.live_upscaler_mode == 2);
        const char *label = is_dlss ? "DLSS (live)" : (ctx.live_upscaler_mode == 1 ? "FSR (live)" : "Other (live)");
        const bool conflict = (ctx.dlss_enabled || ctx.nr_enabled) && !is_dlss;
        report.checks.push_back({
            "FFXIV Upscaler", label,
            conflict ? Severity::Warn : Severity::Ok,
            conflict ? "Select NVIDIA DLSS in FFXIV System Configuration > Graphics Settings for XIVRender DLSS/NR features." : ""});
    } else if (cfg.has_upscale_type) {
        const bool is_dlss = (cfg.upscale_type == 1);
        const bool conflict = (ctx.dlss_enabled || ctx.nr_enabled) && !is_dlss;
        report.checks.push_back({
            "FFXIV Upscaler", is_dlss ? "DLSS (FFXIV.cfg)" : "FSR (FFXIV.cfg)",
            conflict ? Severity::Warn : Severity::Ok,
            conflict ? "FFXIV.cfg is set to FSR; switch to NVIDIA DLSS in FFXIV Graphics Settings for DLSS/NR features." : ""});
    }
    if (cfg.has_fps && cfg.fps != 0 && ctx.fg_enabled) {
        report.checks.push_back({
            "FFXIV Frame Rate Limit", "Limited (mode " + std::to_string(cfg.fps) + ")", Severity::Warn,
            "Set FFXIV's in-game Frame Rate Limit to None when using Frame Generation so the game does not cap real frames behind FG."});
    } else if (cfg.has_fps && cfg.fps == 0) {
        report.checks.push_back({"FFXIV Frame Rate Limit", "None", Severity::Ok, ""});
    }
    const bool drs_on = (ctx.live_drs_enabled >= 0) ? (ctx.live_drs_enabled != 0)
                                                    : (cfg.has_drs_type && cfg.drs_type != 0);
    if (drs_on) {
        report.checks.push_back({
            "FFXIV Dynamic Resolution",
            ctx.live_drs_enabled >= 0 ? "Enabled (live)" : "Enabled (FFXIV.cfg)",
            Severity::Info,
            "In-game Dynamic Resolution shifts internal resolution dynamically; fixed DLSS quality in XIVRender gives steadier image quality."});
    }
    if (cfg.has_gamma && cfg.gamma != 50 && ctx.hdr_enabled) {
        report.checks.push_back({
            "FFXIV Gamma", std::to_string(cfg.gamma), Severity::Info,
            "Non-default in-game Gamma (" + std::to_string(cfg.gamma) + ") shifts SDR/HDR midtones before XIVRender HDR mapping; 50 is neutral."});
    }
    if (cfg.has_tex_aniso && cfg.tex_aniso < 2 && ctx.dlss_enabled) {
        report.checks.push_back({
            "FFXIV Anisotropic Filtering", "Low (" + std::to_string(cfg.tex_aniso) + ")", Severity::Info,
            "Set Anisotropic Filtering to 16x in FFXIV Graphics Settings for crisp ground/angled textures under DLSS."});
    }
}

inline void populate_vendor_tips(unsigned vendor_id, Report &report) {
    if (vendor_id == 0x10DE) {
        report.vendor_name = "NVIDIA";
        report.driver_tips = {
            "Low Latency Mode: Off (let Reflex / XeLL manage pacing).",
            "Max Frame Rate: Off when using XIVRender's output cap / Auto VRR.",
            "V-Sync: On (with G-Sync + Auto VRR cap) or Application-controlled.",
            "Shader Cache Size: 10 GB or Unlimited (reduces DX11/NR compilation stutters).",
            "Smooth Motion & Driver DLSS Overrides: Off (avoid double-FG or preset fights).",
            "FFXIV in-game Frame Rate Limit: None (Borderless Windowed)."};
    } else if (vendor_id == 0x1002) {
        report.vendor_name = "AMD";
        report.driver_tips = {
            "Radeon Anti-Lag: Off in Adrenalin (let XIVRender Anti-Lag 2 / XeLL handle it).",
            "Radeon Chill, AFMF & FRTC: Off.",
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

inline Report audit(const AuditContext &ctx) {
    static std::mutex s_mutex;
    static Report s_cached;
    static ULONGLONG s_last_tick = 0;
    static AuditContext s_last_ctx{};

    std::lock_guard lock(s_mutex);
    const ULONGLONG now = GetTickCount64();
    const bool state_changed = ctx.vendor_id != s_last_ctx.vendor_id || ctx.fg_enabled != s_last_ctx.fg_enabled ||
                               ctx.fg_backend != s_last_ctx.fg_backend ||
                               ctx.has_xiv_fps_cap != s_last_ctx.has_xiv_fps_cap ||
                               ctx.vsync_overridden != s_last_ctx.vsync_overridden ||
                               ctx.vsync_conflict != s_last_ctx.vsync_conflict ||
                               ctx.exclusive_fullscreen != s_last_ctx.exclusive_fullscreen ||
                               ctx.nr_enabled != s_last_ctx.nr_enabled ||
                               ctx.hdr_enabled != s_last_ctx.hdr_enabled ||
                               ctx.dlss_enabled != s_last_ctx.dlss_enabled ||
                               ctx.live_upscaler_mode != s_last_ctx.live_upscaler_mode ||
                               ctx.live_drs_enabled != s_last_ctx.live_drs_enabled;
    if (!ctx.force_refresh && !state_changed && s_last_tick != 0 && (now - s_last_tick) < 10000)
        return s_cached;

    Report r;
    r.vendor_id = ctx.vendor_id;
    detail::populate_vendor_tips(ctx.vendor_id, r);

    // 1. Windows Hardware-Accelerated GPU Scheduling (HAGS)
    DWORD hags = 0;
    if (detail::read_reg_dword(HKEY_LOCAL_MACHINE,
                               L"SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers", L"HwSchMode", hags)) {
        r.hags_known = true;
        r.hags_enabled = (hags == 2);
        if (r.hags_enabled) {
            r.checks.push_back({"Windows HAGS", "Enabled", Severity::Ok, ""});
        } else {
            const bool need_hags = ctx.fg_enabled && ctx.fg_backend == FrameGeneration::DlssG;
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

    // 2. Optimizations for Windowed Games & Auto HDR (global + per-app)
    std::wstring dx_global;
    const bool has_global_dx = detail::read_reg_string(
        HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", L"DirectXUserGlobalSettings",
        dx_global);
    const std::wstring dx_app = detail::read_per_app_dx_pref();
    const bool swap_off = (dx_app.find(L"SwapEffectUpgradeEnable=0") != std::wstring::npos) ||
                          (has_global_dx && dx_global.find(L"SwapEffectUpgradeEnable=0") != std::wstring::npos &&
                           dx_app.find(L"SwapEffectUpgradeEnable=1") == std::wstring::npos);
    if (swap_off) {
        r.checks.push_back({
            "Optimizations for Windowed Games", "Disabled", Severity::Warn,
            "Enable in Windows Settings > Display > Graphics > Default graphics settings for lowest-latency flip-model presentation."});
    } else {
        r.checks.push_back({"Optimizations for Windowed Games", "Enabled / Default", Severity::Ok, ""});
    }
    const bool auto_hdr_on = (dx_app.find(L"AutoHDREnable=1") != std::wstring::npos) ||
                             (has_global_dx && dx_global.find(L"AutoHDREnable=1") != std::wstring::npos &&
                              dx_app.find(L"AutoHDREnable=0") == std::wstring::npos);
    if (auto_hdr_on && ctx.hdr_enabled) {
        r.checks.push_back({
            "Windows Auto HDR", "Enabled alongside XIVRender HDR", Severity::Warn,
            "Disable Windows Auto HDR for FFXIV when using XIVRender HDR (or Lightwarden HDR) to prevent double tone-mapping."});
    }
    if (has_global_dx && dx_global.find(L"VRROptimizeEnable=0") != std::wstring::npos) {
        r.checks.push_back({
            "Windows VRR Optimization", "Disabled", Severity::Info,
            "Enable 'Optimizations for windowed games' / VRR in Windows Graphics settings for smoother Borderless VRR pacing."});
    }

    // 3. MPO (Multi-Plane Overlay) check
    DWORD overlay_test = 0;
    if (detail::read_reg_dword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\Dwm", L"OverlayTestMode",
                               overlay_test) &&
        overlay_test == 5) {
        r.checks.push_back({
            "Windows MPO", "Disabled (OverlayTestMode=5)", Severity::Info,
            "MPO is disabled in registry. If Borderless FG pacing feels uneven or adds latency, restoring default MPO is recommended."});
    }

    // 4. Fullscreen Optimizations (AppCompatFlags)
    std::wstring fso_val;
    const std::wstring exe = detail::game_exe_path_lower();
    if (!exe.empty() &&
        detail::read_reg_string(HKEY_CURRENT_USER,
                                L"Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\Layers",
                                exe.c_str(), fso_val) &&
        fso_val.find(L"DISABLEDXMAXIMIZEDWINDOWEDMODE") != std::wstring::npos) {
        r.checks.push_back({
            "Fullscreen Optimizations", "Disabled for FFXIV", Severity::Info,
            "Disabling Fullscreen Optimizations can reduce flip-model/VRR compatibility in Borderless Windowed."});
    }

    // 5. Windows Game Mode
    DWORD game_mode = 0;
    if ((detail::read_reg_dword(HKEY_CURRENT_USER, L"Software\\Microsoft\\GameBar", L"AutoGameModeEnabled",
                                game_mode) &&
         game_mode == 0) ||
        (detail::read_reg_dword(HKEY_CURRENT_USER, L"Software\\Microsoft\\GameBar", L"AllowAutoGameMode",
                                game_mode) &&
         game_mode == 0)) {
        r.checks.push_back({
            "Windows Game Mode", "Disabled", Severity::Info,
            "Enable Windows Game Mode for steadier CPU scheduling and fewer background frame-time spikes."});
    } else {
        r.checks.push_back({"Windows Game Mode", "Enabled / Default", Severity::Ok, ""});
    }

    // 6. Third-party overlay/hook detection (RTSS, Special K)
    if (GetModuleHandleW(L"RTSSHooks64.dll") != nullptr) {
        r.checks.push_back({
            "RivaTuner (RTSS)", "Loaded in process",
            ctx.fg_enabled ? Severity::Info : Severity::Ok,
            ctx.fg_enabled ? "Disable RTSS framerate limiters when using Frame Generation or XIVRender's cap to prevent double-limiting stutter." : ""});
    }
    if (GetModuleHandleW(L"SpecialK64.dll") != nullptr) {
        r.checks.push_back({
            "Special K", "Loaded in process", Severity::Warn,
            "Special K hooks swapchain/HDR/Reflex paths and can conflict with XIVRender FG/HDR/NR."});
    }

    // 7. Display Mode
    if (ctx.exclusive_fullscreen) {
        r.checks.push_back({
            "Display Mode", "Exclusive Fullscreen", Severity::Warn,
            "Switch FFXIV to Borderless Windowed (or enable Force borderless in the Frame Gen tab) for XeFG, HDR, VRR, and VSync override compatibility."});
    } else {
        r.checks.push_back({"Display Mode", "Borderless / Windowed", Severity::Ok, ""});
    }

    // 8. In-Game VSync
    if (ctx.vsync_conflict) {
        r.checks.push_back({
            "In-Game VSync", "Active (conflicting)", Severity::Warn,
            "FFXIV is presenting with VSync while Frame Generation is active. Enable 'Override in-game VSync during FG' or set FFXIV Frame Rate Limit to None."});
    } else if (ctx.vsync_overridden) {
        r.checks.push_back({
            "In-Game VSync", "Auto-overridden during FG", Severity::Info,
            "XIVRender is overriding FFXIV's Present interval to 0 for smooth FG pacing. Setting FFXIV's Frame Rate Limit to None is still recommended."});
    } else {
        r.checks.push_back({"In-Game VSync", "Not conflicting", Severity::Ok, ""});
    }

    // 9. FFXIV In-Game Settings (FFXIV.cfg + live memory)
    detail::audit_ffxiv_settings(ctx, r);

    // 10. Read-only GPU Driver Settings
    if (ctx.vendor_id == 0x10DE)
        detail::audit_nvidia_drs_readonly(ctx, r);
    else if (ctx.vendor_id == 0x1002)
        detail::audit_amd_readonly(ctx, r);
    else if (ctx.vendor_id == 0x8086)
        detail::audit_intel_readonly(ctx, r);

    unsigned warns = 0;
    for (const auto &c : r.checks) {
        if (c.severity == Severity::Warn)
            ++warns;
    }
    r.warnings = warns;

    s_cached = r;
    s_last_tick = now;
    s_last_ctx = ctx;
    return s_cached;
}

} // namespace xivrender::system_audit
