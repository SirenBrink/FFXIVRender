#include "xivrender/hdr.hpp"
#include "xivrender/screenshots.hpp"
#include "xivrender/frame_generation.hpp"
#include "xivrender/fg_diagnostics.hpp"
#include "xivrender/d3d11_work.hpp"
#include "xivrender/d3d12_identity.hpp"
#include "xivrender/d3d11_identity.hpp"
#include "xivrender/lightwarden_compat.hpp"
#include "xivrender/minhook_batch.hpp"
#include <dxgi1_6.h>
#include <MinHook.h>
#include <atomic>
#include <algorithm>
#include <vector>
#include <sstream>
#include <iomanip>
#include <mutex>
namespace xivrender::hdr {
using Microsoft::WRL::ComPtr;
namespace {
thread_local std::string setup_failure;
bool is_hdr_format(DXGI_FORMAT format) {
    return format == DXGI_FORMAT_R10G10B10A2_UNORM || format == DXGI_FORMAT_R16G16B16A16_FLOAT;
}
void apply_borderless_window(HWND window, bool activate_zorder = true) {
    if (!window || !IsWindow(window) || IsIconic(window) || !IsWindowVisible(window))
        return;
    const HMONITOR mon = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi))
        return;
    const RECT &r = mi.rcMonitor;
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    const LONG_PTR want_style = (style & ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU)) | WS_POPUP;
    const LONG_PTR ex = GetWindowLongPtrW(window, GWL_EXSTYLE);
    const LONG_PTR want_ex = ex & ~(WS_EX_DLGMODALFRAME | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE);
    RECT cur{};
    GetWindowRect(window, &cur);
    const bool rect_matches = cur.left == r.left && cur.top == r.top && cur.right == r.right && cur.bottom == r.bottom;
    if (style == want_style && ex == want_ex && rect_matches)
        return;
    // Only probe UI-thread responsiveness when an actual window style/rect change
    // is needed, and rate-limit retries so a busy UI thread during startup never
    // stalls Present().
    if (GetWindowThreadProcessId(window, nullptr) != GetCurrentThreadId()) {
        static std::atomic<ULONGLONG> busy_until{0};
        const ULONGLONG now = GetTickCount64();
        if (now < busy_until.load(std::memory_order_relaxed))
            return;
        DWORD_PTR ignored = 0;
        if (!SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 15, &ignored)) {
            busy_until.store(now + 500, std::memory_order_relaxed);
            return;
        }
    }
    if (style != want_style)
        SetWindowLongPtrW(window, GWL_STYLE, want_style);
    if (ex != want_ex)
        SetWindowLongPtrW(window, GWL_EXSTYLE, want_ex);
    const UINT swp_flags = activate_zorder
        ? (SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_SHOWWINDOW | SWP_ASYNCWINDOWPOS)
        : (SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS);
    SetWindowPos(window, activate_zorder ? HWND_TOP : nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 swp_flags);
}
HRESULT fail(HRESULT hr, const char *where) {
    std::ostringstream line;
    line << where << " (HRESULT 0x" << std::hex << std::setw(8) << std::setfill('0') << unsigned(hr) << ')';
    setup_failure = line.str();
    return hr;
}
void disable_output(HRESULT hr) {
    if (setup_failure.empty())
        fail(hr, "native HDR swapchain creation");
    disable(("HDR setup failed: " + setup_failure + "; original SDR presentation retained").c_str());
}
struct CarrierWindow {
    HWND window = nullptr;
    UINT width = 0, height = 0;
    ~CarrierWindow() {
        if (!window)
            return;
        if (GetWindowThreadProcessId(window, nullptr) == GetCurrentThreadId())
            DestroyWindow(window);
        else
            PostMessageW(window, WM_CLOSE, 0, 0);
    }
    HRESULT create(const DXGI_SWAP_CHAIN_DESC &logical, bool child = false) {
        WNDCLASSW wc{};
        // Use an OS window procedure, so asynchronous closure cannot call
        // addon code during unload. No visible window or message worker.
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"XIVRender private SDR transport";
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return fail(HRESULT_FROM_WIN32(GetLastError()), "SDR transport window class");
        RECT client{};
        GetClientRect(logical.OutputWindow, &client);
        width = logical.BufferDesc.Width ? logical.BufferDesc.Width : UINT(std::max(1L, client.right));
        height = logical.BufferDesc.Height ? logical.BufferDesc.Height : UINT(std::max(1L, client.bottom));
        window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"", child ? WS_CHILD : WS_POPUP,
                                 child ? 0 : -32000, child ? 0 : -32000, int(width), int(height), child ? logical.OutputWindow : nullptr, nullptr, wc.hInstance, nullptr);
        return window ? S_OK : fail(HRESULT_FROM_WIN32(GetLastError()), "SDR transport hidden window");
    }
};
// OBS discovers D3D12 queues through a temporary device. ReShade may wrap
// that queue while the display presenter uses a native one. Publish the
// fully composed real frame on a D3D11 chain while this process is captured.
class CaptureOutput {
    CarrierWindow host;
    ComPtr<IDXGISwapChain> capture;
    ULONGLONG next_poll = 0;
    bool requested = false;
    UINT width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
public:
    void present(ID3D11Device *device, ID3D11DeviceContext *context, HWND window,
                 ID3D11RenderTargetView *source, DXGI_FORMAT output_format, DXGI_COLOR_SPACE_TYPE output_space,
                 UINT w, UINT h) {
        const auto now = GetTickCount64();
        if (now >= next_poll) {
            next_poll = now + 500;
            requested = false;
            if (GetModuleHandleW(L"graphics-hook64.dll")) {
                wchar_t name[64]{};
                swprintf_s(name, L"CaptureHook_KeepAlive%lu", GetCurrentProcessId());
                if (HANDLE session = OpenMutexW(SYNCHRONIZE, FALSE, name)) {
                    requested = true;
                    CloseHandle(session);
                }
            }
            if (!requested) capture.Reset();
        }
        if (!requested || !source) return;
        const bool reconfigure =
            !capture || format != output_format || color_space != output_space || width != w || height != h;
        if (capture && (format != output_format || width != w || height != h)) {
            if (FAILED(capture->ResizeBuffers(0, w, h, output_format, 0))) capture.Reset();
        }
        if (!capture) {
            DXGI_SWAP_CHAIN_DESC desc{};
            desc.OutputWindow = window;
            desc.BufferDesc.Width = w;
            desc.BufferDesc.Height = h;
            if (!host.window && FAILED(host.create(desc, true))) { retry(now); return; }
            desc.OutputWindow = host.window;
            desc.BufferDesc.Format = output_format;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = 2;
            desc.Windowed = TRUE;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            ComPtr<IDXGIDevice> dxgi;
            ComPtr<IDXGIAdapter> adapter;
            ComPtr<IDXGIFactory> factory;
            if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter)) ||
                FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))) ||
                FAILED(factory->CreateSwapChain(device, &desc, &capture))) { retry(now); return; }
        }
        if (reconfigure) {
            ComPtr<IDXGISwapChain3> modern;
            if (SUCCEEDED(capture.As(&modern))) modern->SetColorSpace1(output_space);
            width = w;
            height = h;
            format = output_format;
            color_space = output_space;
        }
        ComPtr<ID3D11Texture2D> destination;
        if (FAILED(capture->GetBuffer(0, IID_PPV_ARGS(&destination)))) { retry(now); return; }
        ComPtr<ID3D11Resource> frame;
        source->GetResource(&frame);
        context->CopyResource(destination.Get(), frame.Get());
        const auto hr = capture->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
        if (FAILED(hr) && hr != DXGI_ERROR_WAS_STILL_DRAWING) retry(now);
    }
private:
    void retry(ULONGLONG now) {
        capture.Reset();
        requested = false;
        next_poll = now + 2000;
    }
};
// Cache the factory so a stationary window does not enumerate GPUs every poll.
// IsCurrent invalidates its output descriptions after a topology or HDR change.
struct DisplayProbe {
    ComPtr<IDXGIFactory1> factory;
    HMONITOR monitor = nullptr;
    ULONGLONG next = 0;
    bool matched = false;
    void poll(HWND window) {
        // Automatic mode follows the display. In manual mode, still read it once
        // so the menu can offer the display's peak as the Peak brightness reset.
        if (!options().automatic_display && display_known()) {
            next = 0;
            return;
        }
        const auto now = GetTickCount64();
        if (now < next) return;
        next = now + 1000;
        const auto current = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
        if (factory && !factory->IsCurrent()) factory.Reset();
        if (factory && matched && current == monitor) return;
        monitor = current;
        matched = false;
        if (monitor && (factory || SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))) {
            for (UINT i = 0;; ++i) {
                ComPtr<IDXGIAdapter1> adapter;
                if (FAILED(factory->EnumAdapters1(i, &adapter))) break;
                for (UINT j = 0;; ++j) {
                    ComPtr<IDXGIOutput> output;
                    if (FAILED(adapter->EnumOutputs(j, &output))) break;
                    ComPtr<IDXGIOutput6> modern;
                    DXGI_OUTPUT_DESC1 desc{};
                    if (SUCCEEDED(output.As(&modern)) && SUCCEEDED(modern->GetDesc1(&desc))
                        && desc.AttachedToDesktop && desc.Monitor == monitor) {
                        matched = true;
                        set_display({true, desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
                                     desc.BitsPerColor, desc.MaxLuminance});
                        return;
                    }
                }
            }
        }
        set_display({});
    }
};
class Output final : public IDXGISwapChain4 {
    std::recursive_mutex output_mutex;
    std::atomic<ULONG> references{1};
    ComPtr<IDXGISwapChain4> ordinary_chain;
    IDXGISwapChain4 *chain = nullptr; // Borrowed while the FG Presenter owns it.
    std::unique_ptr<CarrierWindow> carrier_window;
    ComPtr<IDXGISwapChain> carrier;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    DXGI_SWAP_CHAIN_DESC logical{};
    bool pq = true;
    bool is_hdr = true;
    bool external_hdr = false;
    bool external_color_space_seen = false;
    DXGI_COLOR_SPACE_TYPE external_color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    DXGI_FORMAT output_format = DXGI_FORMAT_UNKNOWN;
    std::unique_ptr<fg::Presenter> generator;
    std::uint64_t generator_generation = 0;
    DisplayProbe display_probe;
    CaptureOutput capture_output;
    BoundedRetry ordinary_retry;
    DXGI_FORMAT last_wanted_format = DXGI_FORMAT_UNKNOWN;
    std::vector<ComPtr<ID3D11Texture2D>> buffers;
    std::vector<ComPtr<ID3D11RenderTargetView>> targets;
    HRESULT allocate() {
        DXGI_SWAP_CHAIN_DESC actual{};
        HRESULT hr = chain->GetDesc(&actual);
        if (FAILED(hr))
            return fail(hr, "HDR swapchain description");
        output_format = actual.BufferDesc.Format;
        external_hdr = is_hdr_format(logical.BufferDesc.Format);
        // XIVRender HDR encoding only runs when we own the SDR->HDR conversion.
        // When an upstream addon (e.g. Lightwarden) already supplied an HDR/10-bit
        // swapchain, pass it straight through without double-encoding PQ.
        is_hdr = !external_hdr &&
                 (output_format == DXGI_FORMAT_R10G10B10A2_UNORM ||
                  output_format == DXGI_FORMAT_R16G16B16A16_FLOAT);
        pq = output_format != DXGI_FORMAT_R16G16B16A16_FLOAT;
        logical.BufferDesc.Width = actual.BufferDesc.Width;
        logical.BufferDesc.Height = actual.BufferDesc.Height;
        buffers.clear();
        targets.clear();
        hdr::register_backbuffer(nullptr);
        // A real, never-presented SDR chain preserves DXGI's special
        // UNORM/sRGB view rules. Plain UNORM textures cannot provide both views
        // and typeless stand-ins change the game's GetDesc contract.
        // D3D11 FLIP_DISCARD (and DISCARD) expose only buffer 0 through GetBuffer();
        // calling GetBuffer(1) on our FLIP_DISCARD carrier returns DXGI_ERROR_INVALID_CALL (0x887A0001).
        const UINT accessible = 1u;
        for (unsigned i = 0; i < accessible; ++i) {
            ComPtr<ID3D11Texture2D> t;
            if (FAILED(hr = carrier->GetBuffer(i, IID_PPV_ARGS(&t))))
                return fail(hr, "native SDR backbuffer acquisition");
            buffers.push_back(std::move(t));
        }
        if (!buffers.empty())
            hdr::register_backbuffer(buffers[0].Get());
        return S_OK;
    }
    HRESULT before(UINT flags) {
        if (flags & DXGI_PRESENT_TEST)
            return S_OK;
        // A failed resize must never turn a recoverable DXGI error into an
        // out-of-bounds access on the next Present. Another resize can retry.
        if (buffers.empty())
            return DXGI_ERROR_INVALID_CALL;
        display_probe.poll(logical.OutputWindow);
        if (generator) {
            std::string error;
            if (!generator->synchronize(error)) {
                fg::report(error);
                chain = generator->chain();
                return E_FAIL;
            }
            chain = generator->chain();
            if (generator_generation != generator->generation()) {
                const auto ready = initialize();
                if (FAILED(ready))
                    return ready;
            }
            if (!generator->prepare_colour(buffers[0].Get(), error)) {
                fg::report(error);
                return E_FAIL;
            }
            if (is_hdr) {
                if(!hdr::present(context.Get(), buffers[0].Get(), generator->target(),
                                 logical.BufferDesc.Width, logical.BufferDesc.Height, pq)) return E_FAIL;
                screenshots::present(context.Get(),generator->target());
            }
            const auto capture_space =
                external_hdr ? external_color_space
                             : (is_hdr ? (pq ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                             : DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)
                                       : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
            capture_output.present(device.Get(), context.Get(), logical.OutputWindow, generator->target(),
                                   output_format, capture_space, logical.BufferDesc.Width, logical.BufferDesc.Height);
            return S_OK;
        }
        // The ordinary D3D11 fallback has no provider handoff to switch formats.
        // Only resize its private display buffers; the game's SDR carrier stays valid.
        const auto cfg = options();
        const auto wanted = external_hdr || !cfg.enabled ? logical.BufferDesc.Format
                            : cfg.output == HdrOutput::ScRgb16Float ? DXGI_FORMAT_R16G16B16A16_FLOAT
                                                                    : DXGI_FORMAT_R10G10B10A2_UNORM;
        if (wanted != last_wanted_format || hdr::consume_retry_request()) {
            last_wanted_format = wanted;
            ordinary_retry.reset();
        }
        const auto now = GetTickCount64();
        if (wanted != output_format && !ordinary_retry.exhausted() &&
            (!ordinary_retry.next_tick || now >= ordinary_retry.next_tick)) {
            const auto old = output_format;
            DXGI_SWAP_CHAIN_DESC desc{};
            if (FAILED(chain->GetDesc(&desc))) return E_FAIL;
            targets.clear();
            auto resize = [&](DXGI_FORMAT format) {
                return chain->ResizeBuffers(0, logical.BufferDesc.Width, logical.BufferDesc.Height, format, desc.Flags);
            };
            HRESULT hr = resize(wanted);
            if (SUCCEEDED(hr)) {
                hr = initialize();
                if (FAILED(hr) && (FAILED(resize(old)) || FAILED(initialize()))) return hr;
            }
            if (FAILED(hr)) {
                const auto detail = "Display format change failed (HRESULT " + std::to_string(hr) +
                                    "); previous output retained";
                const auto diagnosis = diagnose_failure(detail, std::uint32_t(hr));
                const bool will_retry = ordinary_retry.record_failure(now, diagnosis.retryable);
                if (will_retry) {
                    const auto msg = detail + "; automatic retry " + std::to_string(ordinary_retry.attempts) +
                                     "/" + std::to_string(ordinary_retry.max_attempts) + " in " +
                                     std::to_string(ordinary_retry.delay_seconds) + " s";
                    report(msg.c_str());
                } else {
                    const auto msg = detail + " (stopped after " +
                                     std::to_string(ordinary_retry.max_attempts) + " automatic attempts)";
                    hdr::set_failure(msg, std::uint32_t(hr));
                    report(msg.c_str());
                }
            } else {
                ordinary_retry.reset();
                hdr::clear_failure();
            }
        }
        const auto index = chain->GetCurrentBackBufferIndex();
        if (targets.size() <= index)
            targets.resize(index + 1);
        if (!targets[index]) {
            ComPtr<ID3D11Texture2D> b;
            HRESULT hr = chain->GetBuffer(index, IID_PPV_ARGS(&b));
            if (FAILED(hr))
                return hr;
            if (FAILED(hr = device->CreateRenderTargetView(b.Get(), nullptr, &targets[index])))
                return hr;
        }
        const auto source = logical.SwapEffect == DXGI_SWAP_EFFECT_DISCARD ||
                                    logical.SwapEffect == DXGI_SWAP_EFFECT_SEQUENTIAL
                                ? 0
                                : index % unsigned(buffers.size());
        if (!is_hdr) {
            ComPtr<ID3D11Resource> dest;
            targets[index]->GetResource(&dest);
            context->CopyResource(dest.Get(), buffers[source].Get());
            return S_OK;
        }
        if (!hdr::present(context.Get(), buffers[source].Get(), targets[index].Get(),
                          logical.BufferDesc.Width, logical.BufferDesc.Height, pq))
            return E_FAIL;
        screenshots::present(context.Get(),targets[index].Get());
        return S_OK;
    }

  public:
    Output(IDXGISwapChain4 *c, IDXGISwapChain *sdr, std::unique_ptr<CarrierWindow> host, ID3D11Device *d,
           const DXGI_SWAP_CHAIN_DESC &desc, std::unique_ptr<fg::Presenter> fg_owner)
        : ordinary_chain(fg_owner ? nullptr : c), chain(c), carrier_window(std::move(host)), carrier(sdr),
          device(d), logical(desc), generator(std::move(fg_owner)) {
        d->GetImmediateContext(&context);
    }
    ~Output() {
        fg::diagnostics::Scope phase("shutdown.output");
        // The provider context owns the swapchain proxy. Release our extra
        // proxy reference before destroying that context, never afterward.
        // Presenter retains its own chain until it has drained the queue.
        if (generator) {
            chain = nullptr;
            generator.reset();
        }
    }
    HRESULT initialize() {
        HRESULT hr = allocate();
        if (FAILED(hr)) {
            return hr;
        }
        UINT support = 0;
        const auto space = external_hdr ? external_color_space
                           : (is_hdr ? (pq ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                           : DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)
                                     : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        if (!external_hdr || external_color_space_seen) {
            hr = chain->CheckColorSpaceSupport(space, &support);
            if (FAILED(hr) || !(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT))
                return fail(FAILED(hr) ? hr : DXGI_ERROR_UNSUPPORTED, "HDR color-space support");
            hr = chain->SetColorSpace1(space);
            if (FAILED(hr))
                return fail(hr, "HDR color-space activation");
        }
        if (is_hdr && !warmup(context.Get(), logical.BufferDesc.Width, logical.BufferDesc.Height))
            return fail(E_OUTOFMEMORY, "HDR working image initialization");
        DXGI_SWAP_CHAIN_DESC observed{};
        hr = chain->GetDesc(&observed);
        if (FAILED(hr))
            return hr;
        const UINT info[]{UINT(observed.BufferDesc.Format), UINT(space)};
        chain->SetPrivateData(output_info, sizeof(info), info);
        DXGI_SWAP_CHAIN_DESC transport{};
        if (SUCCEEDED(carrier->GetDesc(&transport))) {
            const TransportInfo data{reinterpret_cast<std::uint64_t>(transport.OutputWindow),
                                     UINT(transport.SwapEffect), transport.BufferCount};
            chain->SetPrivateData(transport_info, sizeof(data), &data);
        }
        if (generator) {
            generator_generation = generator->generation();
        }
        if (external_hdr) {
            hdr::set_external_passthrough(true);
            if (lightwarden::present())
                lightwarden::set_hdr_deferred(true);
            hdr::defer(lightwarden::present() ? "Deferred to Lightwarden HDR output (passthrough active)"
                                              : "External HDR output active (passthrough)");
        } else {
            hdr::set_external_passthrough(false);
            commit_output(is_hdr);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
        std::lock_guard lock(output_mutex);
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (id == __uuidof(IUnknown) || id == __uuidof(IDXGIObject) || id == __uuidof(IDXGIDeviceSubObject) ||
            id == __uuidof(IDXGISwapChain) || id == __uuidof(IDXGISwapChain1) ||
            id == __uuidof(IDXGISwapChain2) || id == __uuidof(IDXGISwapChain3) ||
            id == __uuidof(IDXGISwapChain4)) {
            *out = static_cast<IDXGISwapChain4 *>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++references;
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto n = --references;
        if (!n)
            delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE GetBuffer(UINT index, REFIID id, void **out) override {
        std::lock_guard lock(output_mutex);
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (index >= buffers.size())
            return DXGI_ERROR_INVALID_CALL;
        if (index == 0)
            hdr::register_backbuffer(buffers[0].Get());
        return buffers[index]->QueryInterface(id, out);
    }
    HRESULT STDMETHODCALLTYPE Present(UINT sync, UINT flags) override {
        fg::diagnostics::Scope phase("output.present");
        const auto preparation_started = fg::TimingClock::now();
        if (fg::options().force_borderless && !(flags & DXGI_PRESENT_TEST)) {
            HWND hwnd = nullptr;
            ComPtr<IDXGISwapChain4> fs_chain;
            {
                std::lock_guard hwnd_lock(output_mutex);
                hwnd = logical.OutputWindow;
                if (!generator)
                    fs_chain = chain;
            }
            if (fs_chain) {
                BOOL fs = FALSE;
                if (SUCCEEDED(fs_chain->GetFullscreenState(&fs, nullptr)) && fs) {
                    if (SUCCEEDED(fs_chain->SetFullscreenState(FALSE, nullptr))) {
                        std::lock_guard hwnd_lock(output_mutex);
                        logical.Windowed = TRUE;
                    }
                }
            }
            apply_borderless_window(hwnd, false);
        }
        auto presentation =
            generator ? generator->lock_presentation() : std::unique_lock<std::recursive_mutex>{};
        d3d11_work::Guard context_owner;
        std::unique_lock lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        const auto ready = before(flags);
        if (generator && !(flags & DXGI_PRESENT_TEST))
            fg::note_timing(fg::TimingPhase::OutputPreparation, fg::elapsed_ms(preparation_started));
        if (FAILED(ready))
            return ready;
        bool sealed = false;
        const auto release_render_context = [&] {
            // Seal only this composed frame while its metadata is still ours.
            // Release both context_owner and output_mutex before the provider's
            // pacing wait so frame N+1 can call GetBuffer(0)/GetDesc() without
            // stalling behind the FG burst (presentation lock still guards ResizeBuffers).
            finish_frame();
            sealed = true;
            context_owner.lock.unlock();
            lock.unlock();
        };
        const auto is_focused = [&] {
            const auto fg = GetForegroundWindow();
            return fg && (fg == logical.OutputWindow || IsChild(logical.OutputWindow, fg) ||
                          GetWindow(fg, GW_OWNER) == logical.OutputWindow);
        };
        HRESULT hr = S_OK;
        if (generator) {
            hr = generator->present(sync, flags, is_focused(), release_render_context);
        } else {
            ComPtr<IDXGISwapChain4> local_chain = chain;
            context_owner.lock.unlock();
            lock.unlock();
            hr = local_chain->Present(sync, flags);
        }
        if (!sealed && !(flags & DXGI_PRESENT_TEST) && SUCCEEDED(hr))
            finish_frame();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE Present1(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS *) override {
        fg::diagnostics::Scope phase("output.present1");
        const auto preparation_started = fg::TimingClock::now();
        if (fg::options().force_borderless && !(flags & DXGI_PRESENT_TEST)) {
            HWND hwnd = nullptr;
            ComPtr<IDXGISwapChain4> fs_chain;
            {
                std::lock_guard hwnd_lock(output_mutex);
                hwnd = logical.OutputWindow;
                if (!generator)
                    fs_chain = chain;
            }
            if (fs_chain) {
                BOOL fs = FALSE;
                if (SUCCEEDED(fs_chain->GetFullscreenState(&fs, nullptr)) && fs) {
                    if (SUCCEEDED(fs_chain->SetFullscreenState(FALSE, nullptr))) {
                        std::lock_guard hwnd_lock(output_mutex);
                        logical.Windowed = TRUE;
                    }
                }
            }
            apply_borderless_window(hwnd, false);
        }
        auto presentation =
            generator ? generator->lock_presentation() : std::unique_lock<std::recursive_mutex>{};
        d3d11_work::Guard context_owner;
        std::unique_lock lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        const auto ready = before(flags);
        if (generator && !(flags & DXGI_PRESENT_TEST))
            fg::note_timing(fg::TimingPhase::OutputPreparation, fg::elapsed_ms(preparation_started));
        if (FAILED(ready))
            return ready;
        DXGI_PRESENT_PARAMETERS full{};
        bool sealed = false;
        const auto release_render_context = [&] {
            finish_frame();
            sealed = true;
            context_owner.lock.unlock();
            lock.unlock();
        };
        const auto is_focused = [&] {
            const auto fg = GetForegroundWindow();
            return fg && (fg == logical.OutputWindow || IsChild(logical.OutputWindow, fg) ||
                          GetWindow(fg, GW_OWNER) == logical.OutputWindow);
        };
        HRESULT hr = S_OK;
        if (generator) {
            hr = generator->present(sync, flags, is_focused(), release_render_context);
        } else {
            ComPtr<IDXGISwapChain4> local_chain = chain;
            context_owner.lock.unlock();
            lock.unlock();
            hr = local_chain->Present1(sync, flags, &full);
        }
        if (!sealed && !(flags & DXGI_PRESENT_TEST) && SUCCEEDED(hr))
            finish_frame();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC *out) override {
        std::lock_guard lock(output_mutex);
        if (!out)
            return E_POINTER;
        *out = logical;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1 *out) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        if (!out)
            return E_POINTER;
        HRESULT hr = chain->GetDesc1(out);
        if (SUCCEEDED(hr)) {
            out->Width = logical.BufferDesc.Width;
            out->Height = logical.BufferDesc.Height;
            out->Format = logical.BufferDesc.Format;
            out->BufferCount = logical.BufferCount;
            out->BufferUsage = logical.BufferUsage;
            out->SwapEffect = logical.SwapEffect;
            out->Flags = logical.Flags;
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count, UINT w, UINT h, DXGI_FORMAT format,
                                            UINT flags) override {
        auto presentation =
            generator ? generator->lock_presentation() : std::unique_lock<std::recursive_mutex>{};
        d3d11_work::Guard context_owner;
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        if (flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)
            return DXGI_ERROR_INVALID_CALL;
        if (generator) {
            std::string error;
            if (!generator->drain(10000, error)) {
                fg::report(error);
                return FAILED(device->GetDeviceRemovedReason()) ? DXGI_ERROR_DEVICE_REMOVED
                                                                : DXGI_ERROR_WAS_STILL_DRAWING;
            }
        }
        auto next = logical;
        if (count)
            next.BufferCount = count;
        if (format != DXGI_FORMAT_UNKNOWN)
            next.BufferDesc.Format = format;
        next.Flags = flags;
        // Zero dimensions refer to the game client, not the private carrier HWND.
        RECT client{};
        if ((!w || !h) && !GetClientRect(logical.OutputWindow, &client))
            return E_INVALIDARG;
        targets.clear();
        buffers.clear();
        hdr::register_backbuffer(nullptr);
        if (!w)
            w = UINT(std::max(1L, client.right));
        if (!h)
            h = UINT(std::max(1L, client.bottom));
        auto hr = carrier->ResizeBuffers(std::max(2u, next.BufferCount), w, h, next.BufferDesc.Format, 0);
        if (FAILED(hr)) {
            allocate();
            return hr;
        }
        UINT private_flags = flags;
        DXGI_FORMAT target_format = output_format;
        const bool ext_hdr_changed =
            generator && (is_hdr_format(next.BufferDesc.Format) != is_hdr_format(logical.BufferDesc.Format));
        const bool next_ext_hdr = is_hdr_format(next.BufferDesc.Format);
        if (generator) {
            // Provider chains can require immutable creation flags (notably
            // Enabler's waitable swapchain). Preserve the actual chain's flags
            // instead of replacing them with the game's carrier flags.
            DXGI_SWAP_CHAIN_DESC1 actual{};
            hr = chain->GetDesc1(&actual);
            if (SUCCEEDED(hr)) private_flags = actual.Flags;
            if (ext_hdr_changed) {
                const auto cfg = options();
                target_format = next_ext_hdr
                    ? next.BufferDesc.Format
                    : (cfg.enabled ? (cfg.output == HdrOutput::ScRgb16Float ? DXGI_FORMAT_R16G16B16A16_FLOAT
                                                                           : DXGI_FORMAT_R10G10B10A2_UNORM)
                                   : DXGI_FORMAT_R8G8B8A8_UNORM);
            }
        } else {
            if (!is_hdr || is_hdr_format(next.BufferDesc.Format))
                target_format = next.BufferDesc.Format;
            DXGI_SWAP_CHAIN_DESC1 actual{};
            if (SUCCEEDED(chain->GetDesc1(&actual)))
                private_flags = actual.Flags;
            if (fg::options().force_borderless)
                private_flags &= ~DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
        }
        if (SUCCEEDED(hr))
            hr = chain->ResizeBuffers(generator ? 3u : std::max(2u, next.BufferCount), w, h, target_format,
                                      private_flags);
        if (FAILED(hr)) {
            // The actual chain kept its old dimensions. Restore its carrier
            // too, allowing the caller to continue or retry after DXGI fails.
            if (SUCCEEDED(carrier->ResizeBuffers(std::max(2u, logical.BufferCount), logical.BufferDesc.Width,
                                                 logical.BufferDesc.Height, logical.BufferDesc.Format, 0)))
                allocate();
            return hr;
        }
        if (generator) {
            if (ext_hdr_changed)
                generator->set_external_hdr(next_ext_hdr, next.BufferDesc.Format, target_format);
            std::string error;
            if (!generator->resize(w, h, error)) {
                fg::report(error);
                logical = next;
                allocate();
                return E_FAIL;
            }
        }
        logical = next;
        finish_frame();
        return initialize();
    }
    HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT count, UINT w, UINT h, DXGI_FORMAT format, UINT flags,
                                             const UINT *, IUnknown *const *) override {
        return ResizeBuffers(count, w, h, format, flags);
    }
    UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override {
        std::lock_guard lock(output_mutex);
        if (!chain || buffers.empty())
            return 0;
        return logical.SwapEffect == DXGI_SWAP_EFFECT_DISCARD ||
                       logical.SwapEffect == DXGI_SWAP_EFFECT_SEQUENTIAL
                   ? 0
                   : chain->GetCurrentBackBufferIndex() % unsigned(buffers.size());
    }
    HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE requested_space) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        if (external_hdr) {
            const HRESULT hr = chain->SetColorSpace1(requested_space);
            if (SUCCEEDED(hr)) {
                external_color_space_seen = true;
                external_color_space = requested_space;
                if (generator)
                    generator->set_external_color_space(requested_space);
                const UINT info[]{UINT(output_format), UINT(requested_space)};
                chain->SetPrivateData(output_info, sizeof(info), info);
            }
            return hr;
        }
        return chain->SetColorSpace1(!is_hdr ? DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
                                             : (pq ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                                   : DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709));
    }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID a, UINT b, const void *c) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->SetPrivateData(a, b, c);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID a, const IUnknown *b) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->SetPrivateDataInterface(a, b);
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID a, UINT *b, void *c) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->GetPrivateData(a, b, c);
    }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID a, void **b) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->GetParent(a, b);
    }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID a, void **b) override {
        std::lock_guard lock(output_mutex);
        return device->QueryInterface(a, b);
    }
    HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL a, IDXGIOutput *b) override {
        auto presentation =
            generator ? generator->lock_presentation() : std::unique_lock<std::recursive_mutex>{};
        d3d11_work::Guard context_owner;
        std::unique_lock lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        if (a && fg::options().force_borderless) {
            const HWND hwnd = logical.OutputWindow;
            logical.Windowed = TRUE;
            lock.unlock();
            context_owner.lock.unlock();
            if (presentation.owns_lock())
                presentation.unlock();
            apply_borderless_window(hwnd, true);
            return S_OK;
        }
        if (generator) {
            std::string error;
            if (!generator->drain(10000, error)) {
                fg::report(error);
                return FAILED(device->GetDeviceRemovedReason()) ? DXGI_ERROR_DEVICE_REMOVED
                                                                : DXGI_ERROR_WAS_STILL_DRAWING;
            }
        }
        const auto hr = chain->SetFullscreenState(a, b);
        if (SUCCEEDED(hr))
            logical.Windowed = !a;
        return hr;
    }
    HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL *a, IDXGIOutput **b) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->GetFullscreenState(a, b);
    }
    HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC *a) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->ResizeTarget(a);
    }
    HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput **a) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->GetContainingOutput(a);
    }
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS *a) override {
        if (generator)
            fg::note_presentation_query(3);
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->GetFrameStatistics(a);
    }
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT *a) override {
        if (generator)
            fg::note_presentation_query(4);
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->GetLastPresentCount(a);
    }
    HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC *a) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->GetFullscreenDesc(a);
    }
    HRESULT STDMETHODCALLTYPE GetHwnd(HWND *a) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->GetHwnd(a);
    }
    HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID a, void **b) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->GetCoreWindow(a, b);
    }
    BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return 0;
        return chain->IsTemporaryMonoSupported();
    }
    HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput **a) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->GetRestrictToOutput(a);
    }
    HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA *a) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->SetBackgroundColor(a);
    }
    HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA *a) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->GetBackgroundColor(a);
    }
    HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION a) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->SetRotation(a);
    }
    HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION *a) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->GetRotation(a);
    }
    HRESULT STDMETHODCALLTYPE SetSourceSize(UINT a, UINT b) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->SetSourceSize(a, b);
    }
    HRESULT STDMETHODCALLTYPE GetSourceSize(UINT *a, UINT *b) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->GetSourceSize(a, b);
    }
    HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT a) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        if (generator)
            fg::note_presentation_query(0);
        // The private provider owns its pacing policy. Preserve the native
        // SDR contract instead of changing the SDK's internal waitable queue.
        ComPtr<IDXGISwapChain2> native;
        const auto hr = carrier.As(&native);
        return SUCCEEDED(hr) ? native->SetMaximumFrameLatency(a) : hr;
    }
    HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT *a) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        if (generator)
            fg::note_presentation_query(1);
        ComPtr<IDXGISwapChain2> native;
        const auto hr = carrier.As(&native);
        return SUCCEEDED(hr) ? native->GetMaximumFrameLatency(a) : hr;
    }
    HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return nullptr;
        if (generator)
            fg::note_presentation_query(2);
        // SL always creates an internal waitable object even when the game
        // requested none. Exposing it lets two independent waiters consume
        // its signals, starving the SDK pacer. The carrier is never presented.
        return nullptr;
    }
    HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F *a) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->SetMatrixTransform(a);
    }
    HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F *a) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->GetMatrixTransform(a);
    }
    HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE a, UINT *b) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->CheckColorSpaceSupport(a, b);
    }
    HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE a, UINT b, void *c) override {
        std::lock_guard lock(output_mutex);
        if (!chain)
            return DXGI_ERROR_DEVICE_REMOVED;
        return chain->SetHDRMetaData(a, b, c);
    }
};
using Create = HRESULT(STDMETHODCALLTYPE *)(IDXGIFactory *, IUnknown *, DXGI_SWAP_CHAIN_DESC *,
                                            IDXGISwapChain **);
using CreateHwnd = HRESULT(STDMETHODCALLTYPE *)(IDXGIFactory2 *, IUnknown *, HWND,
                                                const DXGI_SWAP_CHAIN_DESC1 *,
                                                const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *, IDXGIOutput *,
                                                IDXGISwapChain1 **);
Create original = nullptr;
CreateHwnd original_hwnd = nullptr;
std::vector<void *> hooks;
thread_local bool creating = false;
const wchar_t *output_window_class = L"FFXIVGAME";
bool eligible(IUnknown *d, HWND window, const DXGI_SWAP_CHAIN_DESC &desc, ComPtr<ID3D11Device> &device) {
    if (creating || !d || !matches_output_window(window) || desc.SampleDesc.Count != 1 ||
        (desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) ||
        (desc.SwapEffect != DXGI_SWAP_EFFECT_DISCARD && desc.SwapEffect != DXGI_SWAP_EFFECT_SEQUENTIAL &&
         desc.SwapEffect != DXGI_SWAP_EFFECT_FLIP_DISCARD && desc.SwapEffect != DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL) ||
        (desc.BufferDesc.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
         desc.BufferDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
         desc.BufferDesc.Format != DXGI_FORMAT_R10G10B10A2_UNORM))
        return false;
    DWORD pid = 0;
    RECT r{};
    if (!GetWindowThreadProcessId(window, &pid) || pid != GetCurrentProcessId() ||
        !GetClientRect(window, &r) || r.right - r.left < 640 || r.bottom - r.top < 360)
        return false;
    if (FAILED(d->QueryInterface(IID_PPV_ARGS(&device))))
        return false;
    device = d3d11_identity::native_device(device.Get());
    return bool(device);
}
HRESULT wrap(IDXGISwapChain *raw, IDXGISwapChain *sdr, std::unique_ptr<CarrierWindow> &host, ID3D11Device *d,
             const DXGI_SWAP_CHAIN_DESC &desc, IDXGISwapChain **out,
             std::unique_ptr<fg::Presenter> generator = {}) {
    const bool owns_generator = (generator != nullptr);
    const auto drop_caller_raw = [&] {
        if (owns_generator && out && *out == raw) {
            raw->Release();
            *out = nullptr;
        }
    };
    ComPtr<IDXGISwapChain4> chain;
    if (FAILED(raw->QueryInterface(IID_PPV_ARGS(&chain)))) {
        drop_caller_raw();
        return E_NOINTERFACE;
    }
    auto *proxy =
        new (std::nothrow) Output(chain.Get(), sdr, std::move(host), d, desc, std::move(generator));
    if (!proxy) {
        chain.Reset();
        drop_caller_raw();
        return E_OUTOFMEMORY;
    }
    const auto hr = proxy->initialize();
    if (FAILED(hr)) {
        // Release local/caller swapchain proxy references before ~Output()
        // destroys the owning fg::Presenter (prevents UAF on proxy Release).
        chain.Reset();
        drop_caller_raw();
        proxy->Release();
        return hr;
    }
    raw->Release();
    *out = proxy;
    if (active())
        report("HDR presentation active; native and ReShade buffers remain SDR");
    return S_OK;
}
HRESULT STDMETHODCALLTYPE create(IDXGIFactory *f, IUnknown *d, DXGI_SWAP_CHAIN_DESC *desc,
                                 IDXGISwapChain **out) {
    ComPtr<ID3D11Device> device;
    if (!desc || !out || !eligible(d, desc->OutputWindow, *desc, device)) {
        if (!creating && desc && matches_output_window(desc->OutputWindow)) {
            if (is_hdr_format(desc->BufferDesc.Format)) {
                hdr::set_external_passthrough(true);
                if (lightwarden::present())
                    lightwarden::set_hdr_deferred(true);
                hdr::defer(lightwarden::present() ? "Deferred to Lightwarden HDR output"
                                                  : "External HDR swapchain active; XIVRender HDR deferred");
            }
            std::ostringstream msg;
            msg << "FG swapchain skipped by eligibility check (format=" << unsigned(desc->BufferDesc.Format)
                << ", swap_effect=" << unsigned(desc->SwapEffect)
                << ", flags=0x" << std::hex << desc->Flags << std::dec
                << ", samples=" << desc->SampleDesc.Count << ')';
            fg::report(msg.str());
        }
        return original(f, d, desc, out);
    }
    setup_failure.clear();
    DisplayProbe{}.poll(desc->OutputWindow);
    const auto config = options();
    const bool external_hdr = is_hdr_format(desc->BufferDesc.Format);
    const bool start_hdr = !external_hdr && (config.automatic_display ? config.enabled : active());
    auto hdr = *desc;
    hdr.BufferDesc.Format = external_hdr || !start_hdr                    ? desc->BufferDesc.Format
                            : config.output == HdrOutput::ScRgb16Float    ? DXGI_FORMAT_R16G16B16A16_FLOAT
                                                                          : DXGI_FORMAT_R10G10B10A2_UNORM;
    hdr.BufferCount = std::max(2u, hdr.BufferCount);
    hdr.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (fg::options().force_borderless) {
        hdr.Windowed = TRUE;
        hdr.Flags &= ~DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
        apply_borderless_window(desc->OutputWindow);
    }
    creating = true;
    ComPtr<IDXGISwapChain> sdr;
    auto native = *desc;
    auto host = std::make_unique<CarrierWindow>();
    auto hr = host->create(*desc);
    native.OutputWindow = host->window;
    native.Windowed = TRUE;
    native.BufferDesc.Width = host->width;
    native.BufferDesc.Height = host->height;
    native.BufferCount = std::max(2u, native.BufferCount);
    native.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    native.Flags = 0;
    native.BufferUsage |= DXGI_USAGE_SHADER_INPUT;
    if (SUCCEEDED(hr))
        hr = original(f, d, &native, &sdr);
    if (FAILED(hr)) {
        fail(hr, "SDR carrier swapchain creation");
        fg::report("FG unavailable: " + setup_failure);
    }
    std::unique_ptr<fg::Presenter> generator;
    if (SUCCEEDED(hr)) {
        auto candidate = std::make_unique<fg::Presenter>();
        auto desired = hdr;
        if (!start_hdr && !external_hdr)
            desired.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desired.BufferDesc.Width = host->width;
        desired.BufferDesc.Height = host->height;
        std::string error;
        if (candidate->initialize(device.Get(), f, desc->OutputWindow, desired, desired.BufferDesc.Format,
                                  error, external_hdr)) {
            *out = candidate->chain();
            (*out)->AddRef();
            generator = std::move(candidate);
        } else
            fg::report("FG unavailable: " + error);
    }
    if (SUCCEEDED(hr) && !generator && !start_hdr && (!config.automatic_display || external_hdr)) {
        creating = false;
        sdr.Reset();
        return original(f, d, desc, out);
    }
    if (SUCCEEDED(hr) && !generator) {
        hr = original(f, d, &hdr, out);
        if (FAILED(hr))
            fail(hr, "HDR display swapchain creation");
    }
    creating = false;
    if (SUCCEEDED(hr)) {
        hr = wrap(*out, sdr.Get(), host, device.Get(), *desc, out, std::move(generator));
        if (SUCCEEDED(hr))
            return hr;
        if (!setup_failure.empty())
            fg::report("FG unavailable: " + setup_failure);
        if (*out) {
            (*out)->Release();
            *out = nullptr;
        }
    }
    sdr.Reset();
    disable_output(hr);
    return original(f, d, desc, out);
}
HRESULT STDMETHODCALLTYPE create_hwnd(IDXGIFactory2 *f, IUnknown *d, HWND window,
                                      const DXGI_SWAP_CHAIN_DESC1 *desc,
                                      const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *full, IDXGIOutput *restrict_to,
                                      IDXGISwapChain1 **out) {
    DXGI_SWAP_CHAIN_DESC logical{};
    if (desc) {
        logical.BufferDesc.Width = desc->Width;
        logical.BufferDesc.Height = desc->Height;
        logical.BufferDesc.Format = desc->Format;
        logical.SampleDesc = desc->SampleDesc;
        logical.BufferCount = desc->BufferCount;
        logical.BufferUsage = desc->BufferUsage;
        logical.SwapEffect = desc->SwapEffect;
        logical.Flags = desc->Flags;
        logical.OutputWindow = window;
        logical.Windowed = !full || full->Windowed;
    }
    ComPtr<ID3D11Device> device;
    if (!desc || !out || !eligible(d, window, logical, device)) {
        if (!creating && desc && matches_output_window(window) && is_hdr_format(desc->Format)) {
            hdr::set_external_passthrough(true);
            if (lightwarden::present())
                lightwarden::set_hdr_deferred(true);
            hdr::defer(lightwarden::present() ? "Deferred to Lightwarden HDR output"
                                              : "External HDR swapchain active; XIVRender HDR deferred");
        }
        return original_hwnd(f, d, window, desc, full, restrict_to, out);
    }
    if (!restrict_to) {
        IDXGISwapChain *base = nullptr;
        auto hr = create(f, d, &logical, &base);
        if (FAILED(hr))
            return hr;
        hr = base->QueryInterface(IID_PPV_ARGS(out));
        base->Release();
        return hr;
    }
    setup_failure.clear();
    DisplayProbe{}.poll(window);
    const auto config = options();
    const bool external_hdr = is_hdr_format(desc->Format);
    auto hdr = *desc;
    hdr.Format = external_hdr || !config.enabled                  ? desc->Format
                 : config.output == HdrOutput::ScRgb16Float       ? DXGI_FORMAT_R16G16B16A16_FLOAT
                                                                  : DXGI_FORMAT_R10G10B10A2_UNORM;
    hdr.BufferCount = std::max(2u, hdr.BufferCount);
    hdr.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC full_copy{};
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *effective_full = full;
    if (fg::options().force_borderless) {
        hdr.Flags &= ~DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
        if (full) {
            full_copy = *full;
            full_copy.Windowed = TRUE;
            effective_full = &full_copy;
        }
        apply_borderless_window(window);
    }
    creating = true;
    ComPtr<IDXGISwapChain1> sdr;
    auto native = *desc;
    auto host = std::make_unique<CarrierWindow>();
    auto hr = host->create(logical);
    native.Width = host->width;
    native.Height = host->height;
    native.BufferCount = std::max(2u, native.BufferCount);
    native.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    native.Flags = 0;
    native.BufferUsage |= DXGI_USAGE_SHADER_INPUT;
    if (SUCCEEDED(hr))
        hr = original_hwnd(f, d, host->window, &native, nullptr, nullptr, &sdr);
    if (FAILED(hr)) {
        fail(hr, "SDR carrier swapchain creation");
        fg::report("FG unavailable: " + setup_failure);
    }
    if (SUCCEEDED(hr)) {
        hr = original_hwnd(f, d, window, &hdr, effective_full, restrict_to, out);
        if (FAILED(hr))
            fail(hr, "HDR display swapchain creation");
    }
    creating = false;
    if (SUCCEEDED(hr)) {
        IDXGISwapChain *base = *out;
        hr = wrap(base, sdr.Get(), host, device.Get(), logical, &base);
        if (SUCCEEDED(hr)) {
            *out = static_cast<IDXGISwapChain1 *>(base);
            return hr;
        }
        (*out)->Release();
        *out = nullptr;
    }
    sdr.Reset();
    disable_output(hr);
    return original_hwnd(f, d, window, desc, full, restrict_to, out);
}
} // namespace
bool matches_output_window(HWND window) {
    wchar_t name[256]{};
    return window && GetClassNameW(window, name, int(std::size(name))) && wcscmp(name, output_window_class) == 0;
}
bool install_output(std::string &error, const wchar_t *window_class) {
    output_window_class = window_class;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        error = "HDR DXGI factory unavailable";
        return false;
    }
    ComPtr<IUnknown> unwrapped;
    if (SUCCEEDED(factory->QueryInterface(d3d12_identity::unwrapped_object,
                                          reinterpret_cast<void **>(unwrapped.GetAddressOf())))) {
        ComPtr<IDXGIFactory2> raw;
        if (FAILED(unwrapped.As(&raw))) {
            error = "HDR factory identity unavailable";
            return false;
        }
        factory = std::move(raw);
    }
    auto **v = *reinterpret_cast<void ***>(factory.Get());
    const auto add = [&](unsigned index, void *hook, void **saved) {
        void *t = v[index];
        if (MH_CreateHook(t, hook, saved) != MH_OK)
            return false;
        hooks.push_back(t);
        return true;
    };
    if (!add(10, reinterpret_cast<void *>(create), reinterpret_cast<void **>(&original)) ||
        !add(15, reinterpret_cast<void *>(create_hwnd), reinterpret_cast<void **>(&original_hwnd))) {
        remove_output();
        error = "HDR output factory hook unavailable";
        return false;
    }
    if (minhook_batch::enable_all(hooks) != MH_OK) {
        remove_output();
        error = "HDR output hook activation failed";
        return false;
    }
    return true;
}
void remove_output() {
    minhook_batch::disable_all(hooks); /* Native creation can be inside another addon; retain disabled trampolines through
                                          teardown. */
    hooks.clear();
}
} // namespace xivrender::hdr
