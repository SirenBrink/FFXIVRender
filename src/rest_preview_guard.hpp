// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <MinHook.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace preview_guard {
thread_local unsigned private_depth=0;
inline std::atomic<bool> ready{false};
inline std::atomic<bool> suppressed_for_lightwarden{false};
inline std::atomic<int> lightwarden_on_disk{-1};
inline std::atomic<uint64_t> suppressed{0};
inline std::atomic<uint64_t> forwarded{0};
inline std::atomic<HMODULE> owner{nullptr};

inline bool addon_disabled_in_reshade_ini(const std::filesystem::path &dir, const std::string &needle_lower) {
    std::ifstream in(dir / L"ReShade.ini");
    if (!in.is_open())
        return false;
    bool in_addon_section = false;
    std::string line;
    while (std::getline(in, line)) {
        const auto start = line.find_first_not_of(" \t\r\n");
        if (start == std::string::npos || line[start] == ';' || line[start] == '#')
            continue;
        if (line[start] == '[') {
            const auto end = line.find(']', start + 1);
            std::string sec = end != std::string::npos ? line.substr(start + 1, end - start - 1) : std::string{};
            for (char &c : sec) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            in_addon_section = (sec == "addon");
            continue;
        }
        if (!in_addon_section)
            continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string key = line.substr(start, eq - start);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
        for (char &c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (key == "disabledaddons") {
            std::string val = line.substr(eq + 1);
            for (char &c : val) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return val.find(needle_lower) != std::string::npos;
        }
    }
    return false;
}

inline bool lightwarden_loaded() {
    if (suppressed_for_lightwarden.load(std::memory_order_relaxed))
        return true;
    if (GetModuleHandleW(L"Lightwarden.addon64") != nullptr ||
        GetModuleHandleW(L"Lightwarden.addon") != nullptr) {
        suppressed_for_lightwarden.store(true, std::memory_order_release);
        return true;
    }
    // ReShade may load REST before Lightwarden depending on directory order.
    // Check once whether Lightwarden.addon64 is present and enabled on disk.
    int disk = lightwarden_on_disk.load(std::memory_order_relaxed);
    if (disk < 0) {
        disk = 0;
        HMODULE self = nullptr;
        wchar_t path[32768]{};
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&lightwarden_loaded), &self) &&
            GetModuleFileNameW(self, path, 32768)) {
            const auto dir = std::filesystem::path(path).parent_path();
            std::error_code ec;
            const bool exists = std::filesystem::is_regular_file(dir / L"Lightwarden.addon64", ec) ||
                                std::filesystem::is_regular_file(dir / L"Lightwarden.addon", ec);
            if (exists && !addon_disabled_in_reshade_ini(dir, "lightwarden"))
                disk = 1;
        }
        lightwarden_on_disk.store(disk, std::memory_order_release);
    }
    if (disk != 0) {
        suppressed_for_lightwarden.store(true, std::memory_order_release);
        return true;
    }
    return false;
}
inline std::mutex mutex;
inline std::vector<void*> callbacks;
inline std::vector<void(*)()> resetters;
inline std::array<void*,3> exports{};
using Register=void(*)(reshade::addon_event,void*);
using Overlay=void(*)(const char*,void(*)(reshade::api::effect_runtime*));
using Unregister=void(*)(void*);
inline Register original_register=nullptr;
inline Overlay original_overlay=nullptr;
inline Unregister original_unregister=nullptr;

// REST owns one set of game buffers. Capture tools briefly create a D3D12
// device inside this D3D11 host. Its teardown cannot release those buffers.
template<class... Args> bool foreign_device(Args...) { return false; }
inline bool foreign_device(reshade::api::device *device) {
    return device && device->get_api() != reshade::api::device_api::d3d11;
}
bool from_rest(void* address){
    HMODULE module=nullptr;wchar_t path[32768]{};
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(address),&module)||!GetModuleFileNameW(module,path,32768))return false;
    auto name=wcsrchr(path,L'\\');name=name?name+1:path;
    std::wstring lower(name);
    for(wchar_t &ch:lower) ch=static_cast<wchar_t>(std::towlower(ch));
    if(lower.find(L"shadertoggler")==std::wstring::npos)return false;
    owner=module;return true;
}

// Detour the registered function itself: ReShade keeps its original callback
// pointer, owner attribution, ordering and unregister behavior. Only callbacks
// from REST are guarded, and only inside an addon-owned preview operation.
template<class> struct Bank;
template<class R,class... A> struct Bank<R(*)(A...)>{
    using Fn=R(*)(A...);
    inline static std::array<std::atomic<Fn>,32> originals{};
    inline static size_t count=0;
    template<size_t I> static R call(A... args){
        if(private_depth || foreign_device(args...) || lightwarden_loaded()){++suppressed;if constexpr(!std::is_void_v<R>)return R{};else return;}
        if(auto fn=originals[I].load()){++forwarded;return fn(std::forward<A>(args)...);}
        if constexpr(!std::is_void_v<R>)return R{};
    }
    template<size_t... I>static constexpr auto entries(std::index_sequence<I...>){return std::array<Fn,sizeof...(I)>{&call<I>...};}
    static void reset(){
        for(size_t i=0;i<count;++i)originals[i].store(nullptr);
        count=0;
    }
    static bool attach(void* address){
        constexpr auto wrappers=entries(std::make_index_sequence<32>{});
        if(count==wrappers.size())return false;
        void* trampoline=nullptr;
        if(MH_CreateHook(address,reinterpret_cast<void*>(wrappers[count]),&trampoline)!=MH_OK)return false;
        originals[count]=reinterpret_cast<Fn>(trampoline);
        if(MH_EnableHook(address)!=MH_OK){originals[count]=nullptr;MH_RemoveHook(address);return false;}
        if(count==0 && std::find(resetters.begin(),resetters.end(),&reset)==resetters.end())resetters.push_back(&reset);
        ++count;callbacks.push_back(address);return true;
    }
};
template<class Fn>void protect(void* callback){
    std::lock_guard lock(mutex);
    if(std::find(callbacks.begin(),callbacks.end(),callback)!=callbacks.end())return;
    if(!Bank<Fn>::attach(callback)){
        ready=false;reshade::log::message(reshade::log::level::error,"Preview REST guard could not protect a callback; private preview runtime creation blocked.");
    }
}
void register_event(reshade::addon_event event,void* callback){
    if(from_rest(callback)){
        // Lightwarden loads alphabetically before REST and provides its own pre-UI
        // ReShade pass. Drop REST registrations automatically so users never need
        // to manually disable/rename REST or restart the game.
        if(lightwarden_loaded()){
            static std::atomic<bool> logged{false};
            if(!logged.exchange(true,std::memory_order_relaxed))
                reshade::log::message(reshade::log::level::info,
                    "XIVRenderPhase: Lightwarden detected; automatically disabling ReshadeEffectShaderToggler (REST) for this session.");
            ++suppressed;
            return;
        }
        switch(event){
#define GUARD(e) case reshade::addon_event::e:protect<reshade::addon_event_traits<reshade::addon_event::e>::decl>(callback);break
        GUARD(init_device);GUARD(destroy_device);
        GUARD(init_effect_runtime);GUARD(destroy_effect_runtime);
        GUARD(reshade_present);GUARD(reshade_begin_effects);GUARD(reshade_finish_effects);
        GUARD(reshade_reloaded_effects);GUARD(reshade_set_uniform_value);GUARD(reshade_set_technique_state);
        GUARD(reshade_overlay);GUARD(reshade_screenshot);GUARD(reshade_render_technique);
        GUARD(reshade_set_effects_state);GUARD(reshade_set_current_preset_path);GUARD(reshade_reorder_techniques);
        GUARD(reshade_open_overlay);GUARD(reshade_overlay_uniform_variable);GUARD(reshade_overlay_technique);
#undef GUARD
        default:break;
        }
    }
    original_register(event,callback);
}
void register_overlay(const char* name,void(*callback)(reshade::api::effect_runtime*)){
    if(from_rest(reinterpret_cast<void*>(callback))){
        if(lightwarden_loaded()){++suppressed;return;}
        protect<decltype(callback)>(reinterpret_cast<void*>(callback));
    }
    original_overlay(name,callback);
}
void remove_callbacks(){
    std::lock_guard lock(mutex);
    for(auto target:callbacks){MH_DisableHook(target);MH_RemoveHook(target);}
    for(auto reset:resetters)reset();
    callbacks.clear();owner=nullptr;
}
void unregister_addon(void* module){
    original_unregister(module);
    if(module==owner.load())remove_callbacks();
}
bool available(){
    const auto rest=GetModuleHandleW(L"ReshadeEffectShaderToggler.addon64");
    const auto other=GetModuleHandleW(L"ReshadeEffectShaderToggler.addon");
    return ready&&(!rest||owner==rest)&&(!other||owner==other);
}
bool initialize(HMODULE host){
    const auto status=MH_Initialize();if(status!=MH_OK&&status!=MH_ERROR_ALREADY_INITIALIZED)return false;
    exports={reinterpret_cast<void*>(GetProcAddress(host,"ReShadeRegisterEvent")),
        reinterpret_cast<void*>(GetProcAddress(host,"ReShadeRegisterOverlay")),
        reinterpret_cast<void*>(GetProcAddress(host,"ReShadeUnregisterAddon"))};
    if(!exports[0]||!exports[1]||!exports[2]){exports={};return false;}
    const std::array<void*,3> replacements{
        reinterpret_cast<void*>(&register_event),
        reinterpret_cast<void*>(&register_overlay),
        reinterpret_cast<void*>(&unregister_addon)};
    const std::array<void**,3> originals{
        reinterpret_cast<void**>(&original_register),
        reinterpret_cast<void**>(&original_overlay),
        reinterpret_cast<void**>(&original_unregister)};
    size_t created=0;
    for(;created<exports.size();++created)
        if(MH_CreateHook(exports[created],replacements[created],originals[created])!=MH_OK)break;
    bool ok=created==exports.size();
    if(ok)for(auto target:exports)if(MH_EnableHook(target)!=MH_OK){ok=false;break;}
    if(!ok){
        for(size_t i=0;i<created;++i){MH_DisableHook(exports[i]);MH_RemoveHook(exports[i]);*originals[i]=nullptr;}
        exports={};return false;
    }
    ready=true;return true;
}
void shutdown(){
    ready=false;remove_callbacks();
    for(auto target:exports)if(target){MH_DisableHook(target);MH_RemoveHook(target);}
    exports={};original_register=nullptr;original_overlay=nullptr;original_unregister=nullptr;
}
}
