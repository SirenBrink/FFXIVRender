#include "xivrender/vram_guard.hpp"
#include "xivrender/gpu_telemetry.hpp"
#include "xivrender/d3d11_identity.hpp"
#include <MinHook.h>
#include <atomic>
#include <mutex>

namespace xivrender::vram_guard {
namespace {

using CreateTexture2DFn = HRESULT(STDMETHODCALLTYPE *)(ID3D11Device *, const D3D11_TEXTURE2D_DESC *,
                                                       const D3D11_SUBRESOURCE_DATA *, ID3D11Texture2D **);

std::mutex g_mutex;
void *g_target = nullptr;
std::atomic<CreateTexture2DFn> g_original{nullptr};
std::atomic<unsigned> g_calls{0};
std::atomic<bool> g_enabled{true};
std::atomic<std::uint64_t> g_capped{0};
std::atomic<std::uint64_t> g_saved_bytes{0};

struct CallGuard {
    CallGuard() noexcept { g_calls.fetch_add(1, std::memory_order_acquire); }
    ~CallGuard() noexcept { g_calls.fetch_sub(1, std::memory_order_release); }
};

HRESULT STDMETHODCALLTYPE hooked_create_texture2d(ID3D11Device *device, const D3D11_TEXTURE2D_DESC *desc,
                                                  const D3D11_SUBRESOURCE_DATA *initial_data,
                                                  ID3D11Texture2D **texture) {
    CallGuard guard;
    const auto orig = g_original.load(std::memory_order_acquire);
    if (!orig)
        return E_FAIL;
    if (g_enabled.load(std::memory_order_relaxed) && gpu_telemetry::vram_over_budget() && desc && initial_data) {
        const std::uint32_t block_bytes = eligible_bcn_block_bytes(*desc, true);
        if (block_bytes > 0) {
            D3D11_TEXTURE2D_DESC capped = *desc;
            capped.Width >>= 1;
            capped.Height >>= 1;
            capped.MipLevels -= 1;
            const HRESULT hr = orig(device, &capped, initial_data + 1, texture);
            if (hr == S_OK && texture && *texture) {
                const std::uint64_t bw = (static_cast<std::uint64_t>(desc->Width) + 3u) / 4u;
                const std::uint64_t bh = (static_cast<std::uint64_t>(desc->Height) + 3u) / 4u;
                g_capped.fetch_add(1, std::memory_order_relaxed);
                g_saved_bytes.fetch_add(bw * bh * block_bytes, std::memory_order_relaxed);
                return hr;
            }
        }
    }
    return orig(device, desc, initial_data, texture);
}

} // namespace

std::uint32_t eligible_bcn_block_bytes(const D3D11_TEXTURE2D_DESC &desc, bool has_initial_data) {
    if (!has_initial_data)
        return 0;
    if (desc.BindFlags != D3D11_BIND_SHADER_RESOURCE)
        return 0;
    // Only cap immutable textures: DEFAULT textures may receive UpdateSubresource /
    // CopySubresourceRegion calls addressing mip 0 at original dimensions.
    if (desc.Usage != D3D11_USAGE_IMMUTABLE)
        return 0;
    if (desc.CPUAccessFlags != 0 || desc.MiscFlags != 0)
        return 0;
    if (desc.ArraySize != 1 || desc.SampleDesc.Count != 1)
        return 0;
    if (desc.MipLevels < 6 || desc.Width < 2048 || desc.Height < 2048)
        return 0;
    switch (desc.Format) {
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC4_UNORM:
    case DXGI_FORMAT_BC4_SNORM:
        return 8;
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC5_UNORM:
    case DXGI_FORMAT_BC5_SNORM:
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
        return 16;
    default:
        return 0;
    }
}

void set_enabled(bool enabled) {
    g_enabled.store(enabled, std::memory_order_release);
}

void attach(ID3D11Device *device) {
    if (!device)
        return;
    const auto native = d3d11_identity::native_device(device);
    if (!native)
        return;
    std::lock_guard lock(g_mutex);
    if (g_target)
        return;
    auto **vtable = *reinterpret_cast<void ***>(native.Get());
    if (!vtable || !vtable[5])
        return;
    void *target = vtable[5]; // ID3D11Device::CreateTexture2D
    void *trampoline = nullptr;
    if (MH_CreateHook(target, reinterpret_cast<void *>(&hooked_create_texture2d), &trampoline) != MH_OK)
        return;
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&attach), &self)) {
        MH_RemoveHook(target);
        return;
    }
    g_original.store(reinterpret_cast<CreateTexture2DFn>(trampoline), std::memory_order_release);
    if (MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        g_original.store(nullptr, std::memory_order_release);
        return;
    }
    g_target = target;
}

Stats stats() {
    Stats s{};
    s.enabled = g_enabled.load(std::memory_order_acquire);
    s.emergency_active = s.enabled && gpu_telemetry::vram_over_budget();
    s.capped_textures = g_capped.load(std::memory_order_relaxed);
    s.saved_bytes = g_saved_bytes.load(std::memory_order_relaxed);
    return s;
}

void shutdown() {
    std::lock_guard lock(g_mutex);
    if (!g_target)
        return;
    MH_DisableHook(g_target);
    const auto deadline = GetTickCount64() + 1000;
    while (g_calls.load(std::memory_order_acquire) != 0 && GetTickCount64() < deadline)
        Sleep(1);
    if (g_calls.load(std::memory_order_acquire) == 0) {
        MH_RemoveHook(g_target);
        g_target = nullptr;
        g_original.store(nullptr, std::memory_order_release);
    }
}

} // namespace xivrender::vram_guard
