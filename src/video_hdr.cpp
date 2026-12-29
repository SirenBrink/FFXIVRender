#include "xivrender/video_hdr.hpp"
#include <MinHook.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <mutex>
namespace xivrender::hdr::video {
using Microsoft::WRL::ComPtr;
namespace {
using CopyToBuffer = std::int32_t(WINAPI *)(void *bink, void *dest, std::int32_t pitch, std::uint32_t height,
                                            std::uint32_t x, std::uint32_t y, std::uint32_t flags);
CopyToBuffer original = nullptr;
void *target = nullptr;
std::atomic<unsigned> calls{0};
std::atomic<bool> installed{false}, frame_has_video{false};
std::atomic<std::uint64_t> last_copy{0}, last_drawn{0}, size{0}; // size: width << 32 | height
std::atomic<unsigned> shown{0}, missed{0};        // presented frames of the latest video
// Marks the textures that held a video. A held picture gets no new frames, so
// it is recognized by this mark; it goes away together with the texture.
constexpr GUID video_tag{0x3f0c7d52, 0x91ab, 0x4e6d, {0xa4, 0x18, 0x5b, 0x27, 0xc9, 0x60, 0xde, 0x31}};
std::mutex text_mutex;
std::string failure = "Video AutoHDR is not available";

std::int32_t WINAPI on_copy(void *bink, void *dest, std::int32_t pitch, std::uint32_t height, std::uint32_t x,
                            std::uint32_t y, std::uint32_t flags) {
    ++calls;
    const auto result = original(bink, dest, pitch, height, x, y, flags);
    if (bink && dest) {
        // Every Bink handle starts with the video's width and height.
        const auto *header = static_cast<const std::uint32_t *>(bink);
        const auto now = GetTickCount64();
        if (now - last_copy.exchange(now) >= 2000)
            shown = missed = 0;
        size = std::uint64_t(header[0]) << 32 | header[1];
    }
    --calls;
    return result;
}
} // namespace
bool install(const std::filesystem::path &bink, std::string &error) {
    if (installed)
        return true;
    const auto fail = [&](const char *reason) {
        error = std::string("Video AutoHDR is not available: ") + reason;
        std::lock_guard lock(text_mutex);
        failure = error;
        return false;
    };
    // The game loads this same file later, when its first video opens.
    const auto module = LoadLibraryW(bink.c_str());
    if (!module)
        return fail("the game's bink2w64.dll could not be loaded");
    target = reinterpret_cast<void *>(GetProcAddress(module, "BinkCopyToBuffer"));
    if (!target)
        return fail("bink2w64.dll has no BinkCopyToBuffer");
    if (MH_CreateHook(target, reinterpret_cast<void *>(on_copy), reinterpret_cast<void **>(&original)) != MH_OK)
        return fail("the video hook could not be created");
    if (MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        return fail("the video hook could not be enabled");
    }
    installed = true;
    return true;
}
void remove() {
    if (!installed.exchange(false))
        return;
    MH_DisableHook(target);
    const auto deadline = GetTickCount64() + 500;
    while (calls && GetTickCount64() < deadline)
        Sleep(1);
    if (!calls)
        MH_RemoveHook(target);
    last_copy = last_drawn = 0;
    frame_has_video = false;
}
bool playing() {
    const auto last = last_copy.load(std::memory_order_relaxed);
    return last && GetTickCount64() - last < 2000;
}
bool watching() {
    if (playing())
        return true;
    const auto last = last_drawn.load(std::memory_order_relaxed);
    return last && GetTickCount64() - last < 2000;
}
bool bound(ID3D11DeviceContext *c) {
    // Only the first input: later slots can still hold the video from an earlier draw.
    ComPtr<ID3D11ShaderResourceView> view;
    c->PSGetShaderResources(0, 1, &view);
    if (!view)
        return false;
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(resource.As(&texture)))
        return false;
    UINT marked = 0, bytes = sizeof(marked);
    if (SUCCEEDED(texture->GetPrivateData(video_tag, &bytes, &marked)) && marked)
        return true;
    if (!playing())
        return false;
    D3D11_TEXTURE2D_DESC d{};
    texture->GetDesc(&d);
    const bool bgra = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS ||
                      d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || d.Format == DXGI_FORMAT_B8G8R8X8_UNORM ||
                      d.Format == DXGI_FORMAT_B8G8R8X8_TYPELESS || d.Format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
    if (!bgra || (d.BindFlags & D3D11_BIND_RENDER_TARGET) ||
        (std::uint64_t(d.Width) << 32 | d.Height) != size.load(std::memory_order_relaxed))
        return false;
    marked = 1;
    texture->SetPrivateData(video_tag, sizeof(marked), &marked);
    return true;
}
void drawn() {
    last_drawn = GetTickCount64();
    frame_has_video = true;
}
bool in_frame() { return frame_has_video; }
void finish_frame() {
    const bool had = frame_has_video.exchange(false);
    if (had)
        ++shown;
    else if (playing())
        ++missed;
}
std::string status() {
    if (!installed) {
        std::lock_guard lock(text_mutex);
        return failure;
    }
    const auto dims = size.load();
    if (!dims)
        return "Ready. Starts when the game plays a pre-rendered video.";
    const auto name = std::to_string(dims >> 32) + "x" + std::to_string(std::uint32_t(dims));
    if (playing() && !shown)
        return "A video is playing (" + name + "), but its picture was not found on screen.";
    return (watching() ? "Boosting the video playing now (" : "Last video (") + name + "): " +
           std::to_string(shown.load()) + " frames boosted, " + std::to_string(missed.load()) + " not.";
}
} // namespace xivrender::hdr::video
