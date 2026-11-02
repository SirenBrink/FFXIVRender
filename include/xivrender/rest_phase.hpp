#pragma once
#include <windows.h>
#include <cstdint>
namespace xivrender::rest {
inline HMODULE phase_module() {
    // Retain this tiny phase observer while callbacks can refer to its exports.
    static HMODULE module = [] {
        HMODULE h = nullptr;
        GetModuleHandleExW(0, L"00_XIVRenderPhase.addon64", &h);
        return h;
    }();
    return module;
}
inline void begin(std::uint64_t frame) {
    using Fn = void(*)(std::uint64_t);
    static auto fn = reinterpret_cast<Fn>(GetProcAddress(phase_module(), "XIVRenderRestBegin"));
    if (fn) fn(frame);
}
inline std::uint64_t frame() {
    using Fn = std::uint64_t(*)();
    static auto fn = reinterpret_cast<Fn>(GetProcAddress(phase_module(), "XIVRenderRestFrame"));
    return fn ? fn() : 0;
}
}
