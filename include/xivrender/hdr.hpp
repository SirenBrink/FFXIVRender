#pragma once
#include "failure_diagnosis.hpp"
#include "settings.hpp"
#include <d3d11.h>
#include <string>
#include <memory>
#include <wrl/client.h>
namespace xivrender::hdr {
void configure(const Settings &, bool startup = false);
bool active();
// Render-thread commit after the actual output transaction succeeds.
void commit_output(bool hdr);
void disable(const char *reason);
void defer(const char *reason);
void set_external_passthrough(bool active);
bool external_passthrough();
bool warmup(ID3D11DeviceContext *, unsigned width, unsigned height);
inline constexpr GUID output_info = {
    0x8648ae12, 0xe713, 0x4b92, {0x84, 0x44, 0xfa, 0xb4, 0x22, 0x59, 0xc5, 0x90}};
// Read-only transport metadata for integration validation; never a public
// second game swapchain or a presented intermediate.
inline constexpr GUID transport_info = {
    0x361db129, 0x8483, 0x4b70, {0xad, 0x3a, 0x5d, 0xe0, 0xe6, 0xca, 0x62, 0xd2}};
struct TransportInfo {
    std::uint64_t window;
    unsigned swap_effect, buffers;
};
HdrSettings options();
struct DisplayInfo {
    bool known = false, hdr = false;
    unsigned bits = 0;
    float peak = 0;
};
void set_display(DisplayInfo);
bool display_known();
HdrSettings display_settings(const Settings &);
std::string display_status();
void report(const char *);
std::string status();
FailureDiagnosis failure_info();
void set_failure(const std::string &reason, std::uint32_t code = 0);
void clear_failure();
void retry();
bool consume_retry_request();
bool attach(ID3D11DeviceContext *, std::string &error);
void tag(ID3D11PixelShader *, const void *, size_t);
void tag_vertex(ID3D11VertexShader *, const void *, size_t);
void track_fg_ui(bool enabled);
bool ui_drawn_this_frame(unsigned width, unsigned height);
void register_backbuffer(ID3D11Texture2D *);
void begin_effects(ID3D11Texture2D *, bool before_ui = false);
void end_effects();
// While a video is on screen: keep the picture as it is before ReShade draws its
// menu and overlays, so those are not brightened with the video.
void before_overlay(ID3D11Texture2D *);
void finish_frame();
void shutdown();
struct DlssInput {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> color, output, working;
    unsigned width = 0, height = 0;
};
bool prepare_dlss(ID3D11DeviceContext *, ID3D11Texture2D *, unsigned w, unsigned h, unsigned x, unsigned y,
                  unsigned output_width, unsigned output_height, DlssInput &);
// Call after PreSR consumes linear Rec.709, immediately before native NGX.
// Reuses the working buffer as scratch; leaves per-feature SR history intact.
bool encode_dlss(ID3D11DeviceContext *);
bool begin_nr(ID3D11DeviceContext *);
bool finish_dlss(ID3D11DeviceContext *, ID3D11Texture2D *, unsigned w, unsigned h, unsigned x, unsigned y);
bool present(ID3D11DeviceContext *, ID3D11Texture2D *sdr, ID3D11RenderTargetView *hdr, unsigned w, unsigned h,
             bool pq, ID3D11Texture2D *effects_before = nullptr, bool hudless = false);
// HUDless rendering uses the same scene/reference and colour transform as the
// real frame, with an explicitly paired pre-effect image and no UI coverage.
// The swapchain transport preserves native SDR buffers and presents HDR only
// after ReShade effects and overlay. No second game Present or frame cap.
bool matches_output_window(HWND window);
// The window class name must remain valid while output interception is installed.
bool install_output(std::string &error, const wchar_t *window_class = L"FFXIVGAME");
void remove_output();
} // namespace xivrender::hdr
