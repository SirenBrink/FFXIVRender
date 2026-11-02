// Test-only ReShade addon. Never included in the production install whitelist.
#include <windows.h>
#include <unknwn.h>
#include <reshade.hpp>
#include <xivrender/depth_effect_cache.hpp>
#include <string>

namespace {
void inspect_depth(reshade::api::effect_runtime *runtime, reshade::api::command_list *commands,
                   reshade::api::resource_view a, reshade::api::resource_view b) {
    using Begin=void(*)(reshade::api::effect_runtime*,reshade::api::command_list*,reshade::api::resource_view,reshade::api::resource_view);
    const auto begin=reinterpret_cast<Begin>(GetProcAddress(GetModuleHandleW(nullptr),"XIVRenderProbeGuidesBegin"));
    if(begin)begin(runtime,commands,a,b);
    static bool reported=false;
    if(reported) return;
    xivrender::depth::EffectMetadata<reshade::api::effect_texture_variable,
        reshade::api::effect_uniform_variable> metadata;
    metadata.load(runtime);
    if(!metadata.loaded || !metadata.output_sized) return;
    char name[256]{};runtime->get_texture_variable_name(metadata.texture,name);
    const auto message=std::string("Depth consumer: texture=")+name+", output_sized="+
        std::to_string(metadata.output_sized)+", manual="+std::to_string(metadata.manual);
    reshade::log::message(reshade::log::level::info,message.c_str());
    reported=true;
}
void init_device(reshade::api::device *device) {
    if (device->get_api() == reshade::api::device_api::d3d11)
        reshade::log::message(reshade::log::level::info, "NR device observer: D3D11 game device initialized");
    if (device->get_api() == reshade::api::device_api::d3d12)
        reshade::log::message(reshade::log::level::error, "NR device observer: private D3D12 device exposed");
}
void init_effect_runtime(reshade::api::effect_runtime *runtime) {
    using Init=void(*)(reshade::api::effect_runtime*);
    const auto init=reinterpret_cast<Init>(GetProcAddress(GetModuleHandleW(nullptr),"XIVRenderProbeGuidesInit"));if(init)init(runtime);
    reshade::log::message(reshade::log::level::info, "HDR observer: SDR effect runtime initialized");
}
void finish_effects(reshade::api::effect_runtime *r,reshade::api::command_list *c,reshade::api::resource_view a,reshade::api::resource_view b){
    using End=void(*)(reshade::api::effect_runtime*,reshade::api::command_list*,reshade::api::resource_view,reshade::api::resource_view);
    const auto end=reinterpret_cast<End>(GetProcAddress(GetModuleHandleW(nullptr),"XIVRenderProbeGuidesEnd"));if(end)end(r,c,a,b);
}
void destroy_runtime(reshade::api::effect_runtime *r){
    using Forget=void(*)(reshade::api::effect_runtime*);
    const auto forget=reinterpret_cast<Forget>(GetProcAddress(GetModuleHandleW(nullptr),"XIVRenderProbeGuidesForget"));if(forget)forget(r);
}
void present_runtime(reshade::api::effect_runtime *r){
    using Present=void(*)(reshade::api::effect_runtime*);
    const auto present=reinterpret_cast<Present>(GetProcAddress(GetModuleHandleW(nullptr),"XIVRenderProbeGuidesPresent"));if(present)present(r);
    using Capture=BOOL(*)();
    const auto capture=reinterpret_cast<Capture>(GetProcAddress(GetModuleHandleW(nullptr),"XIVRenderProbeCaptureRequested"));
    if(capture && capture()){
        using Read=bool(*)(reshade::api::effect_runtime*,const char*,const char*,char*,size_t*);
        using Poll=void(*)(reshade::api::effect_runtime*,Read);
        const auto poll=reinterpret_cast<Poll>(GetProcAddress(GetModuleHandleW(nullptr),"XIVRenderProbePollScreenshot"));
        if(poll)poll(r,+[](reshade::api::effect_runtime*t,const char*s,const char*k,char*v,size_t*n){return reshade::get_config_value(t,s,k,v,n);});
        r->save_screenshot("XIVRender-test");
    }
}
void screenshot(reshade::api::effect_runtime*r,const char*path){
    using Capture=void(*)(const char*,unsigned,unsigned);
    const auto capture=reinterpret_cast<Capture>(GetProcAddress(GetModuleHandleW(nullptr),"XIVRenderProbeScreenshot"));
    uint32_t w=0,h=0;r->get_screenshot_width_and_height(&w,&h);if(capture)capture(path,w,h);
}
void reload_runtime(reshade::api::effect_runtime *r){
    using Reload=void(*)(reshade::api::effect_runtime*);
    const auto reload=reinterpret_cast<Reload>(GetProcAddress(GetModuleHandleW(nullptr),"XIVRenderProbeGuidesReload"));if(reload)reload(r);
}
void init_command_list(reshade::api::command_list *list) {
    if (list->get_device()->get_api() != reshade::api::device_api::d3d11)
        return;
    using Attach = BOOL (*)(IUnknown *);
    const auto attach =
        reinterpret_cast<Attach>(GetProcAddress(GetModuleHandleW(nullptr), "XIVRenderProbeAttachHdrContext"));
    if (attach && attach(reinterpret_cast<IUnknown *>(list->get_native())))
        reshade::log::message(reshade::log::level::info, "HDR observer: native context event attached");
}
void destroy_device(reshade::api::device *device) {
    if (device->get_api() == reshade::api::device_api::d3d12)
        reshade::log::message(reshade::log::level::error,
                              "NR device observer: private D3D12 device destroyed");
}
} // namespace
extern "C" __declspec(dllexport) const char *NAME = "NR Device Observer (test only)";
extern "C" __declspec(dllexport) BOOL AddonInit(HMODULE module, HMODULE reshade_module) {
    wchar_t path[32768]{};
    if (!GetModuleFileNameW(nullptr, path, 32768))
        return FALSE;
    const auto slash = wcsrchr(path, L'\\');
    if (_wcsicmp(slash ? slash + 1 : path, L"nr_pipeline_probe.exe") != 0 &&
        _wcsicmp(slash ? slash + 1 : path, L"hdr_output_probe.exe") != 0 &&
        _wcsicmp(slash ? slash + 1 : path, L"output_switch_probe.exe") != 0 &&
        _wcsicmp(slash ? slash + 1 : path, L"fg_probe.exe") != 0 &&
        _wcsicmp(slash ? slash + 1 : path, L"fg_desktop_probe.exe") != 0)
        return FALSE;
    if (!reshade::register_addon(module, reshade_module))
        return FALSE;
    reshade::register_event<reshade::addon_event::init_device>(&init_device);
    reshade::register_event<reshade::addon_event::init_effect_runtime>(&init_effect_runtime);
    reshade::register_event<reshade::addon_event::init_command_list>(&init_command_list);
    reshade::register_event<reshade::addon_event::destroy_device>(&destroy_device);
    reshade::register_event<reshade::addon_event::reshade_begin_effects>(&inspect_depth);
    reshade::register_event<reshade::addon_event::reshade_finish_effects>(&finish_effects);
    reshade::register_event<reshade::addon_event::destroy_effect_runtime>(&destroy_runtime);
    reshade::register_event<reshade::addon_event::reshade_present>(&present_runtime);
    reshade::register_event<reshade::addon_event::reshade_reloaded_effects>(&reload_runtime);
    reshade::register_event<reshade::addon_event::reshade_screenshot>(&screenshot);
    return TRUE;
}
extern "C" __declspec(dllexport) void AddonUninit(HMODULE module, HMODULE) {
    reshade::unregister_event<reshade::addon_event::init_device>(&init_device);
    reshade::unregister_event<reshade::addon_event::init_effect_runtime>(&init_effect_runtime);
    reshade::unregister_event<reshade::addon_event::init_command_list>(&init_command_list);
    reshade::unregister_event<reshade::addon_event::destroy_device>(&destroy_device);
    reshade::unregister_event<reshade::addon_event::reshade_begin_effects>(&inspect_depth);
    reshade::unregister_event<reshade::addon_event::reshade_finish_effects>(&finish_effects);
    reshade::unregister_event<reshade::addon_event::destroy_effect_runtime>(&destroy_runtime);
    reshade::unregister_event<reshade::addon_event::reshade_present>(&present_runtime);
    reshade::unregister_event<reshade::addon_event::reshade_reloaded_effects>(&reload_runtime);
    reshade::unregister_event<reshade::addon_event::reshade_screenshot>(&screenshot);
    reshade::unregister_addon(module);
}
BOOL WINAPI DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(module);
    return TRUE;
}
