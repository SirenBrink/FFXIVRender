#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace xivrender {
// Returns true when Windows is terminating the process (DLL_PROCESS_DETACH /
// ExitProcess under loader lock). Joining worker threads, calling FreeLibrary,
// or running MinHook SuspendThread freezes during process shutdown deadlocks
// or crashes co-loaded runtimes such as Dalamud (.NET CLR).
inline bool process_shutting_down() noexcept {
    using Fn = BOOLEAN(NTAPI *)();
    static const auto fn = []() -> Fn {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll ? reinterpret_cast<Fn>(GetProcAddress(ntdll, "RtlDllShutdownInProgress")) : nullptr;
    }();
    return fn && fn() != 0;
}
} // namespace xivrender
