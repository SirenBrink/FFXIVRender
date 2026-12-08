#pragma once
#include <windows.h>
#include <dxgiformat.h>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>

namespace xivrender::lightwarden {

// Detects whether Lightwarden.addon64 is loaded in the current process.
// Uses module presence only (no dependency on Lightwarden's internal layouts).
inline bool present() {
    static std::atomic<int> cached{-1};
    const int v = cached.load(std::memory_order_relaxed);
    if (v >= 0)
        return v != 0;
    const bool found = GetModuleHandleW(L"Lightwarden.addon64") != nullptr ||
                       GetModuleHandleW(L"Lightwarden.addon") != nullptr;
    if (found)
        cached.store(1, std::memory_order_relaxed);
    return found;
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
    if (token == "0" || token == "off" || token == "false" || token == "no" || token == "tripped")
        return false;
    return true;
}

// Lightwarden writes these startup marker files beside ffxiv_dx11.exe when its
// own DLSS controls or own 10-bit/HDR10 swapchain are enabled for this launch.
inline bool dlss_controls_requested(const std::filesystem::path &game_dir) {
    return present() && marker_enabled(game_dir / L"Lightwarden-dlss-probe.txt");
}

inline bool hdr_swapchain_requested(const std::filesystem::path &game_dir) {
    return present() && marker_enabled(game_dir / L"Lightwarden-backbuffer.txt");
}

namespace detail {
inline std::atomic<bool> g_dlss_yielded{false};
inline std::atomic<bool> g_hdr_deferred{false};
} // namespace detail

inline void set_dlss_yielded(bool v) { detail::g_dlss_yielded.store(v, std::memory_order_release); }
inline bool dlss_yielded() { return detail::g_dlss_yielded.load(std::memory_order_acquire); }

inline void set_hdr_deferred(bool v) { detail::g_hdr_deferred.store(v, std::memory_order_release); }
inline bool hdr_deferred() { return detail::g_hdr_deferred.load(std::memory_order_acquire); }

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
