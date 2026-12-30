#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <nvapi.h>
#include <NvApiDriverSettings.h>
#include "ffxiv_config.hpp"
#include "local_dlss.hpp"
#include "process_shutdown.hpp"
#include "settings.hpp"
#include <dxgi.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <mutex>
#include <string>
#include <thread>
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
    const DWORD flags = RRF_RT_REG_DWORD | (root == HKEY_LOCAL_MACHINE ? RRF_SUBKEY_WOW6464KEY : 0u);
    const auto status = RegGetValueW(root, subkey, name, flags, &type, &out, &size);
    return status == ERROR_SUCCESS && type == REG_DWORD;
}

// Live read-only WDDM 2.7+ HAGS query via D3DKMTQueryAdapterInfo(KMTQAITYPE_WDDM_2_7_CAPS).
// Works even when HwSchMode is absent from the registry (OS default policy).
inline bool query_live_hags(unsigned vendor_id, bool &supported_out, bool &enabled_out) {
    supported_out = false;
    enabled_out = false;
    HMODULE dxgi = GetModuleHandleW(L"dxgi.dll");
    if (!dxgi)
        dxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    if (!gdi)
        gdi = LoadLibraryExW(L"gdi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dxgi || !gdi)
        return false;

    using CreateFactoryFn = HRESULT(WINAPI *)(REFIID, void **);
    struct KmtOpenAdapterFromLuid {
        LUID AdapterLuid;
        UINT hAdapter;
    };
    struct KmtQueryAdapterInfo {
        UINT hAdapter;
        UINT Type;
        void *pPrivateDriverData;
        UINT PrivateDriverDataSize;
    };
    struct KmtCloseAdapter {
        UINT hAdapter;
    };
    using OpenFn = LONG(WINAPI *)(KmtOpenAdapterFromLuid *);
    using QueryFn = LONG(WINAPI *)(const KmtQueryAdapterInfo *);
    using CloseFn = LONG(WINAPI *)(const KmtCloseAdapter *);

    const auto create_factory = reinterpret_cast<CreateFactoryFn>(GetProcAddress(dxgi, "CreateDXGIFactory1"));
    const auto open_fn = reinterpret_cast<OpenFn>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid"));
    const auto query_fn = reinterpret_cast<QueryFn>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo"));
    const auto close_fn = reinterpret_cast<CloseFn>(GetProcAddress(gdi, "D3DKMTCloseAdapter"));
    if (!create_factory || !open_fn || !query_fn || !close_fn)
        return false;

    IDXGIFactory1 *factory = nullptr;
    if (FAILED(create_factory(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory))) || !factory)
        return false;

    LUID chosen{};
    bool have_luid = false;
    LUID fallback{};
    bool have_fallback = false;
    for (UINT i = 0;; ++i) {
        IDXGIAdapter1 *adapter = nullptr;
        if (FAILED(factory->EnumAdapters1(i, &adapter)) || !adapter)
            break;
        DXGI_ADAPTER_DESC1 desc{};
        const bool ok = SUCCEEDED(adapter->GetDesc1(&desc));
        adapter->Release();
        if (!ok || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            continue;
        if (!have_fallback) {
            fallback = desc.AdapterLuid;
            have_fallback = true;
        }
        if (vendor_id != 0 && desc.VendorId == vendor_id) {
            chosen = desc.AdapterLuid;
            have_luid = true;
            break;
        }
    }
    factory->Release();
    if (!have_luid) {
        if (!have_fallback)
            return false;
        chosen = fallback;
    }

    KmtOpenAdapterFromLuid open{};
    open.AdapterLuid = chosen;
    if (open_fn(&open) != 0 || !open.hAdapter)
        return false;

    UINT caps_val = 0;
    KmtQueryAdapterInfo q{};
    q.hAdapter = open.hAdapter;
    q.Type = 70u; // KMTQAITYPE_WDDM_2_7_CAPS
    q.pPrivateDriverData = &caps_val;
    q.PrivateDriverDataSize = sizeof(caps_val);
    const LONG status = query_fn(&q);

    KmtCloseAdapter close_req{};
    close_req.hAdapter = open.hAdapter;
    close_fn(&close_req);

    if (status != 0)
        return false;
    supported_out = (caps_val & 1u) != 0; // HwSchSupported
    enabled_out = (caps_val & 2u) != 0;   // HwSchEnabled
    return true;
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

// AMD Adrenalin \UMD flags can be REG_BINARY, REG_SZ, or REG_DWORD.
inline bool read_umd_flag(HKEY root, const wchar_t *subkey, const wchar_t *name, bool &enabled_out) {
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegGetValueW(root, subkey, name, RRF_RT_REG_BINARY | RRF_RT_REG_SZ | RRF_RT_REG_DWORD,
                     &type, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes == 0 || bytes > 256)
        return false;
    std::vector<BYTE> buf(bytes);
    if (RegGetValueW(root, subkey, name, RRF_RT_REG_BINARY | RRF_RT_REG_SZ | RRF_RT_REG_DWORD,
                     &type, buf.data(), &bytes) != ERROR_SUCCESS ||
        bytes == 0)
        return false;
    if (type == REG_DWORD && bytes >= sizeof(DWORD)) {
        DWORD v = 0;
        std::memcpy(&v, buf.data(), sizeof(v));
        enabled_out = (v != 0);
        return true;
    }
    if (type == REG_SZ && bytes >= sizeof(wchar_t)) {
        const auto ch = *reinterpret_cast<const wchar_t *>(buf.data());
        enabled_out = (ch == L'1');
        return true;
    }
    if (type == REG_BINARY) {
        enabled_out = (buf[0] == 1 || buf[0] == '1');
        return true;
    }
    return false;
}

inline std::wstring to_lower(std::wstring s) {
    for (auto &ch : s)
        ch = static_cast<wchar_t>(std::towlower(ch));
    return s;
}

inline std::wstring game_exe_path_raw() {
    wchar_t buf[32768]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
    if (!n || n >= std::size(buf))
        return {};
    return std::wstring(buf, n);
}

inline std::wstring game_exe_path_lower() {
    return to_lower(game_exe_path_raw());
}

// Parse an integer value from a semicolon-delimited DirectX preference string,
// e.g. "AutoHDREnable=2097;SwapEffectUpgradeEnable=1;".
inline bool parse_dx_pref_int(const std::wstring &prefs, const wchar_t *key, int &out) {
    const std::wstring needle = std::wstring(key) + L"=";
    const auto pos = prefs.find(needle);
    if (pos == std::wstring::npos)
        return false;
    const auto val_start = pos + needle.size();
    const wchar_t *p = prefs.c_str() + val_start;
    wchar_t *end = nullptr;
    const long v = std::wcstol(p, &end, 10);
    if (end == p)
        return false;
    out = static_cast<int>(v);
    return true;
}

inline std::wstring read_per_app_dx_pref() {
    const std::wstring exe_raw = game_exe_path_raw();
    if (exe_raw.empty())
        return {};
    // Exact running exe lookup first so old/benchmark installs never shadow it.
    std::wstring exact;
    if (read_reg_string(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences",
                        exe_raw.c_str(), exact))
        return exact;
    const std::wstring exe_lower = to_lower(exe_raw);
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
        if (lower_name == exe_lower) {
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

    // Bypass local_dlss's DRS SR filter so we inspect real driver overrides
    // without inflating local_dlss's filtered-query diagnostic counter.
    local_dlss::FilterBypassGuard bypass;

    NvDRSSessionHandle session = nullptr;
    if (api.create_session(&session) != NVAPI_OK || !session)
        return;

    if (api.load_settings(session) == NVAPI_OK) {
        NvDRSProfileHandle app_profile = nullptr;
        NvDRSProfileHandle base_profile = nullptr;
        (void)api.get_base_profile(session, &base_profile);

        if (api.find_app) {
            static_assert(sizeof(NvU16) == sizeof(wchar_t));
            auto try_find = [&](const std::wstring &name) -> NvAPI_Status {
                NvAPI_UnicodeString app_name{};
                const auto count = std::min<std::size_t>(name.size(), NVAPI_UNICODE_STRING_MAX - 1);
                std::memcpy(app_name, name.data(), count * sizeof(wchar_t));
                NVDRS_APPLICATION app{};
                app.version = NVDRS_APPLICATION_VER;
                const auto st = api.find_app(session, app_name, &app_profile, &app);
                if (st != NVAPI_OK)
                    app_profile = nullptr;
                return st;
            };
            // Pass the full exe path (with '/' separators) first to avoid
            // NVAPI_EXECUTABLE_PATH_IS_AMBIGUOUS on multi-install systems.
            std::wstring full_exe = game_exe_path_raw();
            for (auto &ch : full_exe)
                if (ch == L'\\') ch = L'/';
            NvAPI_Status st = full_exe.empty() ? NVAPI_ERROR : try_find(full_exe);
            if (st != NVAPI_OK)
                (void)try_find(L"ffxiv_dx11.exe");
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
        // NGX_DLSS_SR_MODE_DEFAULT (3) = app-controlled; 0 = Performance override.
        const bool sr_mode = (read_u32(NGX_DLSS_SR_MODE_ID, v, from_app, predefined) &&
                              v != NGX_DLSS_SR_MODE_DEFAULT && !predefined);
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

        // 6. Smooth Motion (verified DRS ID 0xB0D384C0)
        if (read_u32(0xB0D384C0u, v, from_app, predefined) && v != 0 && !predefined) {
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

        // 9. G-SYNC / VRR (FIXED_REFRESH=4, FORCE_OFF=1, DISALLOW=2)
        if (read_u32(VRR_APP_OVERRIDE_ID, v, from_app, predefined) && !predefined &&
            (v == VRR_APP_OVERRIDE_FIXED_REFRESH || v == VRR_APP_OVERRIDE_FORCE_OFF ||
             v == VRR_APP_OVERRIDE_DISALLOW)) {
            report.checks.push_back({
                "NVIDIA G-SYNC (FFXIV)", "Fixed refresh / Off override",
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
    bool reported_antilag = false, reported_chill = false, reported_esync = false;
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
            const auto ldesc = to_lower(desc);
            if (ldesc.find(L"amd") == std::wstring::npos && ldesc.find(L"radeon") == std::wstring::npos)
                continue;
            const std::wstring umd = std::wstring(sub) + L"\\UMD";
            bool on = false;
            if (read_umd_flag(cls, umd.c_str(), L"AntiLag_NA", on)) {
                report.amd_checked = true;
                if (on && !reported_antilag) {
                    reported_antilag = true;
                    report.checks.push_back({
                        "AMD Driver Anti-Lag", "Enabled (global)",
                        ctx.fg_enabled ? Severity::Warn : Severity::Info,
                        "Global Radeon Anti-Lag can conflict with XIVRender's Anti-Lag 2 / XeLL integration. Disable it for FFXIV in Adrenalin."});
                }
            }
            if (read_umd_flag(cls, umd.c_str(), L"Chill_NA", on)) {
                report.amd_checked = true;
                if (on && !reported_chill) {
                    reported_chill = true;
                    report.checks.push_back({
                        "AMD Radeon Chill", "Enabled",
                        ctx.fg_enabled ? Severity::Warn : Severity::Info,
                        "Radeon Chill dynamically alters frame times and causes FG stutter. Turn Chill Off for FFXIV."});
                }
            }
            if (read_umd_flag(cls, umd.c_str(), L"EnhancedSync_NA", on)) {
                report.amd_checked = true;
                if (on && !reported_esync) {
                    reported_esync = true;
                    report.checks.push_back({
                        "AMD Enhanced Sync", "Enabled",
                        ctx.fg_enabled ? Severity::Warn : Severity::Info,
                        "Enhanced Sync can cause pacing spikes with Frame Generation. Turn it Off for FFXIV."});
                }
            }
        }
        RegCloseKey(cls);
    }
    if (!report.amd_checked) {
        report.checks.push_back({"AMD Adrenalin Profile", "Manual check (read-only)", Severity::Info,
                                 "Verify Radeon Anti-Lag, Chill, FRTC, Enhanced Sync, and AFMF are Off for FFXIV."});
    }
}

inline void audit_intel_readonly(const AuditContext &, Report &report) {
    HMODULE ctl = GetModuleHandleW(L"ControlLib.dll");
    report.intel_checked = (ctl != nullptr);
    report.checks.push_back({
        "Intel Graphics Software", report.intel_checked ? "ControlLib loaded (manual profile check)" : "Manual check",
        Severity::Info,
        "Verify Low Latency Mode is Off in Intel Graphics Software (let XeLL handle pacing) and Adaptive Sync is On."});
}

inline void audit_ffxiv_settings(const AuditContext &ctx, Report &report) {
    const auto cfg = ffxiv_config::read(ctx.force_refresh);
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

inline Report run_audit_sync(const AuditContext &ctx) {
    Report r;
    r.vendor_id = ctx.vendor_id;
    populate_vendor_tips(ctx.vendor_id, r);

    // 1. Windows Hardware-Accelerated GPU Scheduling (HAGS)
    // Prefer live WDDM 2.7+ kernel caps query; fall back to HwSchMode registry.
    // Omit the row entirely when neither source yields a definitive answer.
    const bool need_hags = ctx.fg_enabled && ctx.fg_backend == FrameGeneration::DlssG;
    bool hags_supported = false, hags_enabled = false;
    DWORD hags_reg = 0;
    if (detail::query_live_hags(ctx.vendor_id, hags_supported, hags_enabled)) {
        r.hags_known = true;
        r.hags_enabled = hags_enabled;
        if (hags_enabled) {
            r.checks.push_back({"Windows HAGS", "Enabled", Severity::Ok, ""});
        } else if (!hags_supported) {
            r.checks.push_back({
                "Windows HAGS", "Not supported",
                need_hags ? Severity::Warn : Severity::Info,
                need_hags ? "This GPU/driver does not report WDDM 2.7+ Hardware-Accelerated GPU Scheduling support (required by DLSS-G)."
                          : "GPU/driver does not report Hardware-Accelerated GPU Scheduling support."});
        } else {
            r.checks.push_back({
                "Windows HAGS", "Disabled",
                need_hags ? Severity::Warn : Severity::Info,
                need_hags ? "DLSS Frame Generation requires Hardware-Accelerated GPU Scheduling. Enable in Windows Settings > Display > Graphics and reboot."
                          : "Recommended On for Frame Generation (required by DLSS-G)."});
        }
    } else if (read_reg_dword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers",
                              L"HwSchMode", hags_reg) &&
               (hags_reg == 1 || hags_reg == 2)) {
        r.hags_known = true;
        r.hags_enabled = (hags_reg == 2);
        if (r.hags_enabled) {
            r.checks.push_back({"Windows HAGS", "Enabled", Severity::Ok, ""});
        } else {
            r.checks.push_back({
                "Windows HAGS", "Disabled",
                need_hags ? Severity::Warn : Severity::Info,
                need_hags ? "DLSS Frame Generation requires Hardware-Accelerated GPU Scheduling. Enable in Windows Settings > Display > Graphics and reboot."
                          : "Recommended On for Frame Generation (required by DLSS-G)."});
        }
    }

    // 2. Optimizations for Windowed Games & Auto HDR (global + per-app)
    std::wstring dx_global;
    const bool has_global_dx = read_reg_string(
        HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", L"DirectXUserGlobalSettings",
        dx_global);
    const std::wstring dx_app = read_per_app_dx_pref();
    int swap_global = -1, swap_app = -1;
    const bool has_swap_global = has_global_dx && parse_dx_pref_int(dx_global, L"SwapEffectUpgradeEnable", swap_global);
    const bool has_swap_app = parse_dx_pref_int(dx_app, L"SwapEffectUpgradeEnable", swap_app);
    const bool swap_off = has_swap_app ? (swap_app == 0) : (has_swap_global && swap_global == 0);
    if (swap_off) {
        r.checks.push_back({
            "Optimizations for Windowed Games", "Disabled", Severity::Warn,
            "Enable in Windows Settings > Display > Graphics > Default graphics settings for lowest-latency flip-model presentation."});
    } else {
        r.checks.push_back({"Optimizations for Windowed Games", "Enabled / Default", Severity::Ok, ""});
    }
    // Windows 11 writes AutoHDREnable as bitmask ints (2097=On, 2096=Off) as well as 1/0; LSB is enable.
    int hdr_global = -1, hdr_app = -1;
    const bool has_hdr_global = has_global_dx && parse_dx_pref_int(dx_global, L"AutoHDREnable", hdr_global);
    const bool has_hdr_app = parse_dx_pref_int(dx_app, L"AutoHDREnable", hdr_app);
    const bool auto_hdr_on = has_hdr_app ? ((hdr_app & 1) != 0) : (has_hdr_global && ((hdr_global & 1) != 0));
    if (auto_hdr_on && ctx.hdr_enabled) {
        r.checks.push_back({
            "Windows Auto HDR", "Enabled alongside XIVRender HDR", Severity::Warn,
            "Disable Windows Auto HDR for FFXIV when using XIVRender HDR (or Lightwarden HDR) to prevent double tone-mapping."});
    }
    int vrr_opt = -1;
    if (has_global_dx && parse_dx_pref_int(dx_global, L"VRROptimizeEnable", vrr_opt) && vrr_opt == 0) {
        r.checks.push_back({
            "Windows VRR Optimization", "Disabled", Severity::Info,
            "Enable 'Optimizations for windowed games' / VRR in Windows Graphics settings for smoother Borderless VRR pacing."});
    }

    // 3. MPO (Multi-Plane Overlay) check
    DWORD overlay_test = 0;
    if (read_reg_dword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\Dwm", L"OverlayTestMode",
                       overlay_test) &&
        overlay_test == 5) {
        r.checks.push_back({
            "Windows MPO", "Disabled (OverlayTestMode=5)", Severity::Info,
            "MPO is disabled in registry. If Borderless FG pacing feels uneven or adds latency, restoring default MPO is recommended."});
    }

    // 4. Fullscreen Optimizations (both HKCU & HKLM, case-insensitive)
    const std::wstring exe = game_exe_path_raw();
    if (!exe.empty()) {
        bool fso_disabled = false;
        std::wstring fso_val;
        for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
            if (read_reg_string(root, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\Layers",
                                exe.c_str(), fso_val) &&
                to_lower(fso_val).find(L"disabledxmaximizedwindowedmode") != std::wstring::npos) {
                fso_disabled = true;
                break;
            }
        }
        if (fso_disabled) {
            r.checks.push_back({
                "Fullscreen Optimizations", "Disabled for FFXIV", Severity::Info,
                "Disabling Fullscreen Optimizations can reduce flip-model/VRR compatibility in Borderless Windowed."});
        }
    }

    // 5. Third-party overlay/hook detection (RTSS, Special K)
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
    audit_ffxiv_settings(ctx, r);

    // 10. Read-only GPU Driver Settings
    if (ctx.vendor_id == 0x10DE)
        audit_nvidia_drs_readonly(ctx, r);
    else if (ctx.vendor_id == 0x1002)
        audit_amd_readonly(ctx, r);
    else if (ctx.vendor_id == 0x8086)
        audit_intel_readonly(ctx, r);

    unsigned warns = 0;
    for (const auto &c : r.checks) {
        if (c.severity == Severity::Warn)
            ++warns;
    }
    r.warnings = warns;
    return r;
}

} // namespace detail

struct AuditWorker {
    std::mutex mutex;
    std::condition_variable cv;
    std::thread thread;
    Report cached;
    ULONGLONG last_tick = 0;
    AuditContext last_ctx{};
    AuditContext pending_ctx{};
    bool pending = false;
    bool stop = false;

    void ensure_started() {
        if (!thread.joinable() && !stop) {
            thread = std::thread([this] { run(); });
        }
    }
    void run() {
        for (;;) {
            AuditContext job;
            {
                std::unique_lock lock(mutex);
                cv.wait(lock, [this] { return stop || pending; });
                if (stop)
                    return;
                job = pending_ctx;
                pending = false;
            }
            Report next;
            try {
                next = detail::run_audit_sync(job);
            } catch (...) {
                next.vendor_id = job.vendor_id;
                detail::populate_vendor_tips(job.vendor_id, next);
            }
            {
                std::lock_guard lock(mutex);
                cached = std::move(next);
            }
        }
    }
    void shutdown() {
        if (process_shutting_down())
            return;
        std::thread to_join;
        {
            std::lock_guard lock(mutex);
            stop = true;
            pending = false;
            to_join = std::move(thread);
        }
        cv.notify_all();
        if (to_join.joinable())
            to_join.join();
    }
};

inline AuditWorker &worker() {
    static auto *w = new AuditWorker{};
    return *w;
}

inline void shutdown() {
    worker().shutdown();
}

// Non-blocking snapshot API: refreshes on a single joinable background worker so
// NvAPI_DRS_LoadSettings + registry/file I/O never stall the Present/ImGui thread
// and shutdown() cleanly joins before DLL unload or process exit.
inline Report audit(const AuditContext &ctx) {
    auto &w = worker();
    std::lock_guard lock(w.mutex);
    if (w.cached.vendor_name == "Unknown" && ctx.vendor_id != 0)
        detail::populate_vendor_tips(ctx.vendor_id, w.cached);

    const ULONGLONG now = GetTickCount64();
    const bool state_changed = ctx.vendor_id != w.last_ctx.vendor_id || ctx.fg_enabled != w.last_ctx.fg_enabled ||
                               ctx.fg_backend != w.last_ctx.fg_backend ||
                               ctx.has_xiv_fps_cap != w.last_ctx.has_xiv_fps_cap ||
                               ctx.vsync_overridden != w.last_ctx.vsync_overridden ||
                               ctx.vsync_conflict != w.last_ctx.vsync_conflict ||
                               ctx.exclusive_fullscreen != w.last_ctx.exclusive_fullscreen ||
                               ctx.nr_enabled != w.last_ctx.nr_enabled ||
                               ctx.hdr_enabled != w.last_ctx.hdr_enabled ||
                               ctx.dlss_enabled != w.last_ctx.dlss_enabled ||
                               ctx.live_upscaler_mode != w.last_ctx.live_upscaler_mode ||
                               ctx.live_drs_enabled != w.last_ctx.live_drs_enabled;
    const bool need_refresh = ctx.force_refresh || state_changed || w.last_tick == 0 || (now - w.last_tick) >= 10000;
    if (need_refresh && !w.stop) {
        w.last_tick = now;
        w.last_ctx = ctx;
        w.pending_ctx = ctx;
        w.pending = true;
        w.ensure_started();
        w.cv.notify_one();
    }
    return w.cached;
}

} // namespace xivrender::system_audit
