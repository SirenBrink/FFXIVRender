#include "xivrender/local_dlss.hpp"
#include "xivrender/nvidia_sr_settings.hpp"
#include <MinHook.h>
#include <cassert>
#include <iostream>
#include <fstream>
#include <thread>
#include <vector>

int wmain(int argc, wchar_t **argv) {
    using namespace xivrender::local_dlss;
    const auto root = L"C:\\ProgramData\\NVIDIA\\NGX\\models\\dlss\\versions";
    assert(cache_request(L"c:/programdata/nvidia/ngx/models//dlss/versions/20318480/files/160_E658700.bin", root));
    assert(cache_request(L"\\??\\C:\\ProgramData\\NVIDIA\\NGX\\models\\dlss\\versions\\65644\\files\\160_B9CB0B8.bin", root));
    for (const auto *suffix : {L"-other/20318480/files/160_E658700.bin", L"/../dlssd/1/files/a.bin",
                               L"/1/files/../a.bin", L"/1/files/a.dll", L"/1/files/a.bin:stream",
                               L"/1/files/a/b.bin", L"/x/files/a.bin"})
        assert(!cache_request(std::wstring(root) + suffix, root));
    assert(!cache_request(L"C:/ProgramData/NVIDIA/NGX/models/dlssd/versions/1/files/a.bin", root));
    // Capture helpers may load libraries on threads with small reserved stacks.
    const auto match = +[](void *) -> DWORD {
        return cache_request(L"C:/test/1/files/Test.BIN", L"C:/test") &&
               !cache_request(L"graphics-hook64.dll", L"C:/test") ? 0u : 1u;
    };
    HANDLE worker = CreateThread(nullptr, 64 * 1024, match, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    assert(worker && WaitForSingleObject(worker, 5000) == WAIT_OBJECT_0);
    DWORD result = 1;
    assert(GetExitCodeThread(worker, &result) && result == 0);
    CloseHandle(worker);
    NVDRS_SETTING setting{}; setting.version = NVDRS_SETTING_VER;
    setting.settingId = NGX_DLSS_SR_OVERRIDE_ID; setting.settingType = NVDRS_DWORD_TYPE;
    setting.u32CurrentValue = 1; setting.u32PredefinedValue = 17;
    assert(filter_sr_setting(NVAPI_OK, setting.settingId, &setting) && setting.u32CurrentValue == 0);
    assert(setting.u32PredefinedValue == 17);
    setting.settingId = NGX_DLSS_SR_MODE_ID; setting.u32CurrentValue = 4;
    assert(filter_sr_setting(NVAPI_OK, setting.settingId, &setting) && setting.u32CurrentValue == 3);
    setting.settingId = VSYNCMODE_ID; setting.u32CurrentValue = 42;
    assert(!filter_sr_setting(NVAPI_OK, setting.settingId, &setting) && setting.u32CurrentValue == 42);
    setting.settingId = NGX_DLSS_SR_OVERRIDE_ID;
    assert(!filter_sr_setting(NVAPI_ERROR, setting.settingId, &setting) && setting.u32CurrentValue == 42);
    setting.version = 0;
    assert(!filter_sr_setting(NVAPI_OK, setting.settingId, &setting));
    assert(argc == 2 || argc == 3);
    const bool late = argc == 3 && std::wstring_view(argv[2]) == L"--late";
    const bool missing = argc == 3 && !late;
    const auto fixture = std::filesystem::absolute(argv[1]);
    const auto temp = std::filesystem::temp_directory_path() / (L"xivrender-local-" + std::to_wstring(GetCurrentProcessId()));
    const auto local = missing ? temp / L"nvngx_dlss.dll" : fixture;
    const auto cache = temp / L"dlss/versions";
    const auto cached = cache / L"20318480/files/160_E658700.bin";
    const auto unrelated = temp / L"dlssd/versions/20318480/files/160_E658700.bin";
    std::filesystem::create_directories(cached.parent_path());
    std::filesystem::create_directories(unrelated.parent_path());
    std::filesystem::copy_file(fixture, cached);
    std::filesystem::copy_file(fixture, unrelated);
    if (missing) std::filesystem::copy_file(fixture, local);
    assert(MH_Initialize() == MH_OK);
    std::string error;
    assert(!start(temp / L"missing.dll", cache, error));
    if (late) {
        const auto existing = LoadLibraryExW(cached.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        assert(existing);
        assert(!start(local, cache, error) && error.find("loaded before") != std::string::npos);
        const auto retained = LoadLibraryExW(cached.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        assert(existing == retained);
        FreeLibrary(retained); FreeLibrary(existing);
    } else {
    assert(start(local, cache, error));
    if (missing) {
        std::filesystem::remove(local);
        // A valid cached image exists, but the promised local image disappeared.
        // Never quietly run the cache after claiming local-only ownership.
        assert(!LoadLibraryExW(cached.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS));
        assert(status().find("failed=1") != std::string::npos);
    } else {
    const auto direct = LoadLibraryExW(local.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    const auto redirected = LoadLibraryExW(cached.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    assert(direct && redirected == direct);
    const auto other = LoadLibraryExW(unrelated.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    assert(other && other != direct);
    std::vector<std::thread> callers;
    for (unsigned i = 0; i < 4; ++i) callers.emplace_back([&] {
        for (unsigned j = 0; j < 16; ++j) {
            const auto loaded = LoadLibraryExW(cached.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            assert(loaded == direct); FreeLibrary(loaded);
        }
    });
    for (auto &caller : callers) caller.join();
    FreeLibrary(redirected);
    assert(GetProcAddress(direct, "NVSDK_NGX_D3D11_CreateFeature"));
    stop();
    const auto restored = LoadLibraryExW(cached.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    assert(restored && restored != direct);
    FreeLibrary(restored); FreeLibrary(other); FreeLibrary(direct);
    }
    }
    stop();
    assert(MH_Uninitialize() == MH_OK);
    // Remove only files created by this test; do not recurse through temp.
    std::filesystem::remove(cached); std::filesystem::remove(unrelated);
    for (auto p = cached.parent_path(); p != temp; p = p.parent_path()) std::filesystem::remove(p);
    for (auto p = unrelated.parent_path(); p != temp; p = p.parent_path()) std::filesystem::remove(p);
    std::filesystem::remove(temp);
    std::cout << "PASS: local SR redirect, unrelated provider preservation, load references and SR-only settings filter\n";
}
