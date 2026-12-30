#include "xivrender/gpu_telemetry.hpp"
#include "xivrender/process_shutdown.hpp"
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace xivrender::gpu_telemetry {
namespace {

using Microsoft::WRL::ComPtr;

constexpr UINT kVendorNvidia = 0x10DE;
constexpr UINT kVendorAmd    = 0x1002;
constexpr UINT kVendorIntel  = 0x8086;

std::string wide_to_utf8(const wchar_t *ws) {
    if (!ws || !*ws)
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1)
        return {};
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), n, nullptr, nullptr);
    return out;
}

std::string to_lower_ascii(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool names_match(const std::string &a, const std::string &b) {
    const auto la = to_lower_ascii(a);
    const auto lb = to_lower_ascii(b);
    if (la.empty() || lb.empty())
        return false;
    return la.find(lb) != std::string::npos || lb.find(la) != std::string::npos;
}

// ---------------------------------------------------------------------------
// NVIDIA NVML (nvml.dll — ships with NVIDIA display drivers)
// ---------------------------------------------------------------------------
struct NvmlBackend {
    using nvmlReturn_t = int;
    using nvmlDevice_t = struct nvmlDevice_st *;
    static constexpr nvmlReturn_t kSuccess = 0;
    static constexpr unsigned kTempGpu = 0;

    using InitFn = nvmlReturn_t (*)();
    using ShutdownFn = nvmlReturn_t (*)();
    using CountFn = nvmlReturn_t (*)(unsigned *);
    using HandleFn = nvmlReturn_t (*)(unsigned, nvmlDevice_t *);
    using NameFn = nvmlReturn_t (*)(nvmlDevice_t, char *, unsigned);
    using TempFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned, unsigned *);
    using PowerFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned *);

    HMODULE module = nullptr;
    bool initialized = false;
    nvmlDevice_t device = nullptr;
    ShutdownFn shutdown_fn = nullptr;
    TempFn temp_fn = nullptr;
    PowerFn power_fn = nullptr;

    bool init(const std::string &adapter_name) {
        module = LoadLibraryW(L"nvml.dll");
        if (!module) {
            wchar_t pf[MAX_PATH]{};
            if (GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH)) {
                std::wstring path = std::wstring(pf) + L"\\NVIDIA Corporation\\NVSMI\\nvml.dll";
                module = LoadLibraryW(path.c_str());
            }
        }
        if (!module)
            return false;
        auto init_fn = reinterpret_cast<InitFn>(GetProcAddress(module, "nvmlInit_v2"));
        if (!init_fn)
            init_fn = reinterpret_cast<InitFn>(GetProcAddress(module, "nvmlInit"));
        shutdown_fn = reinterpret_cast<ShutdownFn>(GetProcAddress(module, "nvmlShutdown"));
        auto count_fn = reinterpret_cast<CountFn>(GetProcAddress(module, "nvmlDeviceGetCount_v2"));
        auto handle_fn = reinterpret_cast<HandleFn>(GetProcAddress(module, "nvmlDeviceGetHandleByIndex_v2"));
        auto name_fn = reinterpret_cast<NameFn>(GetProcAddress(module, "nvmlDeviceGetName"));
        temp_fn = reinterpret_cast<TempFn>(GetProcAddress(module, "nvmlDeviceGetTemperature"));
        power_fn = reinterpret_cast<PowerFn>(GetProcAddress(module, "nvmlDeviceGetPowerUsage"));
        if (!init_fn || !shutdown_fn || !count_fn || !handle_fn || (!temp_fn && !power_fn)) {
            close();
            return false;
        }
        if (init_fn() != kSuccess) {
            close();
            return false;
        }
        initialized = true;
        unsigned count = 0;
        if (count_fn(&count) != kSuccess || count == 0) {
            close();
            return false;
        }
        nvmlDevice_t fallback = nullptr;
        for (unsigned i = 0; i < count; ++i) {
            nvmlDevice_t dev = nullptr;
            if (handle_fn(i, &dev) != kSuccess || !dev)
                continue;
            if (!fallback)
                fallback = dev;
            if (name_fn) {
                char buf[128]{};
                if (name_fn(dev, buf, sizeof(buf)) == kSuccess && names_match(adapter_name, buf)) {
                    device = dev;
                    break;
                }
            }
        }
        if (!device)
            device = fallback;
        if (!device) {
            close();
            return false;
        }
        return true;
    }

    bool poll(Snapshot &out) {
        if (!device)
            return false;
        bool any = false;
        if (temp_fn) {
            unsigned temp = 0;
            if (temp_fn(device, kTempGpu, &temp) == kSuccess && temp > 0 && temp < 150) {
                out.has_temperature = true;
                out.temperature_c = static_cast<float>(temp);
                any = true;
            }
        }
        if (power_fn) {
            unsigned mw = 0;
            if (power_fn(device, &mw) == kSuccess && mw > 0 && mw < 2000000) {
                out.has_power = true;
                out.power_watts = static_cast<float>(mw) / 1000.0f;
                any = true;
            }
        }
        if (any)
            out.provider = "NVML";
        return any;
    }

    void close() {
        if (initialized && shutdown_fn)
            shutdown_fn();
        initialized = false;
        device = nullptr;
        shutdown_fn = nullptr;
        temp_fn = nullptr;
        power_fn = nullptr;
        if (module) {
            FreeLibrary(module);
            module = nullptr;
        }
    }
};

// ---------------------------------------------------------------------------
// AMD ADL2 (atiadlxx.dll — ships with AMD Adrenalin display drivers)
// ---------------------------------------------------------------------------
struct AdlBackend {
    static constexpr int kOk = 0;
    static constexpr int kSensorTempEdge = 8;      // ADL_PMLOG_TEMPERATURE_EDGE
    static constexpr int kSensorTempHotspot = 27;  // ADL_PMLOG_TEMPERATURE_HOTSPOT
    static constexpr int kSensorAsicPower = 23;    // ADL_PMLOG_ASIC_POWER
    static constexpr int kSensorBoardPower = 73;   // ADL_PMLOG_BOARD_POWER

    struct AdapterInfo {
        int iSize;
        int iAdapterIndex;
        char strUDID[256];
        int iBusNumber;
        int iDeviceNumber;
        int iFunctionNumber;
        int iVendorID;
        char strAdapterName[256];
        char strDisplayName[256];
        int iPresent;
        int iExist;
        char strDriverPath[256];
        char strDriverPathExt[256];
        char strPNPString[256];
        int iOSDisplayIndex;
    };
    struct SingleSensorData {
        int supported;
        int value;
    };
    struct PmLogDataOutput {
        int size;
        SingleSensorData sensors[256];
    };

    using MallocCb = void *(__stdcall *)(int);
    using CreateFn = int (*)(MallocCb, int, void **);
    using DestroyFn = int (*)(void *);
    using NumAdaptersFn = int (*)(void *, int *);
    using AdapterInfoFn = int (*)(void *, AdapterInfo *, int);
    using PmLogFn = int (*)(void *, int, PmLogDataOutput *);

    static void *__stdcall alloc_cb(int size) {
        return std::malloc(size > 0 ? static_cast<size_t>(size) : 1u);
    }

    HMODULE module = nullptr;
    void *ctx = nullptr;
    int adapter_index = -1;
    DestroyFn destroy_fn = nullptr;
    PmLogFn pm_log_fn = nullptr;

    bool init(const std::string &adapter_name) {
        module = LoadLibraryW(L"atiadlxx.dll");
        if (!module)
            return false;
        auto create_fn = reinterpret_cast<CreateFn>(GetProcAddress(module, "ADL2_Main_Control_Create"));
        destroy_fn = reinterpret_cast<DestroyFn>(GetProcAddress(module, "ADL2_Main_Control_Destroy"));
        auto num_fn = reinterpret_cast<NumAdaptersFn>(GetProcAddress(module, "ADL2_Adapter_NumberOfAdapters_Get"));
        auto info_fn = reinterpret_cast<AdapterInfoFn>(GetProcAddress(module, "ADL2_Adapter_AdapterInfo_Get"));
        pm_log_fn = reinterpret_cast<PmLogFn>(GetProcAddress(module, "ADL2_New_QueryPMLogData_Get"));
        if (!create_fn || !destroy_fn || !num_fn || !info_fn || !pm_log_fn) {
            close();
            return false;
        }
        if (create_fn(&alloc_cb, 1, &ctx) != kOk || !ctx) {
            close();
            return false;
        }
        int num = 0;
        if (num_fn(ctx, &num) != kOk || num <= 0) {
            close();
            return false;
        }
        std::vector<AdapterInfo> infos(static_cast<size_t>(num));
        std::memset(infos.data(), 0, infos.size() * sizeof(AdapterInfo));
        if (info_fn(ctx, infos.data(), static_cast<int>(infos.size() * sizeof(AdapterInfo))) != kOk) {
            close();
            return false;
        }
        int fallback = -1;
        for (const auto &info : infos) {
            if (info.iVendorID != static_cast<int>(kVendorAmd))
                continue;
            if (fallback < 0)
                fallback = info.iAdapterIndex;
            if (names_match(adapter_name, info.strAdapterName)) {
                adapter_index = info.iAdapterIndex;
                break;
            }
        }
        if (adapter_index < 0)
            adapter_index = fallback;
        if (adapter_index < 0) {
            close();
            return false;
        }
        return true;
    }

    bool poll(Snapshot &out) {
        if (!ctx || adapter_index < 0 || !pm_log_fn)
            return false;
        PmLogDataOutput data{};
        data.size = sizeof(data);
        if (pm_log_fn(ctx, adapter_index, &data) != kOk)
            return false;
        bool any = false;
        if (data.sensors[kSensorTempEdge].supported && data.sensors[kSensorTempEdge].value > 0 &&
            data.sensors[kSensorTempEdge].value < 150) {
            out.has_temperature = true;
            out.temperature_c = static_cast<float>(data.sensors[kSensorTempEdge].value);
            any = true;
        }
        if (data.sensors[kSensorTempHotspot].supported && data.sensors[kSensorTempHotspot].value > 0 &&
            data.sensors[kSensorTempHotspot].value < 150) {
            out.has_hotspot = true;
            out.hotspot_c = static_cast<float>(data.sensors[kSensorTempHotspot].value);
            if (!out.has_temperature) {
                out.has_temperature = true;
                out.temperature_c = out.hotspot_c;
            }
            any = true;
        }
        if (data.sensors[kSensorBoardPower].supported && data.sensors[kSensorBoardPower].value > 0 &&
            data.sensors[kSensorBoardPower].value < 2000) {
            out.has_power = true;
            out.power_watts = static_cast<float>(data.sensors[kSensorBoardPower].value);
            any = true;
        } else if (data.sensors[kSensorAsicPower].supported && data.sensors[kSensorAsicPower].value > 0 &&
                   data.sensors[kSensorAsicPower].value < 2000) {
            out.has_power = true;
            out.power_watts = static_cast<float>(data.sensors[kSensorAsicPower].value);
            any = true;
        }
        if (any)
            out.provider = "ADL2";
        return any;
    }

    void close() {
        if (ctx && destroy_fn)
            destroy_fn(ctx);
        ctx = nullptr;
        adapter_index = -1;
        destroy_fn = nullptr;
        pm_log_fn = nullptr;
        if (module) {
            FreeLibrary(module);
            module = nullptr;
        }
    }
};

// ---------------------------------------------------------------------------
// Intel IGCL (ControlLib.dll — ships with Intel Arc / Xe display drivers)
// ---------------------------------------------------------------------------
struct IgclBackend {
    using ctl_result_t = int32_t;
    static constexpr ctl_result_t kSuccess = 0;

    struct ApplicationId {
        uint32_t Data1;
        uint16_t Data2;
        uint16_t Data3;
        uint8_t Data4[8];
    };
    struct InitArgs {
        uint32_t Size;
        uint8_t Version;
        uint32_t AppVersion;
        uint32_t flags;
        uint32_t SupportedVersion;
        ApplicationId ApplicationUID;
    };
    struct PowerEnergyCounter {
        uint32_t Size;      // ctl_power_energy_counter_t header
        uint8_t Version;
        uint64_t energy;    // microjoules
        uint64_t timestamp; // microseconds
    };

    using InitFn = ctl_result_t (*)(InitArgs *, void **);
    using CloseFn = ctl_result_t (*)(void *);
    using EnumDevFn = ctl_result_t (*)(void *, uint32_t *, void **);
    using EnumTempFn = ctl_result_t (*)(void *, uint32_t *, void **);
    using TempGetFn = ctl_result_t (*)(void *, double *);
    using EnumPowFn = ctl_result_t (*)(void *, uint32_t *, void **);
    using PowEnergyFn = ctl_result_t (*)(void *, PowerEnergyCounter *);

    HMODULE module = nullptr;
    void *api = nullptr;
    void *temp_sensor = nullptr;
    void *power_domain = nullptr;
    CloseFn close_fn = nullptr;
    TempGetFn temp_get_fn = nullptr;
    PowEnergyFn pow_energy_fn = nullptr;
    bool have_prev_energy = false;
    PowerEnergyCounter prev_energy{};

    bool init() {
        module = LoadLibraryW(L"ControlLib.dll");
        if (!module)
            return false;
        auto init_fn = reinterpret_cast<InitFn>(GetProcAddress(module, "ctlInit"));
        close_fn = reinterpret_cast<CloseFn>(GetProcAddress(module, "ctlClose"));
        auto enum_dev = reinterpret_cast<EnumDevFn>(GetProcAddress(module, "ctlEnumerateDevices"));
        auto enum_temp = reinterpret_cast<EnumTempFn>(GetProcAddress(module, "ctlEnumTemperatureSensors"));
        temp_get_fn = reinterpret_cast<TempGetFn>(GetProcAddress(module, "ctlTemperatureGetState"));
        auto enum_pow = reinterpret_cast<EnumPowFn>(GetProcAddress(module, "ctlEnumPowerDomains"));
        pow_energy_fn = reinterpret_cast<PowEnergyFn>(GetProcAddress(module, "ctlPowerGetEnergyCounter"));
        if (!init_fn || !close_fn || !enum_dev) {
            close();
            return false;
        }
        InitArgs args{};
        args.Size = sizeof(args);
        args.Version = 0;
        args.AppVersion = (1u << 16); // CTL_IMPL_MAJOR_VERSION 1.0
        if (init_fn(&args, &api) != kSuccess || !api) {
            close();
            return false;
        }
        uint32_t count = 0;
        if (enum_dev(api, &count, nullptr) != kSuccess || count == 0) {
            close();
            return false;
        }
        std::vector<void *> devices(count, nullptr);
        if (enum_dev(api, &count, devices.data()) != kSuccess || count == 0 || !devices[0]) {
            close();
            return false;
        }
        void *dev = devices[0];
        if (enum_temp && temp_get_fn) {
            uint32_t tc = 0;
            if (enum_temp(dev, &tc, nullptr) == kSuccess && tc > 0) {
                std::vector<void *> sensors(tc, nullptr);
                if (enum_temp(dev, &tc, sensors.data()) == kSuccess && tc > 0)
                    temp_sensor = sensors[0];
            }
        }
        if (enum_pow && pow_energy_fn) {
            uint32_t pc = 0;
            if (enum_pow(dev, &pc, nullptr) == kSuccess && pc > 0) {
                std::vector<void *> domains(pc, nullptr);
                if (enum_pow(dev, &pc, domains.data()) == kSuccess && pc > 0)
                    power_domain = domains[0];
            }
        }
        if (!temp_sensor && !power_domain) {
            close();
            return false;
        }
        return true;
    }

    bool poll(Snapshot &out) {
        bool any = false;
        if (temp_sensor && temp_get_fn) {
            double c = 0.0;
            if (temp_get_fn(temp_sensor, &c) == kSuccess && std::isfinite(c) && c > 0.0 && c < 150.0) {
                out.has_temperature = true;
                out.temperature_c = static_cast<float>(c);
                any = true;
            }
        }
        if (power_domain && pow_energy_fn) {
            PowerEnergyCounter cur{};
            cur.Size = sizeof(cur);
            cur.Version = 0;
            if (pow_energy_fn(power_domain, &cur) == kSuccess) {
                if (have_prev_energy && cur.timestamp > prev_energy.timestamp && cur.energy >= prev_energy.energy) {
                    const double dt_s = static_cast<double>(cur.timestamp - prev_energy.timestamp) * 1e-6;
                    const double de_j = static_cast<double>(cur.energy - prev_energy.energy) * 1e-6;
                    const double watts = dt_s > 1e-4 ? de_j / dt_s : 0.0;
                    if (std::isfinite(watts) && watts > 0.0 && watts < 2000.0) {
                        out.has_power = true;
                        out.power_watts = static_cast<float>(watts);
                        any = true;
                    }
                }
                prev_energy = cur;
                have_prev_energy = true;
            }
        }
        if (any)
            out.provider = "IGCL";
        return any;
    }

    void close() {
        if (api && close_fn)
            close_fn(api);
        api = nullptr;
        temp_sensor = nullptr;
        power_domain = nullptr;
        close_fn = nullptr;
        temp_get_fn = nullptr;
        pow_energy_fn = nullptr;
        have_prev_energy = false;
        if (module) {
            FreeLibrary(module);
            module = nullptr;
        }
    }
};

struct State {
    std::mutex mutex;
    bool attached = false;
    UINT vendor_id = 0;
    LUID adapter_luid{};
    std::string adapter_name;
    ComPtr<IDXGIAdapter3> adapter3;
    ComPtr<IDXGIDevice3> dxgi_device3;
    NvmlBackend nvml;
    AdlBackend adl;
    IgclBackend igcl;
    ULONGLONG last_poll_ms = 0;
    ULONGLONG last_trim_ms = 0;
    std::uint64_t generation = 0;
    bool backend_ready = false;
    std::thread init_thread;
    Snapshot cached;

    void close_backends() {
        nvml.close();
        adl.close();
        igcl.close();
        adapter3.Reset();
        dxgi_device3.Reset();
        backend_ready = false;
    }
};

std::atomic<float> g_vram_pressure{0.0f};
std::atomic<bool> g_vram_over_budget{false};

State &state() {
    static State *s = new State();
    return *s;
}

} // namespace

void attach(ID3D11Device *device) {
    if (!device)
        return;
    ComPtr<IDXGIDevice> dxgi_device;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi_device))))
        return;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgi_device->GetAdapter(&adapter)))
        return;
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(adapter->GetDesc(&desc)))
        return;

    auto &s = state();
    std::thread old_init;
    UINT vendor_id = 0;
    std::string adapter_name;
    std::uint64_t gen = 0;
    {
        std::lock_guard lock(s.mutex);
        if (s.attached && s.vendor_id == desc.VendorId &&
            s.adapter_luid.LowPart == desc.AdapterLuid.LowPart &&
            s.adapter_luid.HighPart == desc.AdapterLuid.HighPart)
            return;

        old_init = std::move(s.init_thread);
        s.close_backends();
        s.vendor_id = desc.VendorId;
        s.adapter_luid = desc.AdapterLuid;
        s.adapter_name = wide_to_utf8(desc.Description);
        adapter.As(&s.adapter3);
        dxgi_device.As(&s.dxgi_device3);
        s.cached = Snapshot{};
        s.cached.adapter_name = s.adapter_name;
        s.last_poll_ms = 0;
        s.last_trim_ms = 0;
        s.attached = true;
        gen = ++s.generation;
        vendor_id = s.vendor_id;
        adapter_name = s.adapter_name;
        g_vram_pressure.store(0.0f, std::memory_order_relaxed);
        g_vram_over_budget.store(false, std::memory_order_relaxed);
    }
    if (old_init.joinable() && !process_shutting_down())
        old_init.join();
    // Initialize NVML / ADL2 / IGCL off the render thread so a wedged vendor
    // telemetry service after a crash can never hang FFXIV startup or Present.
    if (!process_shutting_down() &&
        (vendor_id == kVendorNvidia || vendor_id == kVendorAmd || vendor_id == kVendorIntel)) {
        std::lock_guard lock(s.mutex);
        if (s.generation == gen) {
            s.init_thread = std::thread([gen, vendor_id, adapter_name] {
                if (process_shutting_down())
                    return;
                NvmlBackend nvml_local;
                AdlBackend adl_local;
                IgclBackend igcl_local;
                bool ok = false;
                if (vendor_id == kVendorNvidia)
                    ok = nvml_local.init(adapter_name);
                else if (vendor_id == kVendorAmd)
                    ok = adl_local.init(adapter_name);
                else if (vendor_id == kVendorIntel)
                    ok = igcl_local.init();
                if (process_shutting_down())
                    return;
                auto &st = state();
                bool stale = false;
                {
                    std::lock_guard guard(st.mutex);
                    if (st.generation == gen && st.attached) {
                        if (vendor_id == kVendorNvidia)
                            st.nvml = nvml_local;
                        else if (vendor_id == kVendorAmd)
                            st.adl = adl_local;
                        else if (vendor_id == kVendorIntel)
                            st.igcl = igcl_local;
                        st.backend_ready = ok;
                    } else {
                        stale = true;
                    }
                }
                if (stale) {
                    nvml_local.close();
                    adl_local.close();
                    igcl_local.close();
                }
            });
        }
    }
}

Snapshot sample() {
    auto &s = state();
    std::lock_guard lock(s.mutex);
    if (!s.attached)
        return {};
    const ULONGLONG now = GetTickCount64();
    if (s.last_poll_ms != 0 && now - s.last_poll_ms < 1000)
        return s.cached;
    s.last_poll_ms = now;

    Snapshot next;
    next.vendor_id = s.vendor_id;
    next.adapter_name = s.adapter_name;
    bool ok = false;
    if (s.backend_ready) {
        if (s.vendor_id == kVendorNvidia)
            ok = s.nvml.poll(next);
        else if (s.vendor_id == kVendorAmd)
            ok = s.adl.poll(next);
        else if (s.vendor_id == kVendorIntel)
            ok = s.igcl.poll(next);
    }

    if (s.adapter3) {
        DXGI_QUERY_VIDEO_MEMORY_INFO vmi{};
        if (SUCCEEDED(s.adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vmi)) &&
            vmi.Budget > 0) {
            constexpr double kMiB = 1024.0 * 1024.0;
            next.has_vram = true;
            next.vram_used_mb = static_cast<double>(vmi.CurrentUsage) / kMiB;
            next.vram_budget_mb = static_cast<double>(vmi.Budget) / kMiB;
            next.vram_pressure = static_cast<float>(static_cast<double>(vmi.CurrentUsage) /
                                                    static_cast<double>(vmi.Budget));
            g_vram_pressure.store(next.vram_pressure, std::memory_order_relaxed);
            const bool prev_over = g_vram_over_budget.load(std::memory_order_relaxed);
            const bool now_over = prev_over ? (next.vram_pressure >= 0.88f) : (next.vram_pressure >= 0.96f);
            g_vram_over_budget.store(now_over, std::memory_order_release);
            // Proactively ask DXGI/D3D11 to trim idle driver allocations when
            // VRAM approaches budget (throttled to at most once every 10s).
            if (next.vram_pressure >= 0.92f && s.dxgi_device3 && (s.last_trim_ms == 0 || now - s.last_trim_ms >= 10000)) {
                s.last_trim_ms = now;
                s.dxgi_device3->Trim();
            }
            ok = true;
        }
    }

    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem) && mem.ullTotalPhys > 0) {
        constexpr double kMiB = 1024.0 * 1024.0;
        next.has_ram = true;
        next.ram_total_mb = static_cast<double>(mem.ullTotalPhys) / kMiB;
        next.ram_used_mb = static_cast<double>(mem.ullTotalPhys - mem.ullAvailPhys) / kMiB;
        ok = true;
    }

    next.available = ok;
    if (ok) {
        s.cached = next;
    } else if (!s.cached.available) {
        s.cached = next;
    }
    return s.cached;
}

float vram_pressure() {
    return g_vram_pressure.load(std::memory_order_relaxed);
}

bool vram_high_pressure() {
    return g_vram_pressure.load(std::memory_order_relaxed) >= 0.85f;
}

bool vram_over_budget() {
    return g_vram_over_budget.load(std::memory_order_acquire);
}

void shutdown() {
    if (process_shutting_down())
        return;
    auto &s = state();
    std::thread to_join;
    {
        std::lock_guard lock(s.mutex);
        ++s.generation;
        s.attached = false;
        to_join = std::move(s.init_thread);
    }
    if (to_join.joinable())
        to_join.join();
    std::lock_guard lock(s.mutex);
    s.close_backends();
    s.vendor_id = 0;
    s.adapter_luid = {};
    s.adapter_name.clear();
    s.last_poll_ms = 0;
    s.last_trim_ms = 0;
    s.cached = Snapshot{};
    g_vram_pressure.store(0.0f, std::memory_order_relaxed);
    g_vram_over_budget.store(false, std::memory_order_relaxed);
}

} // namespace xivrender::gpu_telemetry
