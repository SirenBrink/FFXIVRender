// Isolated Engine GPU test. No game, Streamline, registry or driver patches.
#include "xivrender/nr_engine.hpp"
#include "xivrender/utf8_path.hpp"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <filesystem>
#include <DirectXPackedVector.h>
#include <algorithm>
#include <numeric>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <vector>
#include <cstring>
#include <cmath>
#include <stdexcept>
using Microsoft::WRL::ComPtr;

namespace {
[[noreturn]] void retain_and_exit(const char *reason) {
    std::cerr << reason << "; terminating isolated probe with owners retained\n" << std::flush;
    ExitProcess(20);
}
void check(HRESULT result) {
    if (FAILED(result))
        throw std::runtime_error("D3D12 operation failed: " + std::to_string(result));
}
struct Work {
    ID3D12Device *device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    ComPtr<ID3D12Fence> fence;
    std::vector<ComPtr<ID3D12Resource>> uploads;
    unsigned long long submitted = 0;
    unsigned height;
    explicit Work(ID3D12Device *d, unsigned h=512) : device(d), height(h) {
        D3D12_COMMAND_QUEUE_DESC q{};
        check(d->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
        check(d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
        check(d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                   IID_PPV_ARGS(&commands)));
        check(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    }
    void submit() {
        check(commands->Close());
        ID3D12CommandList *lists[]{commands.Get()};
        queue->ExecuteCommandLists(1, lists);
        if (FAILED(queue->Signal(fence.Get(), ++submitted)))
            retain_and_exit("Queue signal failed after submission");
        const auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event)
            retain_and_exit("Fence event creation failed after submission");
        if (FAILED(fence->SetEventOnCompletion(submitted, event)))
            retain_and_exit("Fence completion setup failed after submission");
        const auto result = WaitForSingleObject(event, 10000);
        CloseHandle(event);
        if (result != WAIT_OBJECT_0) {
            std::cerr << "GPU timeout; terminating isolated probe without freeing in-flight owners\n"
                      << std::flush;
            ExitProcess(20);
        }
    }
    void next() {
        check(allocator->Reset());
        check(commands->Reset(allocator.Get(), nullptr));
    }
    void transition(ID3D12Resource *resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
        commands->ResourceBarrier(1, &barrier);
    }
    ComPtr<ID3D12Resource> buffer(UINT64 bytes, D3D12_HEAP_TYPE type) {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = type;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = bytes;
        desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> result;
        check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                              type == D3D12_HEAP_TYPE_UPLOAD
                                                  ? D3D12_RESOURCE_STATE_GENERIC_READ
                                                  : D3D12_RESOURCE_STATE_COPY_DEST,
                                              nullptr, IID_PPV_ARGS(&result)));
        return result;
    }
    ComPtr<ID3D12Resource> image(DXGI_FORMAT format, bool output, bool alternate = false, unsigned phase = 0,
                                 const std::filesystem::path &capture = {}) {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = 512;
        desc.Height = height;
        desc.DepthOrArraySize = desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Format = format;
        if (output)
            desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        ComPtr<ID3D12Resource> result;
        check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                              D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                              IID_PPV_ARGS(&result)));
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
        UINT64 bytes = 0;
        device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
        auto upload = buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
        void *mapping = nullptr;
        const D3D12_RANGE empty{};
        check(upload->Map(0, &empty, &mapping));
        std::memset(mapping, 0, static_cast<size_t>(bytes));
        std::ifstream captured;
        if (!capture.empty()) {
            const unsigned pitch = format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 4096u : 2048u;
            if (std::filesystem::file_size(capture) != uint64_t(pitch) * height)
                throw std::runtime_error("Unexpected capture dimensions");
            captured.open(capture, std::ios::binary);
        }
        for (unsigned y = 0; y < height; ++y) {
            auto *row = static_cast<unsigned char *>(mapping) + layout.Offset + y * layout.Footprint.RowPitch;
            if (!capture.empty()) {
                if (!captured.read(reinterpret_cast<char *>(row),
                                   format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 4096 : 2048))
                    throw std::runtime_error("Incomplete capture");
                continue;
            }
            for (unsigned x = 0; x < 512; ++x) {
                if (format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                    // A successful no-op/partial write cannot pass the output check.
                    const std::uint16_t pixel[]{
                        output ? std::uint16_t(0x7e00) : std::uint16_t(0x3000 + ((x + phase) % 32) * 16),
                        output ? std::uint16_t(0x7e00) : std::uint16_t(alternate ? 0x3a00 : 0x3400),
                        output ? std::uint16_t(0x7e00) : std::uint16_t(0x3800), 0x3c00};
                    std::memcpy(row + x * 8, pixel, sizeof(pixel));
                } else if (format == DXGI_FORMAT_R32_FLOAT) {
                    const float depth = .5f;
                    std::memcpy(row + x * 4, &depth, sizeof(depth));
                }
            }
        }
        upload->Unmap(0, nullptr);
        D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
        src.pResource = upload.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint = layout;
        dst.pResource = result.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        commands->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        transition(result.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                   output ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS
                          : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        uploads.push_back(upload);
        return result;
    }
};
// Compare identical input histories through fresh native features. Timestamp
// only model work, excluding readback, CPU sampling and command submission.
struct Sample {
    std::vector<float> rgb;
    double ms;
    bool reused;
};
std::vector<Sample> reuse_sequence(ID3D12Device *device, const xivrender::nr::EngineConfig &config,
                                   unsigned interval,
                                   const std::vector<std::filesystem::path> &captures = {}) {
    Work w(device, config.height);
    auto color = w.image(DXGI_FORMAT_R16G16B16A16_FLOAT, false);
    auto cut = w.image(DXGI_FORMAT_R16G16B16A16_FLOAT, false, true);
    // Scrolling texture on stationary geometry: the guides correctly report zero geometry motion.
    std::array<ComPtr<ID3D12Resource>, 8> moving;
    for (unsigned j = 0; j < moving.size(); ++j)
        moving[j] = w.image(DXGI_FORMAT_R16G16B16A16_FLOAT, false, false, 4 * j);
    auto depth = w.image(DXGI_FORMAT_R32_FLOAT, false);
    auto motion = w.image(DXGI_FORMAT_R16G16_FLOAT, false);
    auto output = w.image(DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    struct Inputs {
        ComPtr<ID3D12Resource> color, depth, motion;
    };
    std::vector<Inputs> inputs;
    for (const auto &dir : captures) {
        inputs.push_back({w.image(DXGI_FORMAT_R16G16B16A16_FLOAT, false, false, 0, dir / "sdr.bin"),
                          w.image(DXGI_FORMAT_R32_FLOAT, false, false, 0, dir / "depth.bin"),
                          w.image(DXGI_FORMAT_R16G16_FLOAT, false, false, 0, dir / "motion.bin")});
    }
    auto desc = output->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64 bytes = 0, frequency = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
    auto readback = w.buffer(bytes, D3D12_HEAP_TYPE_READBACK);
    auto clock = w.buffer(16, D3D12_HEAP_TYPE_READBACK);
    D3D12_QUERY_HEAP_DESC query{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
    ComPtr<ID3D12QueryHeap> timestamps;
    check(device->CreateQueryHeap(&query, IID_PPV_ARGS(&timestamps)));
    check(w.queue->GetTimestampFrequency(&frequency));
    xivrender::nr::Engine engine;
    std::string error;
    if (!engine.Open(device, config, error))
        throw std::runtime_error(error);
    const bool created = engine.RecordCreate(w.commands.Get(), error);
    w.submit();
    if (!engine.MarkSubmitted(w.fence.Get(), w.submitted, error) || !created || !engine.Ready())
        retain_and_exit(error.c_str());
    std::vector<Sample> samples;
    for (unsigned i = 0; i < (captures.empty() ? 144 : captures.size()); ++i) {
        w.next();
        xivrender::nr::Evaluation frame;
        frame.color = i < 48 ? color.Get() : i < 96 ? moving[(i - 48) % moving.size()].Get() : cut.Get();
        frame.reset = i == 0 || i == 96;
        frame.motion = motion.Get();
        frame.depth = depth.Get();
        frame.output = output.Get();
        frame.motion_scale_x = frame.motion_scale_y = 512;
        if (!inputs.empty()) {
            frame.color = inputs[i].color.Get();
            frame.depth = inputs[i].depth.Get();
            frame.motion = inputs[i].motion.Get();
            frame.motion_scale_x = 3840;
            frame.motion_scale_y = 2160;
            frame.reset = i == 0 || std::stoi(xivrender::utf8_path(captures[i].filename())) !=
                                        std::stoi(xivrender::utf8_path(captures[i - 1].filename())) + 1;
        }
        frame.bottleneck_interval = interval;
        frame.first_pass_reuse_only = false;
        const auto before = engine.Status().bottleneck_reused;
        w.commands->EndQuery(timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        bool ok = engine.RecordEvaluate(w.commands.Get(), frame, error);
        w.commands->EndQuery(timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
        w.commands->ResolveQueryData(timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, clock.Get(), 0);
        w.transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
        src.pResource = output.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.pResource = readback.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = layout;
        w.commands->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        w.transition(output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        w.submit();
        if (!engine.MarkSubmitted(w.fence.Get(), w.submitted, error) || !ok)
            retain_and_exit(error.c_str());
        Sample sample{};
        sample.reused = engine.Status().bottleneck_reused != before;
        if (sample.reused && (frame.reset || interval == 1))
            throw std::runtime_error("Wrong reuse cadence or reset");
        void *mapped = nullptr;
        check(clock->Map(0, nullptr, &mapped));
        const auto ticks = static_cast<const UINT64 *>(mapped);
        sample.ms = 1000. * double(ticks[1] - ticks[0]) / frequency;
        clock->Unmap(0, nullptr);
        check(readback->Map(0, nullptr, &mapped));
        for (unsigned y = 0; y < config.height; y += 4) {
            const auto row = reinterpret_cast<const uint16_t *>(
                static_cast<const char *>(mapped) + layout.Offset + y * layout.Footprint.RowPitch);
            for (unsigned x = 0; x < 512; x += 4)
                for (unsigned ch = 0; ch < 3; ++ch) {
                    const float v = DirectX::PackedVector::XMConvertHalfToFloat(row[x * 4 + ch]);
                    if (!std::isfinite(v))
                        throw std::runtime_error("Invalid NR output");
                    sample.rgb.push_back(v);
                }
        }
        readback->Unmap(0, nullptr);
        samples.push_back(std::move(sample));
    }
    if (!engine.TryClose(error))
        retain_and_exit(error.c_str());
    return samples;
}
bool compare_reuse(ID3D12Device *device, const xivrender::nr::EngineConfig &config) {
    const auto full = reuse_sequence(device, config, 1);
    bool passed = true;
    for (unsigned interval : {1u, 2u, 3u, 4u}) {
        const auto samples = reuse_sequence(device, config, interval);
        std::cout << "reused frames=" << std::count_if(samples.begin(), samples.end(), [](const Sample &s) {
            return s.reused;
        }) << std::endl;
        double sum = 0, max_temporal = 0, worst_frame = 0, gpu = 0, base = 0, moving_error = 0,
               moving_temporal = 0;
        size_t count = 0;
        double steady_gpu = 0, steady_base = 0;
        for (size_t i = 0; i < samples.size(); ++i) {
            double frame_error = 0, temporal = 0;
            for (size_t j = 0; j < samples[i].rgb.size(); ++j) {
                const double delta = samples[i].rgb[j] - full[i].rgb[j];
                frame_error += std::abs(delta);
                if (i && i != 96)
                    temporal += std::abs(delta - (samples[i - 1].rgb[j] - full[i - 1].rgb[j]));
            }
            frame_error /= samples[i].rgb.size();
            temporal /= samples[i].rgb.size();
            if (i >= 16 && i < 48) {
                steady_gpu += samples[i].ms;
                steady_base += full[i].ms;
            }
            sum += frame_error;
            if (i >= 48 && i < 96) {
                moving_error = std::max(moving_error, frame_error);
                moving_temporal = std::max(moving_temporal, temporal);
            } else {
                worst_frame = std::max(worst_frame, frame_error);
                max_temporal = std::max(max_temporal, temporal);
            }
            if (i % 48 >= 16) {
                gpu += samples[i].ms;
                base += full[i].ms;
                ++count;
            }
        }
        std::cout << "passes=" << config.passes << " interval=" << interval
                  << " steady_full_ms=" << steady_base / 32 << " steady_ms=" << steady_gpu / 32
                  << " full_ms=" << base / count << " test_ms=" << gpu / count
                  << " mean_abs=" << sum / samples.size() << " worst_frame_mean=" << worst_frame
                  << " worst_temporal_mean=" << max_temporal << " moving_error=" << moving_error
                  << " moving_temporal=" << moving_temporal << std::endl;
        passed &= worst_frame < .002 && max_temporal < .001 && moving_error < 1. / 255 &&
                  moving_temporal < 1. / 255;
        if (interval > 1)
            passed &= std::any_of(samples.begin(), samples.end(),
                                  [](const Sample &sample) { return sample.reused; });
    }
    return passed;
}
bool run_generation(xivrender::nr::Engine &engine, const xivrender::nr::EngineConfig &config,
                    ID3D12Device *device) {
    Work work(device);
    auto color = work.image(DXGI_FORMAT_R16G16B16A16_FLOAT, false);
    auto depth = work.image(DXGI_FORMAT_R32_FLOAT, false);
    auto motion = work.image(DXGI_FORMAT_R16G16_FLOAT, false);
    auto output = work.image(DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    std::string error;
    if (!engine.Open(device, config, error))
        throw std::runtime_error(error);
    const bool created = engine.RecordCreate(work.commands.Get(), error);
    work.submit();
    if (!engine.MarkSubmitted(work.fence.Get(), work.submitted, error))
        retain_and_exit(error.c_str());
    if (!created || !engine.Ready())
        throw std::runtime_error("Engine create did not become ready: " + error);
    work.next();
    xivrender::nr::Evaluation frame;
    frame.color = color.Get(); frame.depth = depth.Get();
    frame.motion = motion.Get(); frame.output = output.Get();
    frame.motion_scale_x = frame.motion_scale_y = 512.0f;
    const bool evaluated = engine.RecordEvaluate(work.commands.Get(), frame, error);
    D3D12_RESOURCE_BARRIER uav{};
    uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    uav.UAV.pResource = output.Get();
    work.commands->ResourceBarrier(1, &uav);
    work.transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    auto desc = output->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64 bytes = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
    auto readback = work.buffer(bytes, D3D12_HEAP_TYPE_READBACK);
    D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
    src.pResource = output.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.pResource = readback.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = layout;
    work.commands->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    work.submit();
    if (!engine.MarkSubmitted(work.fence.Get(), work.submitted, error))
        retain_and_exit(error.c_str());
    void *mapping = nullptr;
    D3D12_RANGE range{0, static_cast<SIZE_T>(bytes)};
    check(readback->Map(0, &range, &mapping));
    unsigned invalid = 0, nonzero = 0;
    for (unsigned y = 0; y < 512; ++y) {
        const auto *row = static_cast<unsigned char *>(mapping) + layout.Offset + y * layout.Footprint.RowPitch;
        for (unsigned x = 0; x < 512; ++x)
            for (unsigned c = 0; c < 3; ++c) {
                std::uint16_t half = 0;
                std::memcpy(&half, row + x * 8 + c * 2, 2);
                invalid += (half & 0x7c00) == 0x7c00;
                nonzero += (half & 0x7fff) != 0;
            }
    }
    const D3D12_RANGE none{};
    readback->Unmap(0, &none);
    if (!engine.TryClose(error))
        retain_and_exit(error.c_str());
    std::wcout << L"Model: " << config.model.wstring() << L'\n';
    std::cout << "GPU submissions: " << work.submitted << ", nonzero RGB samples: " << nonzero
              << ", NaN/Inf: " << invalid << ", Engine eval returned success: " << evaluated
              << "\nSynthetic output check only; game guides, appearance and performance untested\n" << std::flush;
    return evaluated && !invalid && nonzero == 512u * 512u * 3u;
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    if (argc < 3 || argc > 5)
        return 2;
    ComPtr<IDXGIFactory6> factory;
    ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return 3;
    for (unsigned i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> candidate;
        if (factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                IID_PPV_ARGS(&candidate)) == DXGI_ERROR_NOT_FOUND)
            break;
        DXGI_ADAPTER_DESC1 desc{};
        if (candidate && SUCCEEDED(candidate->GetDesc1(&desc)) && desc.VendorId == 0x10de &&
            !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            adapter = candidate;
            std::wcout << L"Adapter: " << desc.Description << L'\n';
            break;
        }
    }
    if (!adapter)
        return 4;
    ComPtr<ID3D12Device> device;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))))
        return 5;
    try {
        xivrender::nr::Engine engine;
        const auto data = std::filesystem::absolute(argv[0]).parent_path() / L"nr-engine-data";
        std::vector<std::filesystem::path> models{argv[2]};
        if (argc == 5) {
            if (std::wstring_view(argv[3]) != L"--reuse-capture")
                return 2;
            std::vector<std::filesystem::path> dirs;
            const auto root = std::filesystem::path(argv[4]);
            std::ifstream list(root / L"frames.txt");
            for (std::string line; std::getline(list, line);) {
                const auto name = xivrender::utf8_path(std::filesystem::path(line.substr(0, line.find('\t'))).filename());
                if (name.empty() || name.find_first_not_of("0123456789") != std::string::npos ||
                    dirs.size() == 256)
                    throw std::runtime_error("Invalid capture manifest");
                dirs.push_back(root / name);
            }
            if (dirs.size() < 5)
                throw std::runtime_error("Capture needs at least five frames");
            const xivrender::nr::EngineConfig config{std::filesystem::path(argv[1]), models[0], data, 512,
                                                     288};
            const auto ref = reuse_sequence(device.Get(), config, 1, dirs);
            for (unsigned interval : {2u, 3u, 4u}) {
                const auto test = reuse_sequence(device.Get(), config, interval, dirs);
                double full_ms = 0, test_ms = 0, worst_delta = 0, worst_temporal = 0, worst_outliers = 0;
                unsigned reused = 0;
                for (size_t i = 0; i < test.size(); ++i) {
                    reused += test[i].reused;
                    if (i >= 4) {
                        full_ms += ref[i].ms;
                        test_ms += test[i].ms;
                    }
                    double delta = 0, temporal = 0;
                    size_t outliers = 0;
                    for (size_t j = 0; j < ref[i].rgb.size(); ++j) {
                        const double d = test[i].rgb[j] - ref[i].rgb[j];
                        delta += std::abs(d);
                        if (i) {
                            const double t = std::abs(d - (test[i - 1].rgb[j] - ref[i - 1].rgb[j]));
                            temporal += t;
                            outliers += (t > .02);
                        }
                    }
                    worst_outliers = std::max(worst_outliers, double(outliers) / ref[i].rgb.size());
                    worst_delta = std::max(worst_delta, delta / ref[i].rgb.size());
                    worst_temporal = std::max(worst_temporal, temporal / ref[i].rgb.size());
                }
                std::cout << "capture frames=" << test.size() << " interval=" << interval
                          << " reused=" << reused << " full_ms=" << full_ms / (test.size() - 4)
                          << " reuse_ms=" << test_ms / (test.size() - 4)
                          << " worst_frame_mean=" << worst_delta << " worst_temporal_mean=" << worst_temporal
                          << " max_fraction_temporal_over_0.02=" << worst_outliers << std::endl;
                if (worst_delta > 1. / 255 || worst_temporal > 1. / 255)
                    return 8;
            }
            return 0;
        }
        if (argc == 4 && (std::wstring_view(argv[3]) == L"--reuse-check" ||
                          std::wstring_view(argv[3]) == L"--reuse-multipass")) {
            xivrender::nr::EngineConfig config{std::filesystem::path(argv[1]), models[0], data, 512, 512};
            if (std::wstring_view(argv[3]) == L"--reuse-multipass")
                config.passes = 2;
            return compare_reuse(device.Get(), config) ? 0 : 8;
        }
        if (argc == 4) {
            models.emplace_back(argv[3]);
            models.emplace_back(argv[2]);
        }
        for (const auto &model : models) {
            const xivrender::nr::EngineConfig config{std::filesystem::path(argv[1]), model, data, 512, 512};
            if (!run_generation(engine, config, device.Get()))
                return 6;
        }
        return 0;
    } catch (const std::exception &error) {
        retain_and_exit(error.what());
    }
}
