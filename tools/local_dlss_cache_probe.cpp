// Read-only real-cache test. Each cached request must resolve to the supplied
// DLL, without executing that cached model or changing any driver settings.
#include "xivrender/local_dlss.hpp"
#include "xivrender/nvidia_sr_settings.hpp"
#include <windows.h>
#include <MinHook.h>
#include <iostream>
#include <array>

int wmain(int argc, wchar_t **argv) {
    if (argc != 3 || MH_Initialize() != MH_OK) return 2;
    const auto local = std::filesystem::absolute(argv[1]);
    const auto cache = std::filesystem::absolute(argv[2]);
    const auto api = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    using Query = void *(__cdecl *)(unsigned);
    const auto query = api ? reinterpret_cast<Query>(GetProcAddress(api, "nvapi_QueryInterface")) : nullptr;
    if (!query) return 6;
    const auto init = reinterpret_cast<decltype(&NvAPI_Initialize)>(query(0x0150e828));
    const auto create = reinterpret_cast<decltype(&NvAPI_DRS_CreateSession)>(query(0x0694d52e));
    const auto destroy = reinterpret_cast<decltype(&NvAPI_DRS_DestroySession)>(query(0xdad9cff8));
    const auto settings = reinterpret_cast<decltype(&NvAPI_DRS_LoadSettings)>(query(0x375dbd6b));
    const auto base = reinterpret_cast<decltype(&NvAPI_DRS_GetBaseProfile)>(query(0xda8466a0));
    const auto get = reinterpret_cast<decltype(&NvAPI_DRS_GetSetting)>(query(0x73bf8338));
    NvDRSSessionHandle session{}; NvDRSProfileHandle profile{};
    if (!init || !create || !destroy || !settings || !base || !get || init() != NVAPI_OK ||
        create(&session) != NVAPI_OK || settings(session) != NVAPI_OK || base(session, &profile) != NVAPI_OK) return 7;
    const std::array<unsigned, 7> ids{NGX_DLAA_OVERRIDE_ID, NGX_DLSS_OVERRIDE_OPTIMAL_SETTINGS_ID,
        NGX_DLSS_SR_OVERRIDE_ID, NGX_DLSS_SR_MODE_ID, NGX_DLSS_SR_OVERRIDE_RENDER_PRESET_SELECTION_ID,
        NGX_DLSS_SR_OVERRIDE_SCALING_RATIO_ID, VSYNCMODE_ID};
    struct Read { NvAPI_Status result; NvU32 value; };
    auto read = [&](unsigned id) {
        NVDRS_SETTING value{}; value.version = NVDRS_SETTING_VER;
        const auto result = get(session, profile, id, &value);
        return Read{result, value.u32CurrentValue};
    };
    std::array<Read, ids.size()> before{};
    for (size_t i = 0; i < ids.size(); ++i) before[i] = read(ids[i]);
    std::string error;
    if (!xivrender::local_dlss::start(local, cache, error)) { std::cerr << error; return 3; }
    const auto model = LoadLibraryExW(local.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!model) return 4;
    unsigned tested = 0, failed = 0;
    unsigned checked_settings = 0;
    for (size_t i = 0; i < ids.size(); ++i) {
        const auto during = read(ids[i]);
        const auto expected = xivrender::local_dlss::application_sr_setting(ids[i]);
        if (during.result != before[i].result) ++failed;
        if (during.result == NVAPI_OK) {
            if (during.value != expected.value_or(before[i].value)) ++failed;
            if (expected) ++checked_settings;
        }
    }
    for (const auto &entry : std::filesystem::recursive_directory_iterator(cache)) {
        if (!entry.is_regular_file() || entry.path().extension() != L".bin") continue;
        const auto path = entry.path().native();
        const auto loaded = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        ++tested;
        if (loaded != model) ++failed;
        std::wcout << (loaded == model ? L"PASS " : L"FAIL ") << path << '\n';
        if (loaded) FreeLibrary(loaded);
    }
    std::cout << xivrender::local_dlss::status() << '\n';
    FreeLibrary(model);
    xivrender::local_dlss::stop();
    for (size_t i = 0; i < ids.size(); ++i) {
        const auto after = read(ids[i]);
        if (after.result != before[i].result || after.value != before[i].value) ++failed;
    }
    destroy(session); MH_Uninitialize();
    std::cout << "tested=" << tested << ", real SR settings checked=" << checked_settings << ", failures=" << failed << '\n';
    return tested && checked_settings && !failed ? 0 : 5;
}
