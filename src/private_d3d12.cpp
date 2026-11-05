#include "xivrender/private_d3d12.hpp"
#include <iomanip>
#include <sstream>

namespace xivrender::private_d3d12 {
namespace {
std::string code(HRESULT value) {
    std::ostringstream out;
    out << "0x" << std::hex << std::setw(8) << std::setfill('0') << unsigned(value);
    return out.str();
}
} // namespace

std::filesystem::path runtime_directory() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&runtime_directory), &module))
        return {};
    std::wstring path(32768, L'\0');
    const auto size = GetModuleFileNameW(module, path.data(), DWORD(path.size()));
    if (!size || size >= path.size())
        return {};
    path.resize(size);
    return std::filesystem::path(path).parent_path() / L"XIVRender/runtime/d3d12";
}

bool factory(Microsoft::WRL::ComPtr<ID3D12DeviceFactory> &out, std::string &error,
             const std::filesystem::path &directory) {
    out.Reset();
    error.clear();
    // Keep the loader alive across private devices and quarantined GPU work.
    // Do not call FreeUnusedSDKs: other addons may own objects from that SDK.
    static const HMODULE runtime = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto get =
        runtime ? reinterpret_cast<decltype(&D3D12GetInterface)>(GetProcAddress(runtime, "D3D12GetInterface"))
                : nullptr;
    HRESULT result = get ? get(CLSID_D3D12DeviceFactory, IID_PPV_ARGS(&out)) : E_NOINTERFACE;
    if (SUCCEEDED(result) && out)
        return true;
    out.Reset();
    const std::string system_error = "System D3D12 factory " + code(result);
    // Do not obscure real allocation/device failures with a different runtime.
    if (result != E_NOINTERFACE && result != REGDB_E_CLASSNOTREG && result != E_NOTIMPL) {
        error = system_error;
        return false;
    }
    Microsoft::WRL::ComPtr<ID3D12SDKConfiguration1> configuration;
    result = get ? get(CLSID_D3D12SDKConfiguration, IID_PPV_ARGS(&configuration)) : E_NOINTERFACE;
    if (FAILED(result) || !configuration) {
        error = system_error + "; independent runtime loader unavailable (" + code(result) +
                "). This Windows Direct3D loader cannot load the packaged compatibility runtime.";
        return false;
    }
    const auto path = directory.empty() ? runtime_directory() : directory;
    std::error_code ec;
    if (path.empty() || !path.is_absolute() ||
        !std::filesystem::is_regular_file(path / L"D3D12Core.dll", ec)) {
        error = system_error + "; missing XIVRender/runtime/d3d12/D3D12Core.dll. "
                               "Reinstall the complete XIVRender update, including its runtime folder.";
        return false;
    }
    // The API takes an ANSI directory. Use a short path for names outside the
    // system codepage where available; never silently replace path characters.
    std::wstring wide = path.wstring();
    const auto short_size = GetShortPathNameW(wide.c_str(), nullptr, 0);
    if (short_size) {
        std::wstring shorter(short_size, L'\0');
        const auto size = GetShortPathNameW(wide.c_str(), shorter.data(), short_size);
        if (size && size < short_size) {
            shorter.resize(size);
            wide = std::move(shorter);
        }
    }
    wide += L'\\';
    const bool utf8 = GetACP() == CP_UTF8;
    BOOL replaced = FALSE;
    const auto size = WideCharToMultiByte(CP_ACP, utf8 ? WC_ERR_INVALID_CHARS : WC_NO_BEST_FIT_CHARS,
                                          wide.c_str(), -1, nullptr, 0, nullptr, utf8 ? nullptr : &replaced);
    std::string encoded(size > 0 ? size : 0, '\0');
    if (!size ||
        !WideCharToMultiByte(CP_ACP, utf8 ? WC_ERR_INVALID_CHARS : WC_NO_BEST_FIT_CHARS, wide.c_str(), -1,
                             encoded.data(), size, nullptr, utf8 ? nullptr : &replaced) ||
        replaced) {
        error = system_error + "; compatibility runtime path cannot be represented by the Windows loader";
        return false;
    }
    result = configuration->CreateDeviceFactory(619, encoded.c_str(), IID_PPV_ARGS(&out));
    if (FAILED(result) || !out) {
        out.Reset();
        error = system_error + "; packaged Agility 619 factory " + code(result);
        return false;
    }
    return true;
}
} // namespace xivrender::private_d3d12
