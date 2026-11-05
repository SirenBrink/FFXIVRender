#include "xivrender/app.hpp"
#include "xivrender/render_status.hpp"
#include "xivrender/native_nr.hpp"
#include <d3d11.h>
#include <wrl/client.h>
#include <cassert>
#include <iostream>
#include <future>
#include <thread>

namespace xivrender {
namespace {
Settings requested;
}
Settings settings_snapshot() {
    return requested;
}
void log_message(const std::string &) {}
} // namespace xivrender

int main() {
    using namespace xivrender;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    assert(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                       D3D11_SDK_VERSION, &device, nullptr, nullptr)));
    native_nr::set_root(std::filesystem::current_path());
    native_nr::attach_device(device.Get());
    requested.nr.enabled = true;
    requested.nr.pause_on_focus_loss = false;
    // Rejection before creating any model/transport owners must still recover
    // through the user-facing enable toggle, without the retirement fast path.
    nr::FrameInput invalid;
    native_nr::after_upscale(invalid);
    assert(native_nr::snapshot().failed);
    assert(!native_nr::needs_service());
    requested.nr.enabled = false;
    native_nr::enabled_changed(false);
    auto status = native_nr::snapshot();
    assert(status.message.find("requested") != std::string::npos);
    assert(native_nr::needs_service());
    native_nr::service(); // Present/UI must not perform model or context work.
    assert(native_nr::snapshot().message == status.message);
    native_nr::after_upscale(invalid); // Native SR's owner delivers the request.
    status = native_nr::snapshot();
    assert(!status.failed && !status.active && status.message == "NR is disabled");
    assert(!native_nr::needs_service());
    requested.nr.enabled = true;
    native_nr::enabled_changed(true);
    assert(!native_nr::snapshot().failed);
    // Commands from a different UI thread must be coalesced without runtime
    // work. In particular off/on must not erase an unobserved disable request.
    std::thread ui([] {
        native_nr::enabled_changed(false);
        native_nr::enabled_changed(true);
        native_nr::retry();
        native_nr::service();
    });
    ui.join();
    assert(native_nr::snapshot().message.find("retry requested") != std::string::npos);
    requested.nr.enabled = false;
    native_nr::after_upscale(invalid);
    assert(!native_nr::snapshot().failed && !native_nr::needs_service());
    requested.nr.enabled = true;
    requested.nr.generate_before_sr_apply_after = true;
    native_nr::enabled_changed(true);
    nr::FrameInput unsupported;
    unsupported.frame_id = 42;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = 16;
    desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; // PreSR requires floating point input
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    assert(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)));
    unsupported.images.color = texture.Get();
    unsupported.images.output_width = unsupported.images.output_height = 16;
    native_nr::before_upscale(unsupported);
    const auto generate_error = native_nr::snapshot().message;
    assert(generate_error.find("Unsupported PreSR") != std::string::npos);
    native_nr::after_upscale(unsupported);
    assert(native_nr::snapshot().message == generate_error);
    assert(rendering_status::nr(native_nr::snapshot(), true) == generate_error);
    nr::PipelineStatus early;
    early.message = generate_error;
    assert(rendering_status::nr(early, true) == generate_error); // no requested runtime yet
    early.message = "NR retry requested; waiting for render thread";
    assert(rendering_status::nr(early, true) == early.message);
    Status sr;
    sr.dlss_startup = "callback bridge missing";
    assert(rendering_status::dlss(sr, 100) == sr.dlss_startup);
    sr.native_dlss_hooks = true;
    assert(rendering_status::dlss(sr, 100).find("not submitted") != std::string::npos);
    sr.dlss_calls = 1;
    assert(rendering_status::dlss(sr, 100).find("no successful") != std::string::npos);
    sr.evaluations = 1; sr.last_evaluation_tick = 100;
    assert(rendering_status::dlss(sr, 200).find("Receiving") != std::string::npos);
    assert(rendering_status::dlss(sr, 5000).find("No recent") != std::string::npos);
    // A logger enabled late must carry the same precise startup/frame/NR
    // failure as the clipboard; accepted main frames are separate from calls.
    sr.dlss_frame = "Output dimensions do not match the scene";
    sr.display_width = 2560; sr.display_height = 1440;
    const auto report = rendering_status::summary(sr, early, true, "Waiting for native scene input", 5000);
    for (const auto *text : {"startup=callback bridge missing", "calls=1", "scene_frames=1",
                            "expected_scene=2560x1440", "No recent", "Output dimensions",
                            "NR retry requested", "Waiting for native scene input"})
        assert(report.find(text) != std::string::npos);
    native_nr::shutdown();
    std::cout
        << "PASS: deferred UI controls, rapid off/on/retry and rejected-start recovery on render owner\n";
}
