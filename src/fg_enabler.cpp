#include "xivrender/fg_backend.hpp"
#include "xivrender/fg_diagnostics.hpp"
#include "xivrender/gpu_telemetry.hpp"
#include "xivrender/ngx_parameters.hpp"
#include "xivrender/enabler_pacing.hpp"
#include "xivrender/enabler_camera.hpp"
#include "xivrender/enabler_ui.hpp"
#include <nvsdk_ngx.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <stdexcept>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <atomic>
#include <fstream>
#include <vector>
#include <d3d12sdklayers.h>

namespace xivrender::fg {
namespace {
using Microsoft::WRL::ComPtr;
void transition(ID3D12GraphicsCommandList *cmd, ID3D12Resource *image,
                D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {image, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    cmd->ResourceBarrier(1, &b);
}
bool checked(HRESULT result, const char *operation, std::string &error) {
    if (SUCCEEDED(result)) return true;
    error = std::string(operation) + ": " + std::to_string(unsigned(result));
    return false;
}
bool ngx_checked(NVSDK_NGX_Result result, const char *operation, std::string &error) {
    if (NVSDK_NGX_SUCCEED(result)) return true;
    error = std::string(operation) + ": " + std::to_string(unsigned(result));
    return false;
}
// Explicit headless API: never install this library as a game DLL proxy or
// replace the native DLSS model. Each output belongs to this private device.
class Enabler final : public Backend {
    HMODULE library = nullptr;
    using Init = NVSDK_NGX_Result (*)(unsigned long long, const wchar_t *, ID3D12Device *,
                                     NVSDK_NGX_Version, const NVSDK_NGX_FeatureCommonInfo *);
    using Populate = NVSDK_NGX_Result (*)(NVSDK_NGX_Parameter *);
    using Create = NVSDK_NGX_Result (*)(ID3D12GraphicsCommandList *, NVSDK_NGX_Feature,
                                        NVSDK_NGX_Parameter *, NVSDK_NGX_Handle **);
    using Evaluate = NVSDK_NGX_Result (*)(ID3D12GraphicsCommandList *, const NVSDK_NGX_Handle *,
                                          NVSDK_NGX_Parameter *, PFN_NVSDK_NGX_ProgressCallback);
    using Release = NVSDK_NGX_Result (*)(NVSDK_NGX_Handle *);
    using Shutdown = NVSDK_NGX_Result (*)(ID3D12Device *);
    Init init = nullptr;
    Populate populate = nullptr;
    Create create_feature = nullptr;
    Evaluate evaluate = nullptr;
    Release release = nullptr;
    Shutdown shutdown = nullptr;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue, display_queue;
    struct DisplaySlot {
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> commands;
        std::uint64_t done = 0;
    };
    std::array<DisplaySlot, 6> display_slots;
    unsigned display_cursor = 0;
    ComPtr<ID3D12Fence> fence;
    HANDLE event = nullptr, timer = nullptr;
    std::uint64_t serial = 0, real_frames = 0;
    std::atomic<std::uint64_t> total{0};
    NVSDK_NGX_Handle *feature = nullptr;
    NgxParameters parameters;
    std::filesystem::path cache;
    std::array<ComPtr<ID3D12Resource>, 5> generated;
    ComPtr<ID3D12Resource> real;
    unsigned width = 0, height = 0, ready = 0, maximum_factor = 2;
    std::atomic<unsigned> last{1};
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool initialized = false, reset_next = true;
    double frame_ms = 16.67;
    float max_output_fps=0;
    bool allow_tearing = false;
    bool prepared_current = false;
    double previous_queue_wait_ms = 0;
    EnablerCadence cadence;
    EnablerCameraHistory camera_history;
    EnablerUi ui_compositor;
    bool ui_mode_known=false,previous_ui_mode=false;
    ComPtr<ID3D12QueryHeap> timing_heap;
    ComPtr<ID3D12Resource> timing_readback;
    UINT64 timing_frequency=0, previous_tick=0;
    struct Group {
        std::array<ComPtr<ID3D12Resource>, 5> generated;
        ComPtr<ID3D12Resource> real;
        unsigned count = 0, interval = 0, flags = 0;
        std::uint64_t frame = 0;
        std::uint64_t produced = 0;
        double milliseconds = 16.67;
        float max_output_fps=0;
        bool busy = false;
        bool reset = true;
        bool timed = false;
    };
    // One group may be displayed while the next is produced. A third group
    // adds a whole real-frame interval of input age without adding overlap.
    // The consumer fence and busy flag still protect every group's images.
    std::array<Group, 2> groups;
    unsigned current = 0;
    ComPtr<ID3D12Resource> carrier;
    ComPtr<IDXGISwapChain4> output;
    ComPtr<ID3D12Fence> display_fence;
    HANDLE display_event = nullptr;
    std::uint64_t display_serial = 0;
    std::mutex mutex;
    std::condition_variable available;
    std::deque<unsigned> pending;
    std::thread worker;
    bool quitting = false;
    bool input_throttle = false; // guarded by mutex; stop cancels sleeping input calls
    std::atomic<HRESULT> worker_result{S_OK};
    std::uint64_t current_frame = 0;
    std::function<void(unsigned, std::uint64_t)> present_markers;
    bool audit(std::string &error) {
        if (!probe_debug_enabled()) return true;
        ComPtr<ID3D12InfoQueue> debug;
        if (SUCCEEDED(device.As(&debug))) {
            bool failed = false;
            const auto count = debug->GetNumStoredMessagesAllowedByRetrievalFilter();
            for (UINT64 i = 0; i < count; ++i) {
                SIZE_T size = 0; debug->GetMessage(i, nullptr, &size);
                std::vector<unsigned char> bytes(size);
                auto *message = reinterpret_cast<D3D12_MESSAGE *>(bytes.data());
                if (SUCCEEDED(debug->GetMessage(i, message, &size)) && message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
                    diagnostics::event("enabler.debug_error", 0, message->ID, 0, 0, 0, message->pDescription);
                    failed = true;
                }
            }
            debug->ClearStoredMessages();
            if (failed) { error = "Enabler D3D12 debug validation failed"; return false; }
        }
        if (!ready || (real_frames != 25 && real_frames != 45 && real_frames != 85)) return true;
        ComPtr<ID3D12CommandAllocator> a;
        ComPtr<ID3D12GraphicsCommandList> c;
        if (!checked(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)), "Audit allocator", error) ||
            !checked(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, a.Get(), nullptr, IID_PPV_ARGS(&c)), "Audit commands", error)) return false;
        const auto desc = real->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
        UINT rows = 0; UINT64 row_bytes = 0, bytes = 0;
        device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, &rows, &row_bytes, &bytes);
        D3D12_RESOURCE_DESC buffer{};
        buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; buffer.Width = bytes * (ready + 1);
        buffer.Height = 1; buffer.DepthOrArraySize = 1; buffer.MipLevels = 1; buffer.SampleDesc.Count = 1;
        buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_READBACK;
        ComPtr<ID3D12Resource> data;
        if (!checked(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                     D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&data)), "Audit readback", error)) return false;
        for (unsigned i = 0; i <= ready; ++i) {
            auto *r = i < ready ? generated[i].Get() : real.Get();
            transition(c.Get(), r, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_TEXTURE_COPY_LOCATION to{}; to.pResource = data.Get(); to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            to.PlacedFootprint = layout; to.PlacedFootprint.Offset = bytes * i;
            D3D12_TEXTURE_COPY_LOCATION from{}; from.pResource = r; from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            c->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            transition(c.Get(), r, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        }
        if (!checked(c->Close(), "Audit close", error)) return false;
        ID3D12CommandList *list = c.Get(); queue->ExecuteCommandLists(1, &list);
        if (!drain(error)) return false;
        void *mapped = nullptr;
        if (!checked(data->Map(0, nullptr, &mapped), "Audit map", error)) return false;
        const auto directory = cache.parent_path().parent_path().parent_path() / L"build/enabler-pixels";
        std::filesystem::create_directories(directory);
        for (unsigned i = 0; i <= ready; ++i) {
            const auto name = std::to_string(real_frames) + "-" + std::to_string(i) + "-" +
                              std::to_string(width) + "x" + std::to_string(height) + "-" + std::to_string(unsigned(format)) + ".raw";
            std::ofstream file(directory / name, std::ios::binary);
            for (UINT y = 0; y < rows; ++y)
                file.write(static_cast<const char *>(mapped) + bytes * i + layout.Footprint.RowPitch * y,
                           std::streamsize(row_bytes));
        }
        D3D12_RANGE untouched{}; data->Unmap(0, &untouched);
        return true;
    }
    HRESULT display_wait(std::uint64_t value, std::uint64_t frame, unsigned stage) {
        if (!value)
            return S_OK;
        auto done = display_fence->GetCompletedValue();
        if (done == UINT64_MAX)
            return DXGI_ERROR_DEVICE_REMOVED;
        if (done < value) {
            auto result = display_fence->SetEventOnCompletion(value, display_event);
            if (FAILED(result))
                return result;
            const auto started = GetTickCount64();
            bool slow = false;
            while (done < value) {
                const auto waited = WaitForSingleObject(display_event, 100);
                if (waited == WAIT_FAILED)
                    return HRESULT_FROM_WIN32(GetLastError());
                done = display_fence->GetCompletedValue();
                const auto removed = device->GetDeviceRemovedReason();
                if (FAILED(removed))
                    return removed;
                if (done == UINT64_MAX)
                    return DXGI_ERROR_DEVICE_REMOVED;
                const auto elapsed = GetTickCount64() - started;
                if (!slow && elapsed >= 3000) {
                    slow = true;
                    diagnostics::event("enabler.gpu_wait", frame, stage, double(elapsed), double(done),
                                       double(value));
                }
                if (done < value && elapsed >= 10000)
                    return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
            }
            if (slow)
                diagnostics::event("enabler.gpu_wait_recovered", frame, stage,
                                   double(GetTickCount64() - started));
        }
        return S_OK;
    }
    HRESULT display_drain(std::uint64_t frame, unsigned stage) {
        const auto value = ++display_serial;
        auto result = display_queue->Signal(display_fence.Get(), value);
        if (FAILED(result)) return result;
        return display_wait(value, frame, stage);
    }
    void wait_until(std::chrono::steady_clock::time_point deadline) {
        enabler_wait_until(timer,deadline);
    }
    void record_completion(ID3D12GraphicsCommandList *cmd) {
        cmd->EndQuery(timing_heap.Get(),D3D12_QUERY_TYPE_TIMESTAMP,current);
        cmd->ResolveQueryData(timing_heap.Get(),D3D12_QUERY_TYPE_TIMESTAMP,current,1,
                              timing_readback.Get(),current*sizeof(UINT64));
        groups[current].timed=true;
    }
    void display_loop() {
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL);
        auto next_start = std::chrono::steady_clock::now();
        for (;;) {
            unsigned index;
            {
                std::unique_lock lock(mutex);
                available.wait(lock, [&] { return quitting || !pending.empty(); });
                if (pending.empty()) return;
                index = pending.front(); pending.pop_front();
            }
            auto &group = groups[index];
            auto result = worker_result.load();
            // Only this group's production may delay presentation. Sharing
            // the producer queue let the following interpolation sit between
            // display copies, producing long gaps followed by catch-up bursts.
            if(SUCCEEDED(result))result=display_queue->Wait(fence.Get(),group.produced);
            if(SUCCEEDED(result))result=display_drain(group.frame,0);
            // Measure completed producer work, not CPU capture minus our ring
            // wait. That subtraction compressed a 27 ms source period into
            // ~14 ms of generated frames followed by a long empty interval.
            if(SUCCEEDED(result)&&group.timed){
                D3D12_RANGE range{index*sizeof(UINT64),(index+1)*sizeof(UINT64)};
                void *mapped=nullptr;result=timing_readback->Map(0,&range,&mapped);
                if(SUCCEEDED(result)){
                    UINT64 tick=0;memcpy(&tick,static_cast<const unsigned char*>(mapped)+range.Begin,sizeof(tick));
                    D3D12_RANGE untouched{};timing_readback->Unmap(0,&untouched);
                    const double gpu_ms=previous_tick&&tick>previous_tick?double(tick-previous_tick)*1000.0/double(timing_frequency):0.0;
                    group.milliseconds=cadence.update(gpu_ms,group.reset);
                    previous_tick=tick;
                    diagnostics::event("enabler.gpu_cadence",group.frame,gpu_ms,group.milliseconds,group.count+1,group.reset?1:0);
                }
            }
            else {previous_tick=0;group.milliseconds=cadence.update(0,true);}
            auto due = std::max(next_start,std::chrono::steady_clock::now());
            const auto spacing = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                std::chrono::duration<double, std::milli>(std::max(group.count ? group.milliseconds/(group.count+1) : 0.0,group.max_output_fps>0?1000.0/group.max_output_fps:0.0)));
            const bool marked = group.frame && present_markers && SUCCEEDED(result);
            if (marked) present_markers(4, group.frame);
            unsigned completed = 0;
            for (unsigned i = 0; i <= group.count && SUCCEEDED(result); ++i) {
                ComPtr<ID3D12Resource> back;
                auto &ds = display_slots[display_cursor++ % display_slots.size()];
                result = display_wait(ds.done, group.frame, 1);
                if (SUCCEEDED(result))
                    result = output->GetBuffer(output->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&back));
                if (SUCCEEDED(result)) result = ds.allocator->Reset();
                if (SUCCEEDED(result)) result = ds.commands->Reset(ds.allocator.Get(), nullptr);
                if (FAILED(result)) break;
                auto *source = i < group.count ? group.generated[i].Get() : group.real.Get();
                transition(ds.commands.Get(), source, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
                transition(ds.commands.Get(), back.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
                ds.commands->CopyResource(back.Get(), source);
                transition(ds.commands.Get(), source, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
                transition(ds.commands.Get(), back.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
                result = ds.commands->Close();
                if (FAILED(result)) break;
                ID3D12CommandList *list = ds.commands.Get(); display_queue->ExecuteCommandLists(1, &list);
                const auto copy_done = ++display_serial;
                result = display_queue->Signal(display_fence.Get(), copy_done);
                if (FAILED(result)) break;
                ds.done = copy_done;
                // DXGI Present on display_queue is GPU-ordered after ExecuteCommandLists,
                // so no synchronous per-frame CPU drain is needed before Present().
                if((group.count||group.max_output_fps>0)&&!group.interval)wait_until(due);
                const auto presented_at=std::chrono::steady_clock::now();
                diagnostics::event("enabler.display_begin", group.frame, i, group.count + 1);
                result = output->Present(group.interval, group.flags);
                diagnostics::event("enabler.display_end", group.frame, i, group.count + 1, unsigned(result));
                if (SUCCEEDED(result)) { ++completed; ++total; }
                due=presented_at+spacing;
            }
            // Wait for the last queued copy before releasing group images for reuse.
            if (SUCCEEDED(result))
                result = display_wait(display_serial, group.frame, 2);
            next_start = due;
            if (marked) present_markers(5, group.frame);
            last.store(std::max(1u, completed));
            if (FAILED(result)) {
                diagnostics::event("enabler.display_failure", group.frame, unsigned(result),
                                   unsigned(device->GetDeviceRemovedReason()), completed, group.count+1);
                worker_result.store(result);
            }
            {
                std::lock_guard lock(mutex);
                // Failure does not prove GPU retirement. Never hand these
                // images back to prepare() while their copies may still run.
                if (SUCCEEDED(result)) group.busy = false;
            }
            available.notify_all();
        }
    }
    template<class T> T api(const char *name) {
        auto value = reinterpret_cast<T>(GetProcAddress(library, name));
        if (!value) throw std::runtime_error(std::string("DLSS Enabler export missing: ") + name);
        return value;
    }
    bool drain(std::string &error) {
        if (!queue || !fence) return true;
        const auto target = ++serial;
        if (!checked(queue->Signal(fence.Get(), target), "Enabler fence signal", error)) return false;
        auto completed = fence->GetCompletedValue();
        if (completed == UINT64_MAX) { error = "Enabler device removed"; return false; }
        if (completed < target) {
            if (!checked(fence->SetEventOnCompletion(target, event), "Enabler fence event", error) ||
                WaitForSingleObject(event, 3000) != WAIT_OBJECT_0) {
                error = "Enabler GPU retirement timed out"; return false;
            }
            completed = fence->GetCompletedValue();
        }
        if (completed == UINT64_MAX || completed < target) {
            error = "Enabler GPU retirement was not confirmed"; return false;
        }
        return true;
    }
    bool images(const Packet &p, unsigned count, std::string &error) {
        if (width != p.width || height != p.height) {
            if (!drain(error)) return false;
            if (feature && !ngx_checked(release(feature), "Enabler resize release", error)) return false;
            feature = nullptr;
            reset_next = true;
        }
        auto desc = p.backbuffer->GetDesc();
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        // Only the retired producer group is touched. Keep other groups alive
        // until their display fence completes; allocate extra phases on demand.
        auto next_real = real;
        auto next_generated = generated;
        const auto ensure = [&](ComPtr<ID3D12Resource> &r) {
            if (r && r->GetDesc().Width == desc.Width && r->GetDesc().Height == desc.Height &&
                r->GetDesc().Format == desc.Format) return true;
            r.Reset();
            return checked(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r)), "Enabler output image", error);
        };
        if (!ensure(next_real)) return false;
        for (unsigned n=0;n<next_generated.size();++n) {
            if (n<count) { if (!ensure(next_generated[n])) return false; }
            else if (count == 0) next_generated[n].Reset();
        }
        real=std::move(next_real);generated=std::move(next_generated);
        width = p.width; height = p.height;
        groups[current].real = real;
        groups[current].generated = generated;
        return true;
    }
  public:
    explicit Enabler(const std::filesystem::path &root) : cache(root / L"fg/enabler-cache") {
        const auto path = root / L"fg/dlss-enabler-headless.dll";
        library = LoadLibraryExW(path.c_str(), nullptr,
                                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!library) throw std::runtime_error("DLSS Enabler headless runtime could not load");
        try {
            init = api<Init>("DLSSG_NVSDK_NGX_D3D12_Init_Ext");
            populate = api<Populate>("DLSSG_NVSDK_NGX_D3D12_PopulateParameters_Impl");
            create_feature = api<Create>("DLSSG_NVSDK_NGX_D3D12_CreateFeature");
            evaluate = api<Evaluate>("DLSSG_NVSDK_NGX_D3D12_EvaluateFeature");
            release = api<Release>("DLSSG_NVSDK_NGX_D3D12_ReleaseFeature");
            shutdown = api<Shutdown>("DLSSG_NVSDK_NGX_D3D12_Shutdown1");
        } catch (...) { FreeLibrary(library); library = nullptr; throw; }
    }
    ~Enabler() override {
        std::string error;
        if (!close(error)) {
            // A failed device must not leave a joinable std::thread or free
            // images whose retirement could not be established.
            { std::lock_guard lock(mutex); quitting = true; }
            available.notify_all();
            if (worker.joinable()) worker.join();
            device.Detach(); queue.Detach(); display_queue.Detach();
            for (auto &ds : display_slots) { ds.allocator.Detach(); ds.commands.Detach(); }
            fence.Detach(); display_fence.Detach(); carrier.Detach(); output.Detach(); real.Detach();
            timing_heap.Detach();timing_readback.Detach();ui_compositor.abandon();
            for (auto &r : generated) r.Detach();
            for (auto &g : groups) { g.real.Detach(); for (auto &r : g.generated) r.Detach(); }
            report_failure(error); return;
        }
        if (event) CloseHandle(event);
        if (display_event) CloseHandle(display_event);
        if (timer) CloseHandle(timer);
        if (library) FreeLibrary(library);
    }
    bool create(ID3D12Device *d, IDXGIFactory *f, HWND window, const DXGI_SWAP_CHAIN_DESC &desc,
                DXGI_FORMAT fmt, ComPtr<ID3D12CommandQueue> &out_queue,
                ComPtr<IDXGISwapChain4> &out, std::string &error) override {
        // The headless NGX contract describes HDR as PQ. Do not reinterpret
        // scRGB as PQ; ordinary presentation remains available on rejection.
        if (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
            error = "FSR MFG currently requires SDR or 10-bit PQ output"; return false;
        }
        device = d; format = fmt;
        std::filesystem::create_directories(cache);
        if (!ngx_checked(init(0, cache.c_str(), d, NVSDK_NGX_Version_API, nullptr), "Enabler init", error)) return false;
        initialized = true;
        if (!ngx_checked(populate(&parameters), "Enabler capabilities", error)) return false;
        unsigned maximum = 0;
        parameters.Get("DLSSG.MultiFrameCountMax", &maximum);
        diagnostics::event("enabler.capabilities", 0, maximum);
        maximum_factor = std::min(maximum, 5u) + 1;
        if (maximum < 3) { error = "DLSS Enabler does not advertise 4X support"; return false; }
        D3D12_COMMAND_QUEUE_DESC q{};
        if (!checked(d->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)), "Enabler queue", error)) return false;
        // Request HIGH priority for the display queue so paced copies aren't
        // starved by saturated 3D/NR work; fall back to NORMAL if denied.
        D3D12_COMMAND_QUEUE_DESC dq = q;
        dq.Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH;
        auto display_result = d->CreateCommandQueue(&dq, IID_PPV_ARGS(&display_queue));
        if (FAILED(display_result)) {
            dq.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
            display_result = d->CreateCommandQueue(&dq, IID_PPV_ARGS(&display_queue));
        }
        if (!checked(display_result, "Enabler display queue", error)) return false;
        diagnostics::event("enabler.display_priority", 0, dq.Priority);
        for (auto &ds : display_slots) {
            if (!checked(d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&ds.allocator)), "Enabler allocator", error) ||
                !checked(d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, ds.allocator.Get(), nullptr, IID_PPV_ARGS(&ds.commands)), "Enabler commands", error) ||
                !checked(ds.commands->Close(), "Enabler commands close", error))
                return false;
            ds.done = 0;
        }
        display_cursor = 0;
        if (!checked(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "Enabler fence", error) ||
            !checked(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&display_fence)), "Enabler display fence", error)) return false;
        D3D12_QUERY_HEAP_DESC timing_desc{};timing_desc.Type=D3D12_QUERY_HEAP_TYPE_TIMESTAMP;timing_desc.Count=unsigned(groups.size());
        D3D12_RESOURCE_DESC timing_buffer{};timing_buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
        timing_buffer.Width=groups.size()*sizeof(UINT64);timing_buffer.Height=1;timing_buffer.DepthOrArraySize=1;
        timing_buffer.MipLevels=1;timing_buffer.SampleDesc.Count=1;timing_buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        D3D12_HEAP_PROPERTIES timing_memory{};timing_memory.Type=D3D12_HEAP_TYPE_READBACK;
        if(!checked(queue->GetTimestampFrequency(&timing_frequency),"Enabler timestamp frequency",error)||!timing_frequency||
           !checked(d->CreateQueryHeap(&timing_desc,IID_PPV_ARGS(&timing_heap)),"Enabler timestamp heap",error)||
           !checked(d->CreateCommittedResource(&timing_memory,D3D12_HEAP_FLAG_NONE,&timing_buffer,
                    D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&timing_readback)),"Enabler timestamp readback",error))return false;
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        display_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        if (!event || !display_event || !timer) { error = "Enabler wait handles unavailable"; return false; }
        ComPtr<IDXGIFactory2> factory;
        if (!checked(f->QueryInterface(IID_PPV_ARGS(&factory)), "Enabler factory", error)) return false;
        DXGI_SWAP_CHAIN_DESC1 n{};
        n.Width = desc.BufferDesc.Width; n.Height = desc.BufferDesc.Height; n.Format = fmt;
        n.SampleDesc.Count = 1; n.BufferCount = 3; n.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        n.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        ComPtr<IDXGIFactory5> f5;
        BOOL tearing_flag = FALSE;
        const bool tearing_ok = SUCCEEDED(f->QueryInterface(IID_PPV_ARGS(&f5))) &&
                                SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing_flag, sizeof(tearing_flag))) &&
                                tearing_flag != FALSE;
        allow_tearing = tearing_ok;
        n.Flags = tearing_ok ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;
        ComPtr<IDXGISwapChain1> chain;
        if (!checked(factory->CreateSwapChainForHwnd(display_queue.Get(), window, &n, nullptr, nullptr, &chain), "Enabler swapchain", error) ||
            !checked(chain.As(&out), "Enabler swapchain interface", error)) return false;
        out_queue = queue;
        output = out;
        worker = std::thread([this] { display_loop(); });
        return true;
    }
    HRESULT backbuffer(IDXGISwapChain4 *chain, ComPtr<ID3D12Resource> &image) override {
        if (FAILED(worker_result.load())) return worker_result.load();
        DXGI_SWAP_CHAIN_DESC1 desc{};
        auto result = chain->GetDesc1(&desc);
        if (FAILED(result)) return result;
        if (!carrier || carrier->GetDesc().Width != desc.Width || carrier->GetDesc().Height != desc.Height) {
            D3D12_RESOURCE_DESC r{};
            r.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; r.Width = desc.Width; r.Height = desc.Height;
            r.DepthOrArraySize = 1; r.MipLevels = 1; r.SampleDesc.Count = 1; r.Format = desc.Format;
            D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            carrier.Reset();
            result = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &r,
                         D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&carrier));
            if (FAILED(result)) return result;
        }
        image = carrier;
        return S_OK;
    }
    bool prepare(ID3D12GraphicsCommandList *cmd, const Packet &p, unsigned factor, bool active, std::string &error) override {
        ready = 0;
        prepared_current = false;
        const unsigned count = std::clamp(factor, 2u, maximum_factor) - 1;
        current_frame = p.frame;
        const auto wait_started = TimingClock::now();
        const auto prior_wait = previous_queue_wait_ms;
        {
            std::unique_lock lock(mutex);
            input_throttle = active;
            if (!available.wait_for(lock, std::chrono::seconds(11), [&] {
                    return FAILED(worker_result.load()) ||
                           std::any_of(groups.begin(), groups.end(), [](const Group &g) { return !g.busy; });
                })) { error = "Enabler output queue did not retire"; return false; }
            if (!checked(worker_result.load(), "Enabler presentation worker", error)) return false;
            // Release generated textures when interpolation is disabled, OR under
            // severe VRAM pressure (>= 90% of budget) so idle higher-factor slots
            // give VRAM back. Otherwise keep warm slots allocated across dynamic
            // MFG factor changes so upshifts never stall on CreateCommittedResource.
            if (!active || gpu_telemetry::vram_pressure() >= 0.90f) {
                for(auto &g:groups)if(!g.busy)
                    for(unsigned n=active?count:0;n<g.generated.size();++n)g.generated[n].Reset();
            }
            current = 0;
            while (groups[current].busy) ++current;
            real = groups[current].real; generated = groups[current].generated;
            groups[current].timed=false;
        }
        previous_queue_wait_ms = elapsed_ms(wait_started);
        frame_ms = p.milliseconds;max_output_fps=p.max_output_fps;
        diagnostics::event("enabler.queue_wait", p.frame, previous_queue_wait_ms,
                           p.milliseconds, frame_ms, prior_wait);
        auto image_packet = p;
        image_packet.width = unsigned(p.backbuffer->GetDesc().Width);
        image_packet.height = p.backbuffer->GetDesc().Height;
        if (!images(image_packet, active ? count : 0, error)) return false;
        groups[current].reset=p.reset||reset_next;
        parameters.Set("DLSSG.BackbufferWidth", p.width);
        parameters.Set("DLSSG.BackbufferHeight", p.height);
        parameters.Set("Width", p.width); parameters.Set("Height", p.height);
        parameters.Set("DLSSG.CmdQueue", static_cast<void *>(queue.Get()));
        const bool owned_ui=active&&p.ui_coverage&&!p.hud_interpolation;
        if(ui_mode_known&&previous_ui_mode!=owned_ui)reset_next=true;
        previous_ui_mode=owned_ui;ui_mode_known=true;
        groups[current].reset=p.reset||reset_next;
        if(owned_ui&&!ui_compositor.initialize(device.Get(),error))return false;
        auto *source=owned_ui?p.hudless:p.backbuffer;
        const auto source_state=owned_ui?D3D12_RESOURCE_STATE_COMMON:D3D12_RESOURCE_STATE_PRESENT;
        transition(cmd, source, source_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        transition(cmd, real.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        cmd->CopyResource(real.Get(), source);
        transition(cmd, source, D3D12_RESOURCE_STATE_COPY_SOURCE, source_state);
        transition(cmd, real.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (!active) {
            transition(cmd, real.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
            groups[current].reset=true;record_completion(cmd);
            prepared_current = true;
            reset_next = true; return true;
        }
        if (!feature) {
            if (!ngx_checked(create_feature(cmd, NVSDK_NGX_Feature_FrameGeneration, &parameters, &feature), "Enabler feature", error)) {
                if (owned_ui && p.backbuffer) {
                    // Restore full HUD/backbuffer image into real so fallback
                    // presentation never flashes a HUDless frame.
                    transition(cmd, real.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
                    transition(cmd, p.backbuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
                    cmd->CopyResource(real.Get(), p.backbuffer);
                    transition(cmd, p.backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
                    transition(cmd, real.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
                } else {
                    transition(cmd, real.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
                }
                return false;
            }
        }
        transition(cmd, p.depth, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        transition(cmd, p.motion, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        transition(cmd, p.hudless, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        parameters.Set("DLSSG.Backbuffer", static_cast<void *>(real.Get()));
        parameters.Set("DLSSG.Depth", static_cast<void *>(p.depth));
        parameters.Set("DLSSG.MVecs", static_cast<void *>(p.motion));
        parameters.Set("DLSSG.HUDLess", p.hud_interpolation ? nullptr : static_cast<void *>(p.hudless));
        const bool is_hdr_format = format == DXGI_FORMAT_R10G10B10A2_UNORM || format == DXGI_FORMAT_R16G16B16A16_FLOAT;
        parameters.Set("DLSSG.ColorBuffersHDR", (p.hdr || is_hdr_format) ? 1u : 0u);
        parameters.Set("DLSSG.DepthInverted", p.camera.inverted ? 1u : 0u);
        const bool camera_valid = camera_history.prepare(p.camera.view, p.camera.projection, p.reset || reset_next,
                                                         p.camera.inverted, p.camera.near_plane,
                                                         p.camera.far_plane, p.camera.infinite);
        if (!camera_valid)
            reset_next = true;
        const auto &cam = camera_history.normalized;
        parameters.Set("DLSSG.CameraNear", p.camera.near_plane);
        parameters.Set("DLSSG.CameraFar", cam.valid ? cam.camera_far
                                                    : (p.camera.infinite ? (p.camera.near_plane + 100000.0f)
                                                                         : std::max(p.camera.far_plane, p.camera.near_plane + 1.0f)));
        parameters.Set("DLSSG.CameraFOV", p.camera.fov);
        parameters.Set("DLSSG.CameraAspectRatio", p.camera.aspect);
        parameters.Set("DLSSG.CameraViewToClip", cam.valid ? static_cast<void *>(const_cast<DirectX::XMFLOAT4X4 *>(&cam.projection))
                                                           : static_cast<void *>(const_cast<float *>(p.camera.projection.data())));
        if (cam.valid) {
            parameters.Set("DLSSG.CameraPosX", cam.pos[0]);
            parameters.Set("DLSSG.CameraPosY", cam.pos[1]);
            parameters.Set("DLSSG.CameraPosZ", cam.pos[2]);
            parameters.Set("DLSSG.CameraUpX", cam.up[0]);
            parameters.Set("DLSSG.CameraUpY", cam.up[1]);
            parameters.Set("DLSSG.CameraUpZ", cam.up[2]);
            parameters.Set("DLSSG.CameraRightX", cam.right[0]);
            parameters.Set("DLSSG.CameraRightY", cam.right[1]);
            parameters.Set("DLSSG.CameraRightZ", cam.right[2]);
            parameters.Set("DLSSG.CameraFwdX", cam.fwd[0]);
            parameters.Set("DLSSG.CameraFwdY", cam.fwd[1]);
            parameters.Set("DLSSG.CameraFwdZ", cam.fwd[2]);
        } else {
            using namespace DirectX;
            XMFLOAT4X4 inv{};
            XMStoreFloat4x4(&inv, XMMatrixInverse(nullptr, XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4 *>(p.camera.view.data()))));
            const float fwd_sign = p.camera.projection[11] < 0.0f ? -1.0f : 1.0f;
            parameters.Set("DLSSG.CameraPosX", inv._41);
            parameters.Set("DLSSG.CameraPosY", inv._42);
            parameters.Set("DLSSG.CameraPosZ", inv._43);
            parameters.Set("DLSSG.CameraUpX", inv._21);
            parameters.Set("DLSSG.CameraUpY", inv._22);
            parameters.Set("DLSSG.CameraUpZ", inv._23);
            parameters.Set("DLSSG.CameraRightX", inv._11);
            parameters.Set("DLSSG.CameraRightY", inv._12);
            parameters.Set("DLSSG.CameraRightZ", inv._13);
            parameters.Set("DLSSG.CameraFwdX", inv._31 * fwd_sign);
            parameters.Set("DLSSG.CameraFwdY", inv._32 * fwd_sign);
            parameters.Set("DLSSG.CameraFwdZ", inv._33 * fwd_sign);
        }
        parameters.Set("DLSSG.ClipToPrevClip", static_cast<void *>(&camera_history.clip_to_previous));
        parameters.Set("DLSSG.MvecScaleX", 1.f); parameters.Set("DLSSG.MvecScaleY", 1.f);
        parameters.Set("DLSSG.MvecDilated", 0u); parameters.Set("DLSSG.MvecJittered", 0u);
        parameters.Set("DLSSG.JitterOffsetX", p.jitter_x); parameters.Set("DLSSG.JitterOffsetY", p.jitter_y);
        parameters.Set("DLSSG.Reset", (p.reset || reset_next) ? 1u : 0u);
        parameters.Set("DLSSG.EnableInterp", 1u);
        // The headless API otherwise resets/closes the supplied list itself.
        // This list is already recording and is submitted by our transport.
        parameters.Set("DLSSG.IsRecording", 1u);
        parameters.Set("DLSSG.FrameIndex", static_cast<unsigned>(real_frames++));
        parameters.Set("DLSSG.MultiFrameCount", count);
        parameters.Set("DLSSG.NumFramesToGenerate", count);
        parameters.Set("DLSSG.BackbufferSubrectBaseX", 0u); parameters.Set("DLSSG.BackbufferSubrectBaseY", 0u);
        parameters.Set("DLSSG.BackbufferSubrectWidth", p.width); parameters.Set("DLSSG.BackbufferSubrectHeight", p.height);
        parameters.Set("DLSSG.HUDLessSubrectBaseX", 0u); parameters.Set("DLSSG.HUDLessSubrectBaseY", 0u);
        parameters.Set("DLSSG.HUDLessSubrectWidth", p.width); parameters.Set("DLSSG.HUDLessSubrectHeight", p.height);
        parameters.Set("DLSSG.DepthSubrectBaseX", 0u); parameters.Set("DLSSG.DepthSubrectBaseY", 0u);
        parameters.Set("DLSSG.DepthSubrectWidth", p.render_width); parameters.Set("DLSSG.DepthSubrectHeight", p.render_height);
        parameters.Set("DLSSG.MVecsSubrectBaseX", 0u); parameters.Set("DLSSG.MVecsSubrectBaseY", 0u);
        parameters.Set("DLSSG.MVecsSubrectWidth", p.render_width); parameters.Set("DLSSG.MVecsSubrectHeight", p.render_height);
        bool success = true;
        const bool hoist_ui = owned_ui && count > 0;
        if (hoist_ui) {
            D3D12_RESOURCE_BARRIER ui_begin[2]{};
            ui_begin[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            ui_begin[0].Transition = {p.backbuffer, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                      D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
            ui_begin[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            ui_begin[1].Transition = {p.ui_coverage, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                      D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
            cmd->ResourceBarrier(2, ui_begin);
        }
        for (unsigned i = 0; i < count && success; ++i) {
            transition(cmd, generated[i].Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            parameters.Set("DLSSG.MultiFrameIndex", i + 1);
            parameters.Set("DLSSG.OutputInterpolated", static_cast<void *>(generated[i].Get()));
            const auto evaluation_started = TimingClock::now();
            const auto result = evaluate(cmd, feature, &parameters, nullptr);
            diagnostics::event("enabler.evaluate", p.frame, i + 1, count, unsigned(result), elapsed_ms(evaluation_started));
            success = ngx_checked(result, "Enabler interpolation", error);
            if(success&&owned_ui){
                transition(cmd,p.hudless,D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                ui_compositor.dispatch(device.Get(),cmd,current,i,p.backbuffer,p.hudless,p.ui_coverage,generated[i].Get());
                transition(cmd,p.hudless,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_COPY_DEST);
            }
            transition(cmd, generated[i].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
        }
        if(owned_ui){
            if (hoist_ui)
                transition(cmd,p.ui_coverage,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_COMMON);
            D3D12_RESOURCE_BARRIER copy_begin[2]{};
            copy_begin[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            copy_begin[0].Transition = {real.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST};
            copy_begin[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            copy_begin[1].Transition = {p.backbuffer, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                        hoist_ui ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_PRESENT,
                                        D3D12_RESOURCE_STATE_COPY_SOURCE};
            cmd->ResourceBarrier(2, copy_begin);
            cmd->CopyResource(real.Get(),p.backbuffer);
            D3D12_RESOURCE_BARRIER copy_end[2]{};
            copy_end[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            copy_end[0].Transition = {p.backbuffer, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                      D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT};
            copy_end[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            copy_end[1].Transition = {real.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                      D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON};
            cmd->ResourceBarrier(2, copy_end);
        }else transition(cmd, real.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
        transition(cmd, p.depth, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        transition(cmd, p.motion, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        transition(cmd, p.hudless, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        if (!success) { reset_next = true; return false; }
        ready = (p.reset || reset_next) ? 0u : count;
        record_completion(cmd);
        if(camera_valid)camera_history.commit();
        reset_next = false;
        prepared_current = true;
        return true;
    }
    bool enforces_output_cap() const override { return true; }
    HRESULT present(IDXGISwapChain4 *chain, unsigned interval, unsigned flags) override {
        if (flags & DXGI_PRESENT_TEST) return chain->Present(interval, flags);
        if (FAILED(worker_result.load())) return worker_result.load();
        std::string error;
        if (!audit(error)) { report_failure(error); return E_FAIL; }
        bool was_prepared = prepared_current;
        prepared_current = false;
        unsigned safe_flags = flags & ~DXGI_PRESENT_ALLOW_TEARING;
        if (!interval && allow_tearing) {
            BOOL fullscreen = TRUE;
            if (SUCCEEDED(chain->GetFullscreenState(&fullscreen, nullptr)) && !fullscreen)
                safe_flags |= DXGI_PRESENT_ALLOW_TEARING;
        }
        bool use_fallback = false;
        {
            std::lock_guard lock(mutex);
            auto &group = groups[current];
            use_fallback = !was_prepared || !group.real || group.busy;
            if (!use_fallback) {
                group.produced=++serial;
                const auto produced_result=queue->Signal(fence.Get(),group.produced);
                if(FAILED(produced_result))return produced_result;
                group.count = ready; group.interval = interval; group.flags = safe_flags;
                group.frame = current_frame;
                group.milliseconds = frame_ms;group.max_output_fps=max_output_fps;
                group.busy = true;
                pending.push_back(current);
            }
        }
        if (use_fallback) {
            // Drain display_loop() without holding mutex so it cannot race on
            // display_cursor, display_slots, display_serial, display_event, or chain.
            std::string drain_err;
            if (!drain_output(3000, drain_err)) {
                report_failure(drain_err);
                return E_FAIL;
            }
            if (carrier) {
                const auto prod = ++serial;
                if (FAILED(queue->Signal(fence.Get(), prod)) ||
                    FAILED(display_queue->Wait(fence.Get(), prod)))
                    return E_FAIL;
                ComPtr<ID3D12Resource> back;
                if (SUCCEEDED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&back)))) {
                    auto &ds = display_slots[display_cursor++ % display_slots.size()];
                    if (SUCCEEDED(display_wait(ds.done, current_frame, 0)) &&
                        SUCCEEDED(ds.allocator->Reset()) &&
                        SUCCEEDED(ds.commands->Reset(ds.allocator.Get(), nullptr))) {
                        transition(ds.commands.Get(), carrier.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
                        transition(ds.commands.Get(), back.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
                        ds.commands->CopyResource(back.Get(), carrier.Get());
                        transition(ds.commands.Get(), back.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
                        transition(ds.commands.Get(), carrier.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
                        if (SUCCEEDED(ds.commands->Close())) {
                            ID3D12CommandList *list = ds.commands.Get();
                            display_queue->ExecuteCommandLists(1, &list);
                            ds.done = ++display_serial;
                            if (FAILED(display_queue->Signal(display_fence.Get(), ds.done)) ||
                                FAILED(queue->Wait(display_fence.Get(), ds.done)))
                                return E_FAIL;
                            const HRESULT hr = chain->Present(interval, safe_flags);
                            if (SUCCEEDED(hr)) { ++total; last.store(1); }
                            return hr;
                        }
                    }
                }
            }
            const HRESULT hr = chain->Present(interval, safe_flags);
            if (SUCCEEDED(hr)) { ++total; last.store(1); }
            return hr;
        }
        ready = 0;
        available.notify_all();
        return S_OK;
    }
    bool drain_output(unsigned timeout, std::string &error) override {
        std::unique_lock lock(mutex);
        if (!available.wait_for(lock, std::chrono::milliseconds(timeout), [&] {
                return FAILED(worker_result.load()) ||
                       std::none_of(groups.begin(), groups.end(), [](const Group &g) { return g.busy; });
            })) { error = "Enabler presentation worker retirement timed out"; return false; }
        if (FAILED(worker_result.load())) { error = "Enabler presentation worker failed"; return false; }
        return true;
    }
    void release_output() override {
        {
            std::lock_guard lock(mutex); quitting = true;
        }
        available.notify_all();
        if (worker.joinable()) worker.join();
        output.Reset();
    }
    bool resize(unsigned, unsigned, std::string &error) override {
        if (!drain_output(3000, error) || !drain(error)) return false;
        for (auto &g : groups) { g.real.Reset(); for (auto &r : g.generated) r.Reset(); }
        real.Reset(); for (auto &r : generated) r.Reset(); carrier.Reset();
        return true;
    }
    bool after_present(ID3D12CommandQueue *, std::string &error) override {
        if (FAILED(worker_result.load())) { error = "Enabler asynchronous Present failed"; return false; }
        // IsRecording places all interpolation commands on the caller's
        // producer list. Its consumer fence protects input reuse, while each
        // output group has its own produced fence. Do not CPU-drain that GPU
        // work here; resize/shutdown and bounded ring reuse still retire it.
        return true;
    }
    void marker(unsigned, std::uint64_t) override {}
    bool asynchronous_presentation() const override { return true; }
    void set_present_markers(std::function<void(unsigned, std::uint64_t)> callback) override {
        present_markers = std::move(callback);
    }
    void sleep(std::uint64_t) override {}
    void wait_for_input_slot() override {
        std::unique_lock lock(mutex);
        const auto begin = TimingClock::now();
        const bool retired = available.wait_for(lock, std::chrono::seconds(1), [&] {
            return !input_throttle || quitting || FAILED(worker_result.load()) ||
                   std::any_of(groups.begin(), groups.end(), [](const Group &g) { return !g.busy; });
        });
        diagnostics::event("enabler.input_wait", 0, elapsed_ms(begin), retired ? 1 : 0);
        // A timeout does not release any images or bypass the protected
        // producer slot. prepare() still enforces the retirement fence.
    }
    void stop() override {
        { std::lock_guard lock(mutex); input_throttle = false; }
        available.notify_all();
        ready = 0; reset_next = true; camera_history.clear();
    }
    bool close(std::string &error) override {
        stop();
        if (!drain_output(3000, error)) return false;
        release_output();
        if (!drain(error)) return false;
        if (feature && !ngx_checked(release(feature), "Enabler release", error)) return false;
        feature = nullptr;
        if (initialized && !ngx_checked(shutdown(device.Get()), "Enabler shutdown", error)) return false;
        initialized = false;
        for (auto &r : generated) r.Reset();
        for (auto &g : groups) { g.real.Reset(); for (auto &r : g.generated) r.Reset(); }
        for (auto &ds : display_slots) { ds.commands.Reset(); ds.allocator.Reset(); ds.done = 0; }
        carrier.Reset(); real.Reset(); fence.Reset(); display_fence.Reset(); display_queue.Reset(); queue.Reset(); device.Reset();
        timing_readback.Reset();timing_heap.Reset();previous_tick=0;ui_compositor.reset();
        return true;
    }
    bool latency_available() const override { return false; }
    unsigned maximum() const override { return maximum_factor; }
    unsigned last_presented() const override { return last; }
    std::uint64_t displayed() const override { return total; }
    std::string latency_name() const override { return "Disabled"; }
};
}
std::shared_ptr<Backend> make_enabler_backend(const std::filesystem::path &root, std::string &error) {
    try { return std::make_shared<Enabler>(root); }
    catch (const std::exception &e) { error = e.what(); return {}; }
}
}
