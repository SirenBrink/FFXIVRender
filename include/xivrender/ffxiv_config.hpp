#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include "utf8_path.hpp"
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace xivrender::ffxiv_config {

// Read-only snapshot of relevant FFXIV.cfg settings.
struct Snapshot {
    bool loaded = false;
    std::string path;

    bool has_upscale_type = false;
    int upscale_type = -1; // FFXIV.cfg: 0 = FSR, 1 = DLSS

    bool has_fps = false;
    int fps = -1; // 0 = None, 1 = 1/1, 2 = 1/2, 3 = 1/4 (or exact cap depending on patch)

    bool has_fps_inactive = false;
    int fps_inactive = -1;

    bool has_screen_mode = false;
    int screen_mode = -1; // 0 = Windowed, 1 = Fullscreen, 2 = Borderless Windowed

    bool has_drs_type = false;
    int drs_type = -1; // 0 = Off, 1 = On

    bool has_drs_threshold = false;
    int drs_threshold = -1;

    bool has_drs_cutscene = false;
    int drs_cutscene = -1;

    bool has_gamma = false;
    int gamma = -1;

    bool has_tex_filter = false;
    int tex_filter = -1;

    bool has_tex_aniso = false;
    int tex_aniso = -1;

    bool has_lod_type = false;
    int lod_type = -1;
};

namespace detail {

inline bool parse_int_token(std::string_view sv, int &out) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r'))
        sv.remove_prefix(1);
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r'))
        sv.remove_suffix(1);
    if (sv.empty())
        return false;
    std::string tmp(sv);
    char *end = nullptr;
    const long v = std::strtol(tmp.c_str(), &end, 10);
    if (end == tmp.c_str() || (*end != '\0' && *end != ' ' && *end != '\t'))
        return false;
    out = static_cast<int>(v);
    return true;
}

inline std::filesystem::path find_ffxiv_cfg_path() {
    struct PathCache {
        std::mutex mutex;
        std::filesystem::path cached_path;
        bool resolved = false;
    };
    static auto &cache = *new PathCache{};
    std::lock_guard lock(cache.mutex);
    if (cache.resolved && !cache.cached_path.empty()) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(cache.cached_path, ec))
            return cache.cached_path;
    }
    const auto free_task_mem = [](PWSTR raw) {
        if (!raw) return;
        HMODULE combase = GetModuleHandleW(L"combase.dll");
        if (!combase) combase = LoadLibraryExW(L"combase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        HMODULE ole = combase ? combase : GetModuleHandleW(L"ole32.dll");
        if (!ole) ole = LoadLibraryExW(L"ole32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (ole) {
            using FreeFn = void(WINAPI *)(LPVOID);
            if (auto free_fn = reinterpret_cast<FreeFn>(GetProcAddress(ole, "CoTaskMemFree")))
                free_fn(raw);
        }
    };
    const std::filesystem::path rel = std::filesystem::path(L"My Games") /
                                      L"FINAL FANTASY XIV - A Realm Reborn" / L"FFXIV.cfg";
    std::vector<std::filesystem::path> candidates;
    HMODULE shell32 = GetModuleHandleW(L"shell32.dll");
    if (!shell32) shell32 = LoadLibraryExW(L"shell32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (shell32) {
        using KnownFolderFn = HRESULT(WINAPI *)(REFKNOWNFOLDERID, DWORD, HANDLE, PWSTR *);
        if (auto fn = reinterpret_cast<KnownFolderFn>(GetProcAddress(shell32, "SHGetKnownFolderPath"))) {
            PWSTR raw = nullptr;
            if (SUCCEEDED(fn(FOLDERID_Documents, 0, nullptr, &raw)) && raw) {
                candidates.push_back(std::filesystem::path(raw) / rel);
                free_task_mem(raw);
            }
        }
    }
    // Fallbacks for split OneDrive / local Documents setups.
    wchar_t env[32768]{};
    DWORD len = GetEnvironmentVariableW(L"USERPROFILE", env, DWORD(std::size(env)));
    if (len && len < std::size(env)) {
        const std::filesystem::path profile(std::wstring(env, len));
        candidates.push_back(profile / L"Documents" / rel);
        candidates.push_back(profile / L"OneDrive" / L"Documents" / rel);
    }
    std::error_code ec;
    for (const auto &c : candidates) {
        if (std::filesystem::is_regular_file(c, ec) && !ec) {
            cache.cached_path = c;
            cache.resolved = true;
            return cache.cached_path;
        }
        ec.clear();
    }
    cache.resolved = true;
    return candidates.empty() ? std::filesystem::path{} : candidates.front();
}

} // namespace detail

// Pure string parser suitable for unit tests and live file reading.
inline Snapshot parse_string(std::string_view text) {
    Snapshot s;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t eol = text.find('\n', pos);
        std::string_view line = (eol == std::string_view::npos) ? text.substr(pos) : text.substr(pos, eol - pos);
        pos = (eol == std::string_view::npos) ? text.size() : (eol + 1);
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t'))
            line.remove_prefix(1);
        if (line.empty() || line.front() == '<' || line.front() == '#')
            continue;
        std::size_t sep = line.find_first_of(" \t");
        if (sep == std::string_view::npos)
            continue;
        const std::string_view key = line.substr(0, sep);
        int val = 0;
        if (!detail::parse_int_token(line.substr(sep + 1), val))
            continue;
        if (key == "GraphicsRezoUpscaleType") {
            s.has_upscale_type = true;
            s.upscale_type = val;
        } else if (key == "Fps") {
            s.has_fps = true;
            s.fps = val;
        } else if (key == "FPSInActive") {
            s.has_fps_inactive = true;
            s.fps_inactive = val;
        } else if (key == "ScreenMode") {
            s.has_screen_mode = true;
            s.screen_mode = val;
        } else if (key == "DynamicRezoType") {
            s.has_drs_type = true;
            s.drs_type = val;
        } else if (key == "DynamicRezoThreshold") {
            s.has_drs_threshold = true;
            s.drs_threshold = val;
        } else if (key == "DynamicRezoEnableCutScene") {
            s.has_drs_cutscene = true;
            s.drs_cutscene = val;
        } else if (key == "Gamma") {
            s.has_gamma = true;
            s.gamma = val;
        } else if (key == "TextureFilterQuality_DX11") {
            s.has_tex_filter = true;
            s.tex_filter = val;
        } else if (key == "TextureAnisotropicQuality_DX11") {
            s.has_tex_aniso = true;
            s.tex_aniso = val;
        } else if (key == "LodType_DX11") {
            s.has_lod_type = true;
            s.lod_type = val;
        }
    }
    s.loaded = s.has_upscale_type || s.has_fps || s.has_screen_mode || s.has_drs_type || s.has_gamma ||
               s.has_tex_filter || s.has_tex_aniso || s.has_lod_type;
    return s;
}

inline Snapshot read(bool force_refresh = false) {
    struct ReadCache {
        std::mutex mutex;
        Snapshot cached;
        FILETIME last_write{};
        bool have_write = false;
        ULONGLONG last_stat = 0;
    };
    static auto &rc = *new ReadCache{};

    std::lock_guard lock(rc.mutex);
    const ULONGLONG now = GetTickCount64();
    if (!force_refresh && rc.last_stat != 0 && (now - rc.last_stat) < 5000)
        return rc.cached;
    rc.last_stat = now;

    const auto path = detail::find_ffxiv_cfg_path();
    if (path.empty())
        return rc.cached;

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad))
        return rc.cached;

    if (!force_refresh && rc.have_write && fad.ftLastWriteTime.dwLowDateTime == rc.last_write.dwLowDateTime &&
        fad.ftLastWriteTime.dwHighDateTime == rc.last_write.dwHighDateTime)
        return rc.cached;

    std::ifstream in(path, std::ios::binary);
    if (!in)
        return rc.cached;
    std::ostringstream buf;
    buf << in.rdbuf();
    Snapshot next = parse_string(buf.str());
    next.path = xivrender::utf8_path(path);
    rc.cached = std::move(next);
    rc.last_write = fad.ftLastWriteTime;
    rc.have_write = true;
    return rc.cached;
}

} // namespace xivrender::ffxiv_config
