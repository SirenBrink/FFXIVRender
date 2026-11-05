#pragma once
// Test executables only. Reproduce a system loader that rejects the default
// factory but can load the Agility SDK. Never compiled into the addon.
#include <d3d12.h>
#include <MinHook.h>
#include <iostream>
#include <stdexcept>

namespace private_factory_fixture {
inline decltype(&D3D12GetInterface) original = nullptr;
inline unsigned rejected = 0, configurations = 0;
inline bool fail_configuration = false;
inline HRESULT system_result = E_NOINTERFACE;
inline HRESULT WINAPI get(REFCLSID clsid, REFIID iid, void **out) {
    if (clsid == CLSID_D3D12DeviceFactory) {
        ++rejected;
        *out = nullptr;
        return system_result;
    }
    if (clsid == CLSID_D3D12SDKConfiguration) {
        ++configurations;
        if (fail_configuration) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
    }
    return original(clsid, iid, out);
}
inline void enable() {
    if (original)
        return;
    auto status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED)
        throw std::runtime_error("Cannot initialize factory fault fixture");
    const auto module = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto target = module ? GetProcAddress(module, "D3D12GetInterface") : nullptr;
    if (!target ||
        MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<void *>(&get),
                      reinterpret_cast<void **>(&original)) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void *>(target)) != MH_OK)
        throw std::runtime_error("Cannot install factory fault fixture");
    std::cout << "Simulating system factory E_NOINTERFACE; using the real Agility loader\n";
}
inline void from_environment() {
    wchar_t value[2]{};
    if (GetEnvironmentVariableW(L"XIVRENDER_TEST_FACTORY_FALLBACK", value, 2) == 1 && value[0] == L'1')
        enable();
}
} // namespace private_factory_fixture
