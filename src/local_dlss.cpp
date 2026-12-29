#include "xivrender/local_dlss.hpp"
#include "xivrender/dlss_identity.hpp"
#include "xivrender/nvidia_sr_settings.hpp"
#include "xivrender/process_modules.hpp"
#include <windows.h>
#include <winternl.h>
#include <MinHook.h>
#include <atomic>
#include <vector>

namespace xivrender::local_dlss {
namespace {
using Load = NTSTATUS(NTAPI *)(PWSTR, PULONG, PUNICODE_STRING, PHANDLE);
using GetSetting = NvAPI_Status(__cdecl *)(NvDRSSessionHandle, NvDRSProfileHandle, NvU32, NVDRS_SETTING *);
Load original_load = nullptr;
GetSetting original_setting = nullptr;
std::atomic<bool> active{false};
std::atomic<unsigned> redirected{0}, failed{0}, filtered{0};
std::atomic<LONG> last_error{0};
// Immutable once the hook is enabled; retained with the pinned addon.
std::wstring local_path, cache_path;
bool started = false, setting_hook = false;
std::string initial_status;
thread_local bool inside = false;
thread_local unsigned filter_bypass_depth = 0;

// Compare path components in place. This also runs on third-party loader
// threads, whose remaining stack can be much smaller than the game's.
bool separator(wchar_t c) noexcept { return c == L'/' || c == L'\\'; }
std::wstring_view component(std::wstring_view &path) noexcept {
    const auto n = path.find_first_of(L"/\\");
    const auto part = path.substr(0, n);
    path.remove_prefix(part.size());
    while (!path.empty() && separator(path.front())) path.remove_prefix(1);
    return part;
}
bool equal_ascii(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.size() != b.size()) return false;
    const auto lower = [](wchar_t c) { return c >= L'A' && c <= L'Z' ? c + (L'a' - L'A') : int(c); };
    for (size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != lower(b[i])) return false;
    return true;
}
std::wstring_view without_namespace(std::wstring_view path) noexcept {
    if (path.starts_with(L"\\\\?\\") || path.starts_with(L"\\??\\")) path.remove_prefix(4);
    return path;
}
NTSTATUS NTAPI load(PWSTR search, PULONG flags, PUNICODE_STRING name, PHANDLE module) {
    // Do not allocate, inspect files, log, acquire renderer locks, or initialize
    // NGX inside the Windows loader. Only rewrite a narrowly matched pathname.
    if (active.load(std::memory_order_acquire) && !inside && name && name->Buffer && module &&
        !(name->Length % sizeof(wchar_t)) &&
        cache_request({name->Buffer, name->Length / sizeof(wchar_t)}, cache_path)) {
        inside = true;
        UNICODE_STRING replacement{};
        replacement.Buffer = local_path.data();
        replacement.Length = USHORT(local_path.size() * sizeof(wchar_t));
        replacement.MaximumLength = replacement.Length + sizeof(wchar_t);
        // Use the supplied absolute filename and normal loader search, rather
        // than inheriting an alternate cached-model search path.
        const auto result = original_load(nullptr, flags, &replacement, module);
        inside = false;
        if (result >= 0) redirected.fetch_add(1, std::memory_order_relaxed);
        else { failed.fetch_add(1, std::memory_order_relaxed); last_error = result; }
        return result; // Do not silently fall back to a different model.
    }
    return original_load(search, flags, name, module);
}
NvAPI_Status __cdecl get_setting(NvDRSSessionHandle session, NvDRSProfileHandle profile,
                                  NvU32 id, NVDRS_SETTING *value) {
    const auto result = original_setting(session, profile, id, value);
    if (!filter_bypass_depth && active.load(std::memory_order_acquire) && filter_sr_setting(result, id, value))
        ++filtered;
    return result;
}
bool local_identity(const std::filesystem::path &path) {
    DWORD ignored = 0;
    const auto size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (!size) return false;
    std::vector<unsigned char> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return false;
    struct Translation { WORD language, codepage; };
    Translation *translations = nullptr; UINT bytes = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void **>(&translations), &bytes)) return false;
    for (unsigned i = 0; i < bytes / sizeof(Translation); ++i) {
        auto field = [&](const wchar_t *name) -> const wchar_t * {
            wchar_t key[128]{}; wchar_t *text = nullptr; UINT length = 0;
            swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\%s", translations[i].language, translations[i].codepage, name);
            return VerQueryValueW(data.data(), key, reinterpret_cast<void **>(&text), &length) &&
                text && length && !text[length-1] ? text : L"";
        };
        if (dlss_sr_metadata(field(L"OriginalFilename"), field(L"CompanyName"), field(L"InternalName"), field(L"ProductName"))) return true;
    }
    return false;
}
}
bool cache_request(std::wstring_view request, std::wstring_view root) noexcept {
    if (request.size() >= 32768 || root.size() >= 32768 || request.size() < 5 ||
        !equal_ascii(request.substr(request.size() - 4), L".bin")) return false;
    request = without_namespace(request);
    root = without_namespace(root);
    if (root.empty() || request.find(L'\0') != request.npos || root.find(L'\0') != root.npos) return false;
    while (!root.empty()) {
        if (!equal_ascii(component(request), component(root))) return false;
    }
    const auto version = component(request);
    if (version.empty()) return false;
    for (auto c : version) if (c < L'0' || c > L'9') return false;
    if (!equal_ascii(component(request), L"files") || request.size() <= 4) return false;
    for (auto c : request.substr(0, request.size() - 4))
        if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
              (c >= L'0' && c <= L'9') || c == L'_' || c == L'-')) return false;
    return true;
}
bool start(const std::filesystem::path &local, const std::filesystem::path &cache, std::string &error) {
    if (started) { error = initial_status; return active; }
    if (!local.is_absolute() || !cache.is_absolute() || local.native().size() >= 32767 || !local_identity(local)) {
        error = initial_status = "Local DLSS policy unavailable: supplied SR DLL missing or unrecognized"; return false;
    }
    std::vector<HMODULE> modules; DWORD scan_error = 0;
    if (!process_modules(modules, scan_error)) {
        error = initial_status = "Local DLSS policy: cannot verify existing runtime ownership"; return false;
    }
    for (auto module : modules) {
        wchar_t path[32768]{};
        const auto length = GetModuleFileNameW(module, path, DWORD(std::size(path)));
        if (length && length < std::size(path) && cache_request({path, length}, cache.native())) {
            error = initial_status = "Cached DLSS was loaded before XIVRender; retained for handle safety, restart required for local runtime ownership";
            return false;
        }
    }
    local_path = local.lexically_normal().native(); cache_path = cache.lexically_normal().native();
    const auto target = reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrLoadDll"));
    if (!target) { error = initial_status = "Local DLSS policy: loader entry unavailable"; return false; }
    auto result = MH_CreateHook(target, reinterpret_cast<void *>(&load), reinterpret_cast<void **>(&original_load));
    if (result != MH_OK) { error = initial_status = std::string("Local DLSS loader hook: ") + MH_StatusToString(result); return false; }
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&start), &self)) {
        MH_RemoveHook(target); error = initial_status = "Local DLSS policy could not retain callback lifetime"; return false;
    }
    // Install before NGX initialization. This only filters values returned to
    // this process; it never calls DRS_SetSetting/SaveSettings or writes profiles.
    const auto api = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    using Query = void *(__cdecl *)(unsigned);
    const auto query = api ? reinterpret_cast<Query>(GetProcAddress(api, "nvapi_QueryInterface")) : nullptr;
    auto setting_target = query ? query(0x73bf8338) : nullptr; // NVIDIA nvapi_interface.h
    if (setting_target && MH_CreateHook(setting_target, reinterpret_cast<void *>(&get_setting), reinterpret_cast<void **>(&original_setting)) == MH_OK) {
        if (MH_EnableHook(setting_target) == MH_OK) setting_hook = true;
        else MH_RemoveHook(setting_target);
    }
    active = true;
    result = MH_EnableHook(target);
    if (result != MH_OK) {
        active = false;
        MH_RemoveHook(target);
        // An already-enabled setting wrapper may be in flight: retain its
        // disabled/pass-through trampoline for the process lifetime.
        error = initial_status = std::string("Local DLSS loader activation: ") + MH_StatusToString(result);
        started = true;
        return false;
    }
    started = true;
    initial_status = "Supplied DLSS runtime preferred; NVIDIA cached SR loads redirected";
    if (!setting_hook) initial_status += "; NVIDIA SR setting-query hook unavailable";
    return true;
}
void stop() noexcept { active = false; }
FilterBypassGuard::FilterBypassGuard() noexcept { ++filter_bypass_depth; }
FilterBypassGuard::~FilterBypassGuard() noexcept { --filter_bypass_depth; }
std::string status() {
    return initial_status + "; redirected=" + std::to_string(redirected.load()) +
        "; failed=" + std::to_string(failed.load()) + "; last loader status=" + std::to_string(last_error.load()) +
        "; SR setting queries filtered=" + std::to_string(filtered.load());
}
}
