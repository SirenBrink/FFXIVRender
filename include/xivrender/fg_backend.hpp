#pragma once
#include "frame_generation.hpp"
#include <d3d12.h>
#include <wrl/client.h>
#include <functional>
namespace xivrender::fg {
struct Packet {
    ID3D12Resource *depth = nullptr, *motion = nullptr, *hudless = nullptr;
    ID3D12Resource *backbuffer = nullptr;
    // Same fenced input cohort: transmittance for Enabler, opacity for DLSS-G.
    ID3D12Resource *ui_coverage = nullptr;
    // Same fenced input cohort: premultiplied UI-only RGBA in backbuffer format for XeFG.
    ID3D12Resource *ui_color = nullptr;
    unsigned width = 0, height = 0, render_width = 0, render_height = 0;
    float jitter_x = 0, jitter_y = 0, milliseconds = 16.67f;
    bool reset = true, valid = false, hdr = false, dynamic = false, hud_interpolation = false;
    // Native FFXIV DRS is independent of a dynamic interpolation multiplier.
    bool variable_resolution = false;
    const void *source_feature = nullptr;
    unsigned target_fps = 0;
    float max_output_fps = 0;
    std::uint64_t frame = 0;
    Camera camera;
};
class Backend {
    Microsoft::WRL::ComPtr<ID3D12Device> owner_device_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> owner_queue_;

  protected:
    void release_presenting_queue() {
        owner_queue_.Reset();
    }

  public:
    void retain_device(ID3D12Device *d, ID3D12CommandQueue *q) {
        owner_device_ = d;
        owner_queue_ = q;
    }
    virtual bool latency_available() const {
        return true;
    }
    virtual void use_native_latency(bool) {}
    virtual void set_max_fps(float) {}
    virtual bool model_preset_confirmed() const { return true; }
    virtual FgModelPreset current_model_preset() const { return FgModelPreset::Automatic; }
    virtual bool model_preset(FgModelPreset preset,std::string &error) {
        if(preset==FgModelPreset::Automatic)return true;
        error="Live presets are unavailable for this provider"; return false;
    }
    virtual bool native_dynamic_supported() const {
        return false;
    }
    virtual ~Backend() = default;
    // Bind an SDK instance to this generation's device, without an output.
    virtual bool prepare_device(ID3D12Device *, IDXGIFactory *, std::string &) {
        return true;
    }
    // Latency reduction does not require an interpolating output/swapchain.
    // Ordinary output can own a controller without an interpolation context.
    virtual bool start_latency(ID3D12Device *, IDXGIFactory *, std::string &) {
        return false;
    }
    // Disable interpolation hooks before creating a latency-only output.
    virtual bool set_interpolation_loaded(bool, std::string &) {
        return true;
    }
    virtual bool create(ID3D12Device *, IDXGIFactory *, HWND, const DXGI_SWAP_CHAIN_DESC &, DXGI_FORMAT,
                        Microsoft::WRL::ComPtr<ID3D12CommandQueue> &,
                        Microsoft::WRL::ComPtr<IDXGISwapChain4> &, std::string &) = 0;
    virtual bool prepare(ID3D12GraphicsCommandList *, const Packet &, unsigned factor, bool enabled,
                         std::string &) = 0;
    virtual void marker(unsigned marker, std::uint64_t frame) = 0;
    virtual void sleep(std::uint64_t frame) = 0;
    // Asynchronous presenters can apply backpressure before game input is
    // sampled, rather than waiting after an already-aged frame is rendered.
    virtual void wait_for_input_slot() {}
    // False means GPU input ownership is uncertain. True with a message
    // means inputs are safe but interpolation was unavailable this frame.
    virtual bool after_present(ID3D12CommandQueue *, std::string &) = 0;
    virtual HRESULT present(IDXGISwapChain4 *chain, unsigned interval, unsigned flags) {
        return chain->Present(interval, flags);
    }
    virtual HRESULT backbuffer(IDXGISwapChain4 *chain, Microsoft::WRL::ComPtr<ID3D12Resource> &image) {
        return chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&image));
    }
    virtual bool drain_output(unsigned, std::string &) { return true; }
    virtual bool asynchronous_presentation() const { return false; }
    // True when this backend already enforces max_output_fps internally (e.g.
    // Reflex frameLimitUs, XeFG output limiter, Enabler display loop, or
    // Anti-Lag 2), so simulation_begin() must not double-sleep in OutputLimit.
    virtual bool enforces_output_cap() const { return false; }
    virtual void set_present_markers(std::function<void(unsigned, std::uint64_t)>) {}
    virtual void stop() = 0;
    // Caller first retires GPU input use and all latency calls. This releases
    // a provider's output resources before SDK shutdown.
    virtual void release_output() {}
    // Called only after GPU and latency calls have retired and all swapchain
    // references have been dropped. Failures block the next provider.
    virtual bool close(std::string &) { return true; }
    virtual unsigned maximum() const = 0;
    virtual std::uint64_t displayed() const = 0;
    virtual unsigned last_presented() const = 0;
    virtual bool resize(unsigned, unsigned, std::string &) {
        return true;
    }
    virtual std::string latency_name() const = 0;
};
std::shared_ptr<Backend> make_backend(FrameGeneration, const std::filesystem::path &, bool unlock,
                                      std::string &);
std::shared_ptr<Backend> make_plain_backend(std::shared_ptr<Backend> latency = {});
std::shared_ptr<Backend> make_enabler_backend(const std::filesystem::path &, std::string &);
std::shared_ptr<Backend> with_latency(std::shared_ptr<Backend> output, std::shared_ptr<Backend> latency);
bool install_xefg_pacing(HMODULE, std::string &);
bool restore_xefg_pacing(HMODULE, std::string &);
bool unlock_xefg(HMODULE, std::string &);
bool restore_xefg(HMODULE, std::string &);
double xefg_render_time_ms();
void xefg_note_fed_frame_time(double milliseconds);
void xefg_set_output_limit(float fps,double source_ms=0,unsigned factor=1);
void xefg_request_pacing_recovery();
void xefg_note_factor_change();
} // namespace xivrender::fg
