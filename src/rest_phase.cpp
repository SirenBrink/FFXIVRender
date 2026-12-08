// Must load before REST: its Present fallback already contains the game's UI.
// Also guards REST callbacks from standalone, addon-owned preview runtimes.
#include <reshade.hpp>
#include <atomic>
#include <cstdint>
#include <algorithm>
#include "rest_preview_guard.hpp"
namespace {
std::atomic<std::uint64_t> active_frame{0};
void present(reshade::api::command_queue *, reshade::api::swapchain *, const reshade::api::rect *,
             const reshade::api::rect *, uint32_t, const reshade::api::rect *) {
    active_frame.store(0);
}
}
extern "C" __declspec(dllexport) const char *NAME = "XIVRender REST phase observer";
extern "C" __declspec(dllexport) const char *DESCRIPTION = "Rejects HUD isolation captures after Present begins.";
extern "C" __declspec(dllexport) void XIVRenderRestBegin(std::uint64_t frame) { active_frame.store(frame); }
extern "C" __declspec(dllexport) std::uint64_t XIVRenderRestFrame() { return active_frame.load(); }
extern "C" __declspec(dllexport) bool XIVRenderPreviewBridgeReady(){return preview_guard::available();}
extern "C" __declspec(dllexport) bool XIVRenderRestSuppressedForLightwarden(){return preview_guard::suppressed_for_lightwarden.load(std::memory_order_acquire);}
extern "C" __declspec(dllexport) void XIVRenderPreviewScope(bool enter){if(enter)++preview_guard::private_depth;else if(preview_guard::private_depth)--preview_guard::private_depth;}
extern "C" __declspec(dllexport) uint64_t XIVRenderPreviewSuppressed(){return preview_guard::suppressed.load();}
extern "C" __declspec(dllexport) uint64_t XIVRenderPreviewForwarded(){return preview_guard::forwarded.load();}
extern "C" __declspec(dllexport) BOOL AddonInit(HMODULE module, HMODULE host) {
    if (!reshade::register_addon(module, host)) return FALSE;
    if(!preview_guard::initialize(host))reshade::log::message(reshade::log::level::error,"Preview REST callback guard unavailable.");
    reshade::register_event<reshade::addon_event::present>(present);
    return TRUE;
}
extern "C" __declspec(dllexport) void AddonUninit(HMODULE module, HMODULE) {
    active_frame.store(0);
    reshade::unregister_event<reshade::addon_event::present>(present);
    preview_guard::shutdown();
    reshade::unregister_addon(module);
}
