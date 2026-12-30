// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <MinHook.h>
#include "xivrender/minhook_batch.hpp"
#include "xivrender/process_shutdown.hpp"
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
inline std::atomic<uint64_t> rest_in_flight{0};
inline std::atomic<uint64_t> lw_in_flight{0};
inline std::atomic<uint64_t> export_in_flight{0};
inline std::atomic<HMODULE> owner{nullptr};
inline std::atomic<HMODULE> lw_owner{nullptr};
inline thread_local unsigned tl_rest_depth=0;
inline thread_local unsigned tl_lw_depth=0;

struct RestInFlightGuard {
    RestInFlightGuard() noexcept { ++tl_rest_depth; rest_in_flight.fetch_add(1, std::memory_order_acq_rel); }
    ~RestInFlightGuard() noexcept { rest_in_flight.fetch_sub(1, std::memory_order_acq_rel); --tl_rest_depth; }
};
struct LwInFlightGuard {
    LwInFlightGuard() noexcept { ++tl_lw_depth; lw_in_flight.fetch_add(1, std::memory_order_acq_rel); }
    ~LwInFlightGuard() noexcept { lw_in_flight.fetch_sub(1, std::memory_order_acq_rel); --tl_lw_depth; }
};
struct ExportInFlightGuard {
    ExportInFlightGuard() noexcept { export_in_flight.fetch_add(1, std::memory_order_acq_rel); }
    ~ExportInFlightGuard() noexcept { export_in_flight.fetch_sub(1, std::memory_order_acq_rel); }
};

inline bool addon_disabled_in_reshade_ini(const std::filesystem::path &dir, const std::string &needle_lower) {
    wchar_t exe_buf[32768]{};
    std::filesystem::path ini;
    std::error_code ec;
    const auto exe_len = GetModuleFileNameW(nullptr, exe_buf, DWORD(std::size(exe_buf)));
    if (exe_len && exe_len < std::size(exe_buf)) {
        const auto exe_dir = std::filesystem::path(std::wstring(exe_buf, exe_len)).parent_path();
        if (std::filesystem::is_regular_file(exe_dir / L"ReShade.ini", ec))
            ini = exe_dir / L"ReShade.ini";
    }
    if (ini.empty() && !dir.empty() && std::filesystem::is_regular_file(dir / L"ReShade.ini", ec))
        ini = dir / L"ReShade.ini";
    if (ini.empty())
        return false;
    std::ifstream in(ini, std::ios::binary);
    if (!in.is_open())
        return false;
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string text;
    if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xFF &&
        static_cast<unsigned char>(raw[1]) == 0xFE) {
        const auto *wptr = reinterpret_cast<const wchar_t *>(raw.data() + 2);
        const int wlen = static_cast<int>((raw.size() - 2) / 2);
        const int n = WideCharToMultiByte(CP_UTF8, 0, wptr, wlen, nullptr, 0, nullptr, nullptr);
        if (n > 0) {
            text.resize(n);
            WideCharToMultiByte(CP_UTF8, 0, wptr, wlen, text.data(), n, nullptr, nullptr);
        }
    } else if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
               static_cast<unsigned char>(raw[1]) == 0xBB && static_cast<unsigned char>(raw[2]) == 0xBF) {
        text = raw.substr(3);
    } else {
        text = std::move(raw);
    }
    bool in_addon_section = false;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto nl = text.find('\n', pos);
        std::string line = nl == std::string::npos ? text.substr(pos) : text.substr(pos, nl - pos);
        pos = nl == std::string::npos ? text.size() : (nl + 1);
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
    if (GetModuleHandleW(L"Lightwarden.addon64") != nullptr ||
        GetModuleHandleW(L"Lightwarden.addon") != nullptr) {
        suppressed_for_lightwarden.store(true, std::memory_order_release);
        return true;
    }
    // Check once whether Lightwarden is present & enabled on disk so early REST
    // registrations don't race alphabetical load order; do not permanently latch
    // suppressed_for_lightwarden unless Lightwarden actually loads into memory.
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
    return disk != 0;
}
inline std::mutex mutex;
inline std::vector<void*> callbacks;
inline std::vector<void*> lw_callbacks;
inline std::vector<void(*)()> resetters;
inline std::vector<void(*)()> lw_resetters;
inline std::vector<void*> pending_retire_rest;
inline std::vector<void(*)()> pending_reset_rest;
inline std::vector<void*> pending_retire_lw;
inline std::vector<void(*)()> pending_reset_lw;
inline std::array<void*,5> exports{};
using Register=void(*)(reshade::addon_event,void*);
using RegisterForAddon=void(*)(void*,reshade::addon_event,void*);
using Overlay=void(*)(const char*,void(*)(reshade::api::effect_runtime*));
using OverlayForAddon=void(*)(void*,const char*,void(*)(reshade::api::effect_runtime*));
using Unregister=void(*)(void*);
inline std::atomic<Register> original_register{nullptr};
inline std::atomic<RegisterForAddon> original_register_for_addon{nullptr};
inline std::atomic<Overlay> original_overlay{nullptr};
inline std::atomic<OverlayForAddon> original_overlay_for_addon{nullptr};
inline std::atomic<Unregister> original_unregister{nullptr};
thread_local bool in_register_event=false;
thread_local bool in_register_overlay=false;

// REST owns one set of game buffers. Capture tools briefly create a D3D12
// device inside this D3D11 host. Its teardown cannot release those buffers.
template<class... Args> bool foreign_device(Args...) { return false; }
inline bool foreign_device(reshade::api::device *device) {
    return device && device->get_api() != reshade::api::device_api::d3d11;
}
template<class... Rest>
inline bool foreign_device(reshade::api::effect_runtime *runtime, Rest...) {
    return runtime && runtime->get_device() &&
           runtime->get_device()->get_api() != reshade::api::device_api::d3d11;
}
inline bool module_matches_lower(void* address,const wchar_t* needle,std::atomic<HMODULE>* record=nullptr){
    HMODULE module=nullptr;wchar_t path[32768]{};
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(address),&module)||!GetModuleFileNameW(module,path,32768))return false;
    auto name=wcsrchr(path,L'\\');name=name?name+1:path;
    std::wstring lower(name);
    for(wchar_t &ch:lower) ch=static_cast<wchar_t>(std::towlower(ch));
    if(lower.find(needle)==std::wstring::npos)return false;
    if(record)*record=module;return true;
}
bool from_rest(void* address){
    return module_matches_lower(address,L"shadertoggler",&owner);
}
bool from_lightwarden(void* address){
    return module_matches_lower(address,L"lightwarden",&lw_owner);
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
        RestInFlightGuard guard;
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
// Preview-only guard for Lightwarden: never suppress Lightwarden on the game
// window, only inside an addon-owned CharaView preview runtime (prevents
// Lightwarden from entering PostStatus=7 / SceneStatus=11).
template<class> struct PreviewOnlyBank;
template<class R,class... A> struct PreviewOnlyBank<R(*)(A...)>{
    using Fn=R(*)(A...);
    inline static std::array<std::atomic<Fn>,16> originals{};
    inline static size_t count=0;
    template<size_t I> static R call(A... args){
        LwInFlightGuard guard;
        if(private_depth){++suppressed;if constexpr(!std::is_void_v<R>)return R{};else return;}
        if(auto fn=originals[I].load()){++forwarded;return fn(std::forward<A>(args)...);}
        if constexpr(!std::is_void_v<R>)return R{};
    }
    template<size_t... I>static constexpr auto entries(std::index_sequence<I...>){return std::array<Fn,sizeof...(I)>{&call<I>...};}
    static void reset(){
        for(size_t i=0;i<count;++i)originals[i].store(nullptr);
        count=0;
    }
    static bool attach(void* address){
        constexpr auto wrappers=entries(std::make_index_sequence<16>{});
        if(count==wrappers.size())return false;
        void* trampoline=nullptr;
        if(MH_CreateHook(address,reinterpret_cast<void*>(wrappers[count]),&trampoline)!=MH_OK)return false;
        originals[count]=reinterpret_cast<Fn>(trampoline);
        if(MH_EnableHook(address)!=MH_OK){originals[count]=nullptr;MH_RemoveHook(address);return false;}
        if(count==0 && std::find(lw_resetters.begin(),lw_resetters.end(),&reset)==lw_resetters.end())lw_resetters.push_back(&reset);
        ++count;lw_callbacks.push_back(address);return true;
    }
};
template<class Fn>void protect(void* callback){
    std::lock_guard lock(mutex);
    if(std::find(callbacks.begin(),callbacks.end(),callback)!=callbacks.end())return;
    if(!Bank<Fn>::attach(callback)){
        ready=false;reshade::log::message(reshade::log::level::error,"Preview REST guard could not protect a callback; private preview runtime creation blocked.");
    }
}
template<class Fn>void protect_lightwarden_preview(void* callback){
    std::lock_guard lock(mutex);
    if(std::find(lw_callbacks.begin(),lw_callbacks.end(),callback)!=lw_callbacks.end())return;
    PreviewOnlyBank<Fn>::attach(callback);
}
bool filter_event(reshade::addon_event event,void* callback){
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
            return false;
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
    } else if(from_lightwarden(callback)){
        switch(event){
#define LW_GUARD(e) case reshade::addon_event::e:protect_lightwarden_preview<reshade::addon_event_traits<reshade::addon_event::e>::decl>(callback);break
        LW_GUARD(init_effect_runtime);LW_GUARD(destroy_effect_runtime);
        LW_GUARD(reshade_begin_effects);LW_GUARD(reshade_finish_effects);
        LW_GUARD(reshade_present);LW_GUARD(reshade_reloaded_effects);
#undef LW_GUARD
        default:break;
        }
    }
    return true;
}
void register_event(reshade::addon_event event,void* callback){
    ExportInFlightGuard guard;
    auto fn=original_register.load(std::memory_order_acquire);
    if(!fn)return;
    if(!in_register_event){
        in_register_event=true;
        const bool forward=filter_event(event,callback);
        if(forward)fn(event,callback);
        in_register_event=false;
        return;
    }
    fn(event,callback);
}
void register_event_for_addon(void* module,reshade::addon_event event,void* callback){
    ExportInFlightGuard guard;
    auto fn=original_register_for_addon.load(std::memory_order_acquire);
    if(!fn)return;
    if(!in_register_event){
        in_register_event=true;
        const bool forward=filter_event(event,callback);
        if(forward)fn(module,event,callback);
        in_register_event=false;
        return;
    }
    fn(module,event,callback);
}
void register_overlay(const char* name,void(*callback)(reshade::api::effect_runtime*)){
    ExportInFlightGuard guard;
    auto fn=original_overlay.load(std::memory_order_acquire);
    if(!fn)return;
    if(!in_register_overlay){
        in_register_overlay=true;
        if(from_rest(reinterpret_cast<void*>(callback))){
            if(lightwarden_loaded()){++suppressed;in_register_overlay=false;return;}
            protect<decltype(callback)>(reinterpret_cast<void*>(callback));
        }
        fn(name,callback);
        in_register_overlay=false;
        return;
    }
    fn(name,callback);
}
void register_overlay_for_addon(void* module,const char* name,void(*callback)(reshade::api::effect_runtime*)){
    ExportInFlightGuard guard;
    auto fn=original_overlay_for_addon.load(std::memory_order_acquire);
    if(!fn)return;
    if(!in_register_overlay){
        in_register_overlay=true;
        if(from_rest(reinterpret_cast<void*>(callback))){
            if(lightwarden_loaded()){++suppressed;in_register_overlay=false;return;}
            protect<decltype(callback)>(reinterpret_cast<void*>(callback));
        }
        fn(module,name,callback);
        in_register_overlay=false;
        return;
    }
    fn(module,name,callback);
}
void drain_detached(std::vector<void*>& list, std::vector<void(*)()>& reset_list,
                    std::atomic<uint64_t>& counter, unsigned self_depth,
                    std::vector<void*>& pending_list, std::vector<void(*)()>& pending_reset){
    for(auto target:list) MH_DisableHook(target);
    bool drained=false;
    if(self_depth==0){
        const auto deadline=GetTickCount64()+500;
        while(counter.load(std::memory_order_acquire)!=0 && GetTickCount64()<deadline) Sleep(1);
        drained=counter.load(std::memory_order_acquire)==0;
    }
    if(drained){
        for(auto target:list) MH_RemoveHook(target);
        for(auto reset:reset_list) reset();
    } else if(!list.empty() || !reset_list.empty()){
        std::lock_guard lock(mutex);
        pending_list.insert(pending_list.end(),list.begin(),list.end());
        pending_reset.insert(pending_reset.end(),reset_list.begin(),reset_list.end());
    }
}
void remove_callbacks(){
    std::vector<void*> list;
    std::vector<void(*)()> reset_list;
    {
        std::lock_guard lock(mutex);
        list=std::move(callbacks);callbacks.clear();
        reset_list=std::move(resetters);resetters.clear();
        list.insert(list.end(),pending_retire_rest.begin(),pending_retire_rest.end());
        pending_retire_rest.clear();
        reset_list.insert(reset_list.end(),pending_reset_rest.begin(),pending_reset_rest.end());
        pending_reset_rest.clear();
        owner=nullptr;
    }
    drain_detached(list,reset_list,rest_in_flight,tl_rest_depth,pending_retire_rest,pending_reset_rest);
}
void remove_lightwarden_callbacks(){
    std::vector<void*> list;
    std::vector<void(*)()> reset_list;
    {
        std::lock_guard lock(mutex);
        list=std::move(lw_callbacks);lw_callbacks.clear();
        reset_list=std::move(lw_resetters);lw_resetters.clear();
        list.insert(list.end(),pending_retire_lw.begin(),pending_retire_lw.end());
        pending_retire_lw.clear();
        reset_list.insert(reset_list.end(),pending_reset_lw.begin(),pending_reset_lw.end());
        pending_reset_lw.clear();
        lw_owner=nullptr;
    }
    drain_detached(list,reset_list,lw_in_flight,tl_lw_depth,pending_retire_lw,pending_reset_lw);
}
void unregister_addon(void* module){
    ExportInFlightGuard guard;
    if(auto fn=original_unregister.load(std::memory_order_acquire)) fn(module);
    if(module==owner.load())remove_callbacks();
    if(module==lw_owner.load())remove_lightwarden_callbacks();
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
        reinterpret_cast<void*>(GetProcAddress(host,"ReShadeUnregisterAddon")),
        reinterpret_cast<void*>(GetProcAddress(host,"ReShadeRegisterEventForAddon")),
        reinterpret_cast<void*>(GetProcAddress(host,"ReShadeRegisterOverlayForAddon"))};
    if(!exports[0]||!exports[1]||!exports[2]){exports={};return false;}
    const std::array<void*,5> replacements{
        reinterpret_cast<void*>(&register_event),
        reinterpret_cast<void*>(&register_overlay),
        reinterpret_cast<void*>(&unregister_addon),
        reinterpret_cast<void*>(&register_event_for_addon),
        reinterpret_cast<void*>(&register_overlay_for_addon)};
    std::array<void*,5> trampolines{};
    const auto store_orig=[&](size_t i,void* p){
        switch(i){
        case 0:original_register.store(reinterpret_cast<Register>(p),std::memory_order_release);break;
        case 1:original_overlay.store(reinterpret_cast<Overlay>(p),std::memory_order_release);break;
        case 2:original_unregister.store(reinterpret_cast<Unregister>(p),std::memory_order_release);break;
        case 3:original_register_for_addon.store(reinterpret_cast<RegisterForAddon>(p),std::memory_order_release);break;
        case 4:original_overlay_for_addon.store(reinterpret_cast<OverlayForAddon>(p),std::memory_order_release);break;
        default:break;
        }
    };
    // First 3 exports are mandatory; *ForAddon hooks are optional (ReShade 6.9.1+ primary entry points).
    for(size_t i=0;i<3;++i){
        if(MH_CreateHook(exports[i],replacements[i],&trampolines[i])!=MH_OK){
            for(size_t j=0;j<i;++j){MH_DisableHook(exports[j]);MH_RemoveHook(exports[j]);store_orig(j,nullptr);}
            exports={};return false;
        }
        store_orig(i,trampolines[i]);
    }
    for(size_t i=3;i<exports.size();++i){
        if(exports[i]){
            if(MH_CreateHook(exports[i],replacements[i],&trampolines[i])!=MH_OK){
                exports[i]=nullptr;
                store_orig(i,nullptr);
            } else {
                store_orig(i,trampolines[i]);
            }
        }
    }
    std::vector<void*> to_enable;
    for(size_t i=0;i<exports.size();++i)
        if(exports[i]) to_enable.push_back(exports[i]);
    if(xivrender::minhook_batch::enable_all(to_enable)!=MH_OK){
        for(size_t i=0;i<exports.size();++i)if(exports[i]){MH_DisableHook(exports[i]);MH_RemoveHook(exports[i]);store_orig(i,nullptr);}
        exports={};return false;
    }
    // Pin this DLL once hooks are installed so ReShade unload never frees active trampolines.
    HMODULE self_pin=nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&initialize),&self_pin);
    ready=true;return true;
}
void shutdown(){
    ready=false;
    if(xivrender::process_shutting_down()) return;
    remove_callbacks();remove_lightwarden_callbacks();
    std::vector<void*> to_disable;
    for(auto target:exports)if(target)to_disable.push_back(target);
    xivrender::minhook_batch::disable_all(to_disable);
    const auto deadline=GetTickCount64()+500;
    while(export_in_flight.load(std::memory_order_acquire)!=0 && GetTickCount64()<deadline) Sleep(1);
    if(export_in_flight.load(std::memory_order_acquire)==0){
        for(auto target:exports)if(target)MH_RemoveHook(target);
        exports={};
        original_register.store(nullptr,std::memory_order_release);
        original_overlay.store(nullptr,std::memory_order_release);
        original_unregister.store(nullptr,std::memory_order_release);
        original_register_for_addon.store(nullptr,std::memory_order_release);
        original_overlay_for_addon.store(nullptr,std::memory_order_release);
    }
}
}
