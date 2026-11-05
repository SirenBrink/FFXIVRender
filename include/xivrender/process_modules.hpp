#pragma once
#include <windows.h>
#include <psapi.h>
#include <vector>
#include <new>

namespace xivrender {
// EnumProcessModules may succeed while returning only a prefix of the list.
// Never use that prefix to decide that a renderer or conflicting addon is absent.
template<class Query>
bool process_modules(std::vector<HMODULE> &modules, DWORD &error, Query query) {
    error = ERROR_SUCCESS;
    try {
        modules.resize(256);
        for (unsigned attempt = 0; attempt < 8; ++attempt) {
            DWORD bytes = 0;
            const auto capacity = DWORD(modules.size() * sizeof(HMODULE));
            if (!query(modules.data(), capacity, &bytes)) {
                error = GetLastError();
                modules.clear();
                return false;
            }
            if (bytes <= capacity) {
                if (bytes % sizeof(HMODULE)) { error = ERROR_INVALID_DATA; break; }
                modules.resize(bytes / sizeof(HMODULE));
                return true;
            }
            const auto count = (size_t(bytes) + sizeof(HMODULE) - 1) / sizeof(HMODULE);
            if (count > MAXDWORD / sizeof(HMODULE)) { error = ERROR_NOT_ENOUGH_MEMORY; break; }
            modules.resize(count);
        }
    } catch (const std::bad_alloc &) {
        error = ERROR_NOT_ENOUGH_MEMORY;
    }
    if (!error) error = ERROR_RETRY;
    modules.clear();
    return false;
}
inline bool process_modules(std::vector<HMODULE> &modules, DWORD &error) {
    return process_modules(modules, error, [](HMODULE *out, DWORD bytes, DWORD *needed) {
        return K32EnumProcessModules(GetCurrentProcess(), out, bytes, needed);
    });
}
} // namespace xivrender
