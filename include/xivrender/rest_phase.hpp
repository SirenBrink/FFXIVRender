#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
namespace xivrender::rest {
inline HMODULE phase_module() {
    // Retain this tiny phase observer once loaded, without permanently caching nullptr
    // if queried before ReShade loads 00_XIVRenderPhase.addon64.
    static std::atomic<HMODULE> module{nullptr};
    if (auto existing = module.load(std::memory_order_acquire))
        return existing;
    HMODULE h = nullptr;
    if (GetModuleHandleExW(0, L"00_XIVRenderPhase.addon64", &h) && h) {
        HMODULE expected = nullptr;
        if (!module.compare_exchange_strong(expected, h, std::memory_order_acq_rel)) {
            FreeLibrary(h);
            return expected;
        }
        return h;
    }
    return nullptr;
}
inline void begin(std::uint64_t frame) {
    using Fn = void(*)(std::uint64_t);
    static std::atomic<Fn> fn{nullptr};
    auto target = fn.load(std::memory_order_acquire);
    if (!target) {
        if (auto mod = phase_module()) {
            target = reinterpret_cast<Fn>(GetProcAddress(mod, "XIVRenderRestBegin"));
            if (target) fn.store(target, std::memory_order_release);
        }
    }
    if (target) target(frame);
}
inline std::uint64_t frame() {
    using Fn = std::uint64_t(*)();
    static std::atomic<Fn> fn{nullptr};
    auto target = fn.load(std::memory_order_acquire);
    if (!target) {
        if (auto mod = phase_module()) {
            target = reinterpret_cast<Fn>(GetProcAddress(mod, "XIVRenderRestFrame"));
            if (target) fn.store(target, std::memory_order_release);
        }
    }
    return target ? target() : 0;
}
inline bool bridge_ready() {
    using Fn = bool(*)();
    if (auto mod = phase_module())
        if (auto fn = reinterpret_cast<Fn>(GetProcAddress(mod, "XIVRenderPreviewBridgeReady")))
            return fn();
    return false;
}
inline bool suppressed_for_lightwarden() {
    using Fn = bool(*)();
    if (auto mod = phase_module())
        if (auto fn = reinterpret_cast<Fn>(GetProcAddress(mod, "XIVRenderRestSuppressedForLightwarden")))
            return fn();
    return false;
}
}
