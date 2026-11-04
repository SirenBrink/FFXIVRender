// SPDX-License-Identifier: GPL-3.0-or-later
// Verified ViT range policy adapted from SirenBrink OptiScaler DlssNrNative.
// No precision substitution; unknown modules always execute in full.
#include "xivrender/nr_reuse.hpp"
#include "xivrender/nr_vit_reuse.hpp"
#include <windows.h>
#include <d3d12.h>
#include <bcrypt.h>
#include <MinHook.h>
#include <array>
#include <wrl/client.h>
#include <optional>
#include <cmath>
#include <type_traits>
#include <map>
#include <vector>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
namespace xivrender::nr::reuse {
namespace {
struct Dim {
    unsigned x, y, z;
};
struct Kernel {
    void *function;
    Dim grid, block;
    unsigned shared;
    const void *params;
    unsigned bytes;
};
struct KernelEx {
    void *function;
    Dim grid, block;
    unsigned shared;
    const void *params;
    unsigned bytes;
    void **arguments;
};
static_assert(sizeof(Kernel) == 56 && sizeof(KernelEx) == 64);
using Module = int(__cdecl *)(ID3D12Device *, const void *, unsigned, void **);
using Function = int(__cdecl *)(ID3D12Device *, void *, const char *, void **);
using Destroy = int(__cdecl *)(ID3D12Device *, void *);
template <class K> using Launch = int(__cdecl *)(ID3D12GraphicsCommandList *, const K *, unsigned);
struct Shape {
    void *function;
    unsigned gx, gy, gz, bx, by, bz, shared;
    bool operator==(const Shape &) const = default;
};
Shape shape(const Kernel &k) {
    return {k.function, k.grid.x, k.grid.y, k.grid.z, k.block.x, k.block.y, k.block.z, k.shared};
}
struct Repack {
    uint64_t src, dst;
    unsigned width, height;
};
static_assert(sizeof(Repack) == 24);
constexpr unsigned strips = 8, strip_bytes = 128, sample_bytes = strips * strip_bytes;
struct ReadSlot {
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    uint64_t value = 0, frame = 0, epoch = 0;
};
struct Cache {
    Microsoft::WRL::ComPtr<ID3D12Resource> readback;
    std::array<ReadSlot, 4> slots{};
    std::array<uint8_t, sample_bytes> previous{};
    uint64_t frame = 0, epoch = 1, observed = 0;
    int recorded = -1;
    Microsoft::WRL::ComPtr<ID3D12Fence> retire_fence;
    uint64_t retire_value = 0, registry_epoch = 0;
    unsigned stable = 0;
    double activity = 0;
    Microsoft::WRL::ComPtr<ID3D12Resource> packed;
    // One opening repack, five kernels in each of eight transformer blocks, one closing repack.
    std::array<Shape, 42> sequence{};
    uint64_t opening = 0;
    unsigned skips = 0;
    bool ready = false, allocation_failed = false;
};
struct Evaluation {
    Cache *cache = nullptr;
    Kernel opening{};
    Repack inputs{};
    ID3D12GraphicsCommandList *commands = nullptr;
    unsigned interval = 1, index = 0;
    bool reset = false, skipping = false, finished = false, guarded = false, rejected = false;
};
thread_local Evaluation eval;
struct State {
    std::mutex mutex, install_mutex;
    DlssNrVitReuse::Filter filter;
    DlssNrVitReuse::RoleRegistry<void *> roles;
    DlssNrVitReuse::RoleRegistry<void *> fp8;
    std::map<const void *, Cache> caches; // Access serialized by the bridge session mutex.
    std::map<void *, unsigned> modules;
    Module module = nullptr;
    Function function = nullptr;
    Destroy destroy_module = nullptr, destroy_function = nullptr;
    Launch<Kernel> launch = nullptr;
    Launch<KernelEx> launch_ex = nullptr;
    bool installed = false, attempted = false;
    std::filesystem::path audit;
    std::map<void *, std::string> names;
    std::atomic<unsigned> audits{0};
    std::atomic<uint64_t> registry_epoch{1}, rejected_epoch{0};
};
State &state() {
    static auto *s = new State;
    return *s;
}
bool verified(const void *data, unsigned size) {
    if (!data || (size != 3202680 && size != 1417240))
        return false;
    // Original OptiScaler capture and 310.9.16 compatibility FP8 module.
    // Both use a self-contained ViT range, with a persistent decoder input.
    constexpr unsigned char profiles[][32] = {
        {0x3f, 0xa6, 0xf0, 0x76, 0xee, 0xcf, 0xbb, 0x6e, 0x19, 0xc3, 0x78, 0xf8, 0x4b, 0xbb, 0x70, 0x25,
         0xcd, 0x80, 0x5e, 0xd4, 0xde, 0x9a, 0x2f, 0x9c, 0x9b, 0x99, 0x5e, 0xb3, 0x4a, 0x7f, 0x3d, 0x76},
        {0x2a, 0x05, 0xb0, 0x56, 0x78, 0x3f, 0x74, 0xc6, 0x02, 0xb7, 0xa7, 0xa5, 0x3d, 0x48, 0x62, 0x95,
         0x47, 0x05, 0x4c, 0xd9, 0xb2, 0x3a, 0x4c, 0x75, 0xa9, 0x2b, 0xc2, 0xce, 0x77, 0xd6, 0xd9, 0xc3}};
    unsigned char digest[32]{};
    return BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, (PUCHAR)data, size, digest, 32) == 0 &&
           !memcmp(profiles[size == 1417240], digest, 32);
}
int __cdecl module(ID3D12Device *d, const void *b, unsigned n, void **out) {
    auto &s = state();
    int rc = s.module(d, b, n, out);
    if (!rc && out) {
        bool known = verified(b, n);
        std::lock_guard lock(s.mutex);
        s.modules[*out] = known ? n : 0;
        if (!s.audit.empty() && b && n < (64u << 20)) {
            std::ofstream f(s.audit / (std::to_string(n) + ".cubin"), std::ios::binary);
            f.write(static_cast<const char *>(b), n);
        }
        std::fprintf(stderr, "NR reuse module: bytes=%u verified=%d\n", n, known);
    }
    return rc;
}
int __cdecl function(ID3D12Device *d, void *m, const char *n, void **out) {
    auto &s = state();
    int rc = s.function(d, m, n, out);
    if (!rc && out && n) {
        std::lock_guard lock(s.mutex);
        auto role = DlssNrVitReuse::RoleOf(n);
        s.roles.Add(*out, m, role, s.modules[m]);
        s.fp8.Add(*out, m, role, s.modules[m] == 1417240);
        if (!s.audit.empty())
            s.names[*out] = n;
        if (role == DlssNrVitReuse::Role::Start)
            std::fprintf(stderr, "NR reuse start kernel: %s verified=%d\n", n, s.modules[m] != 0);
    }
    return rc;
}
int __cdecl destroy_module(ID3D12Device *d, void *m) {
    auto &s = state();
    {
        std::lock_guard lock(s.mutex);
        if (s.modules[m] == 1417240)
            ++s.registry_epoch;
        s.modules.erase(m);
        s.fp8.RemoveModule(m);
        if (s.roles.RemoveModule(m))
            s.filter.Clear();
    }
    return s.destroy_module(d, m);
}
int __cdecl destroy_function(ID3D12Device *d, void *f) {
    auto &s = state();
    {
        std::lock_guard lock(s.mutex);
        if (s.fp8.Lookup(f) != DlssNrVitReuse::Role::None)
            ++s.registry_epoch;
        s.fp8.RemoveFunction(f);
        if (s.roles.RemoveFunction(f))
            s.filter.Clear();
    }
    return s.destroy_function(d, f);
}
template <class K> bool hash_bindings(const K &kernel, uint64_t &signature) {
    if constexpr (std::is_same_v<K, KernelEx>)
        if (kernel.arguments)
            return false;
    std::array<unsigned char, 4096> bytes;
    SIZE_T read = 0;
    if (!kernel.params || !kernel.bytes || kernel.bytes > bytes.size() ||
        !ReadProcessMemory(GetCurrentProcess(), kernel.params, bytes.data(), kernel.bytes, &read) ||
        read != kernel.bytes)
        return false;
    const auto mix = [&](const void *value, size_t size) {
        const auto data = static_cast<const unsigned char *>(value);
        for (size_t i = 0; i < size; ++i) {
            signature ^= data[i];
            signature *= 1099511628211ull;
        }
    };
    mix(&kernel.function, sizeof(kernel.function));
    mix(&kernel.grid, sizeof(kernel.grid));
    mix(&kernel.block, sizeof(kernel.block));
    mix(&kernel.shared, sizeof(kernel.shared));
    mix(&kernel.bytes, sizeof(kernel.bytes));
    mix(bytes.data(), read);
    return true;
}
// The verified FP8 opening repack writes 1024 bytes per token in groups of
// 32 tokens. Allocate once per live feature. Release only at fenced feature
// teardown, even if reuse is disabled with older command lists outstanding.
bool ensure_cache(Cache &cache, ID3D12GraphicsCommandList *commands, const Repack &args) {
    const uint64_t tokens = uint64_t(args.width) * args.height;
    if (!tokens || tokens > 65536 || cache.allocation_failed)
        return false;
    const uint64_t bytes = ((tokens + 31) & ~uint64_t(31)) * 1024;
    if (cache.packed)
        return cache.readback && cache.packed->GetDesc().Width >= bytes;
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    cache.allocation_failed = true; // No repeated allocation attempts under VRAM pressure.
    if (FAILED(commands->GetDevice(IID_PPV_ARGS(&device))))
        return false;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = desc.SampleDesc.Count = 1;
    desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                               D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                               IID_PPV_ARGS(&cache.packed))))
        return false;
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    desc.Width = sample_bytes * cache.slots.size();
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                               IID_PPV_ARGS(&cache.readback)))) {
        cache.packed.Reset();
        return false;
    }
    cache.allocation_failed = false;
    return true;
}
// Read only completed samples, in submission order. The model keeps changing
// its recurrent features even on some stationary scenes. Only reuse a tensor
// that has agreed across consecutive full evaluations.
void poll(Cache &cache, ID3D12Fence *fence, uint64_t value, bool reset, unsigned remaining) {
    ++cache.frame;
    if (reset) {
        ++cache.epoch;
        cache.stable = 0;
        cache.observed = 0;
        cache.ready = false;
    }
    if (cache.recorded >= 0) {
        auto &slot = cache.slots[cache.recorded];
        slot.fence = fence;
        slot.value = value;
        cache.recorded = -1;
    }
    for (;;) {
        ReadSlot *oldest = nullptr;
        for (auto &slot : cache.slots)
            if (slot.frame && (!oldest || slot.frame < oldest->frame))
                oldest = &slot;
        if (!oldest || !oldest->fence)
            return;
        const auto completed = oldest->fence->GetCompletedValue();
        if (completed == UINT64_MAX || completed < oldest->value)
            return;
        if (oldest->epoch == cache.epoch) {
            const size_t offset = size_t(oldest - cache.slots.data()) * sample_bytes;
            D3D12_RANGE range{offset, offset + sample_bytes};
            void *mapped = nullptr;
            if (FAILED(cache.readback->Map(0, &range, &mapped))) {
                cache.stable = 0;
                return;
            }
            auto bytes = static_cast<const uint8_t *>(mapped) + offset;
            static const auto decoded = [] {
                std::array<float, 256> values{};
                for (unsigned i = 0; i < 256; ++i) {
                    int exponent = (i >> 3) & 15;
                    values[i] =
                        std::ldexp(float((exponent ? 8 : 0) + (i & 7)), (exponent ? exponent : 1) - 10);
                    if (i & 128)
                        values[i] = -values[i];
                }
                return values;
            }();
            double diff = 0, magnitude = 0;
            for (unsigned i = 0; i < sample_bytes; ++i) {
                if ((bytes[i] & 127) == 127 || (cache.previous[i] & 127) == 127) {
                    diff = 4 * std::max(1.0, magnitude);
                    break;
                }
                const float a = decoded[bytes[i]], b = decoded[cache.previous[i]];
                diff += std::abs(a - b);
                magnitude += std::max(std::abs(a), std::abs(b));
            }
            const double relative = diff / std::max(1e-9, magnitude);
            // Later passes amplify an early pass's error. Divide the allowed
            // change across the passes still to consume this tensor.
            const double tolerance = 0.20 / (2 * std::clamp(remaining, 1u, 8u) - 1);
            // Respond immediately to a spike. Two nearly identical frames
            // during an oscillation are not enough to declare it settled.
            cache.activity = cache.observed ? std::max(relative, 0.9 * cache.activity) : 0;
            cache.stable = cache.observed && cache.activity <= tolerance ? std::min(cache.stable + 1, 3u) : 0;
            cache.observed = oldest->frame;
            std::memcpy(cache.previous.data(), bytes, sample_bytes);
            const D3D12_RANGE none{};
            cache.readback->Unmap(0, &none);
        }
        *oldest = {};
    }
}
void sample_tensor(Cache &cache, ID3D12GraphicsCommandList *commands, uint64_t bytes) {
    for (unsigned i = 0; i < cache.slots.size(); ++i) {
        auto &slot = cache.slots[i];
        if (slot.frame)
            continue;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {cache.packed.Get(), 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                        D3D12_RESOURCE_STATE_COPY_SOURCE};
        commands->ResourceBarrier(1, &b);
        for (unsigned j = 0; j < strips; ++j)
            commands->CopyBufferRegion(
                cache.readback.Get(), i * sample_bytes + j * strip_bytes, cache.packed.Get(),
                std::min(bytes - strip_bytes, bytes * (2 * j + 1) / (2 * strips)), strip_bytes);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        commands->ResourceBarrier(1, &b);
        slot.frame = cache.frame;
        slot.epoch = cache.epoch;
        cache.recorded = int(i);
        return;
    }
}
bool repack_arguments(const Kernel &k, Repack &args) {
    SIZE_T read = 0;
    return k.bytes == sizeof(args) && k.params &&
           ReadProcessMemory(GetCurrentProcess(), k.params, &args, sizeof(args), &read) &&
           read == sizeof(args) && args.src && args.dst && args.width && args.height;
}
void order_uav(ID3D12GraphicsCommandList *commands) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    commands->ResourceBarrier(1, &barrier);
}
// A changed layout on a compute frame just passes through. Once work has
// actually been omitted the frame cannot be published on a schema mismatch.
std::optional<int> unexpected_split() {
    eval.cache->ready = false;
    eval.guarded = true;
    if (eval.skipping) {
        state().rejected_epoch.store(state().registry_epoch.load());
        eval.rejected = true;
        return -1;
    }
    return {};
}
std::optional<int> split_launch(ID3D12GraphicsCommandList *commands, const Kernel &k,
                                DlssNrVitReuse::Role role, Launch<Kernel> driver) {
    using DlssNrVitReuse::Role;
    auto &e = eval;
    if (!e.cache || e.guarded)
        return {};
    if (state().rejected_epoch.load() == e.cache->registry_epoch)
        return unexpected_split();
    auto &cache = *e.cache;
    if (!e.commands) {
        if (role != Role::Start)
            return {};
        if (e.finished || !repack_arguments(k, e.inputs) || !ensure_cache(cache, commands, e.inputs))
            return unexpected_split();
        uint64_t signature = 14695981039346656037ull;
        if (!hash_bindings(k, signature))
            return unexpected_split();
        e.commands = commands;
        e.opening = k;
        e.opening.params = nullptr;
        if (cache.opening != signature) {
            ++cache.epoch;
            cache.observed = 0;
            cache.stable = 0;
        }
        e.skipping = cache.ready && cache.stable >= 2 && cache.frame - cache.observed <= 8 && !e.reset &&
                     signature == cache.opening && cache.sequence[0] == shape(k) &&
                     cache.skips + 1 < e.interval;
        if (!e.skipping) {
            cache.ready = false;
            cache.skips = 0;
            cache.opening = signature;
        }
    }
    const bool last = e.index + 1 == cache.sequence.size();
    const Role expected = e.index == 0 ? Role::Start : last ? Role::End : Role::Inner;
    if (cache.registry_epoch != state().registry_epoch.load() || e.commands != commands || role != expected ||
        (e.skipping && cache.sequence[e.index] != shape(k)))
        return unexpected_split();
    if (!e.skipping)
        cache.sequence[e.index] = shape(k);
    ++e.index;
    if (!last)
        return e.skipping ? 0 : driver(commands, &k, 1);

    Repack args{};
    if (!repack_arguments(k, args) || args.width != e.inputs.width || args.height != e.inputs.height)
        return unexpected_split();
    int rc = 0;
    if (e.skipping) {
        // Always write this evaluation's real decoder destination. The cached
        // 1D tensor belongs exclusively to this pass and cannot alias model scratch.
        args.src = cache.packed->GetGPUVirtualAddress();
        Kernel restore = k;
        restore.params = &args;
        rc = driver(commands, &restore, 1);
        ++cache.skips;
    } else {
        rc = driver(commands, &k, 1);
        if (!rc) {
            // Snapshot the full result with the model's inverse layout transform.
            // Both repacks transfer packed words without a precision conversion.
            order_uav(commands);
            Repack save{args.dst, cache.packed->GetGPUVirtualAddress(), args.width, args.height};
            Kernel capture = e.opening;
            capture.params = &save;
            rc = driver(commands, &capture, 1);
            if (!rc)
                sample_tensor(cache, commands, uint64_t(args.width) * args.height * 1024);
            order_uav(commands);
        }
    }
    e.finished = rc == 0;
    e.commands = nullptr;
    if (rc)
        e.rejected = true;
    return rc;
}
template <class K> int dispatch(ID3D12GraphicsCommandList *c, const K *k, unsigned n, Launch<K> driver) {
    auto &s = state();
    if (!s.filter.Evaluating() || !k || !n)
        return driver(c, k, n);
    if (eval.rejected)
        return -1;
    if (eval.guarded)
        return driver(c, k, n);
    if (eval.cache) {
        using DlssNrVitReuse::Role;
        Role role;
        {
            std::lock_guard lock(s.mutex);
            role = s.fp8.Lookup(k[0].function);
            for (unsigned i = 1; i < n && role != Role::Start; ++i)
                if (s.fp8.Lookup(k[i].function) == Role::Start)
                    role = Role::Start;
        }
        if constexpr (std::is_same_v<K, Kernel>) {
            if (n == 1 && (eval.commands || role == Role::Start)) {
                if (auto result = split_launch(c, k[0], role, driver))
                    return *result;
            } else if (eval.commands || role == Role::Start) {
                if (auto result = unexpected_split())
                    return *result;
            }
        } else if (eval.commands || role == Role::Start) {
            if (auto result = unexpected_split())
                return *result;
        }
    }
    if (eval.guarded)
        return driver(c, k, n);
    std::vector<K> kept;
    bool filtered = false;
    {
        std::lock_guard lock(s.mutex);
        for (unsigned i = 0; i < n; ++i) {
            if (!s.audit.empty() && s.audits <= 2) {
                std::ofstream f(s.audit / "launches.txt", std::ios::app);
                f << s.audits.load() << ' ' << s.names[k[i].function] << ' ' << k[i].bytes;
                std::array<unsigned char, 4096> data{};
                SIZE_T read = 0;
                if (k[i].params && k[i].bytes <= data.size() &&
                    ReadProcessMemory(GetCurrentProcess(), k[i].params, data.data(), k[i].bytes, &read)) {
                    for (size_t b = 0; b < read; ++b)
                        f << ' ' << std::hex << std::setw(2) << std::setfill('0') << unsigned(data[b]);
                }
                f << '\n';
            }
            auto role = s.roles.Lookup(k[i].function);
            if (role == DlssNrVitReuse::Role::Start) {
                // The last repack writes the persistent decoder input. A
                // stable first repack alone says nothing about its destination.
                // If this submission does not expose both ends, run it in full.
                unsigned end = i + 1;
                while (end < n && s.roles.Lookup(k[end].function) == DlssNrVitReuse::Role::Inner)
                    ++end;
                uint64_t signature = 0;
                if (end < n && s.roles.Lookup(k[end].function) == DlssNrVitReuse::Role::End) {
                    signature = 14695981039346656037ull;
                    for (unsigned index : {i, end}) {
                        if (!hash_bindings(k[index], signature)) {
                            signature = 0;
                            break;
                        }
                    }
                }
                s.filter.CheckBindings(signature);
            }
            if (s.filter.Drop(role)) {
                if (!filtered) {
                    kept.reserve(n);
                    kept.insert(kept.end(), k, k + i);
                    filtered = true;
                }
            } else if (filtered)
                kept.push_back(k[i]);
        }
    }
    // Driver calls can reenter query/creation on another thread. Never hold
    // the tracking lock across a driver call, including unrelated DLSS work.
    return filtered ? (kept.empty() ? 0 : driver(c, kept.data(), unsigned(kept.size()))) : driver(c, k, n);
}
int __cdecl launch(ID3D12GraphicsCommandList *c, const Kernel *k, unsigned n) {
    return dispatch(c, k, n, state().launch);
}
int __cdecl launch_ex(ID3D12GraphicsCommandList *c, const KernelEx *k, unsigned n) {
    return dispatch(c, k, n, state().launch_ex);
}
} // namespace
bool install() {
    auto &s = state();
    std::lock_guard lock(s.install_mutex);
    if (s.attempted)
        return s.installed;
    s.attempted = true;
    wchar_t audit[32768]{};
    if (GetEnvironmentVariableW(L"XIVRENDER_NR_AUDIT_DIR", audit, 32768) > 0 &&
        std::filesystem::path(audit).is_absolute()) {
        s.audit = audit;
        std::filesystem::create_directories(s.audit);
    }
    HMODULE driver = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!driver)
        return false;
    auto query =
        reinterpret_cast<void *(__cdecl *)(unsigned)>(GetProcAddress(driver, "nvapi_QueryInterface"));
    if (!query)
        return false;
    auto init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED)
        return false;
    struct Hook {
        unsigned id;
        void *replacement;
        void **original;
        void *target = nullptr;
    };
    std::array<Hook, 6> hooks{{{0xad1a677d, (void *)&module, (void **)&s.module},
                               {0xe2436e22, (void *)&function, (void **)&s.function},
                               {0x24973538, (void *)&launch, (void **)&s.launch},
                               {0x846a9bf0, (void *)&launch_ex, (void **)&s.launch_ex},
                               {0x41c65285, (void *)&destroy_module, (void **)&s.destroy_module},
                               {0xdf295ea6, (void *)&destroy_function, (void **)&s.destroy_function}}};
    unsigned created = 0;
    for (auto &h : hooks) {
        h.target = query(h.id);
        auto result =
            h.target ? MH_CreateHook(h.target, h.replacement, h.original) : MH_ERROR_FUNCTION_NOT_FOUND;
        if (result != MH_OK) {
            std::fprintf(stderr, "NR reuse hook unavailable: id=%x status=%d\n", h.id, int(result));
            break;
        }
        ++created;
    }
    if (created != hooks.size()) {
        for (unsigned i = 0; i < created; ++i)
            MH_RemoveHook(hooks[i].target);
        return false;
    }
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&install), &pinned)) {
        for (auto &h : hooks)
            MH_RemoveHook(h.target);
        return false;
    }
    for (auto &h : hooks)
        if (MH_EnableHook(h.target) != MH_OK) {
            for (auto &r : hooks) {
                MH_DisableHook(r.target);
                MH_RemoveHook(r.target);
            }
            return false;
        }
    s.installed = true;
    std::fprintf(stderr, "NR reuse hooks installed\n");
    return true;
}
void begin(const void *f, bool reset, bool force_compute, unsigned interval, unsigned remaining,
           ID3D12Fence *fence, uint64_t value) {
    auto &s = state();
    eval = {};
    if (!s.installed)
        return;
    if (interval < 2) {
        s.filter.Invalidate(f);
        if (auto found = s.caches.find(f); found != s.caches.end()) {
            auto &cache = found->second;
            cache.ready = false;
            cache.stable = 0;
            cache.observed = 0;
            ++cache.epoch;
            if (!cache.retire_fence && fence) {
                cache.retire_fence = fence;
                cache.retire_value = value;
            }
            if (cache.retire_fence) {
                const auto done = cache.retire_fence->GetCompletedValue();
                if (done != UINT64_MAX && done >= cache.retire_value)
                    s.caches.erase(found);
            }
        }
        return;
    }
    auto &cache = s.caches[f];
    cache.retire_fence.Reset();
    const auto registry_epoch = s.registry_epoch.load();
    poll(cache, fence, value, reset || registry_epoch != cache.registry_epoch, remaining);
    cache.registry_epoch = registry_epoch;
    eval.cache = &cache;
    eval.reset = reset || force_compute;
    eval.interval = std::min(interval, 4u);
    s.filter.Begin(f, reset || force_compute, std::min(interval, 4u));
    ++s.audits;
}
Counts end(bool success) {
    auto &s = state();
    Counts c{s.filter.EvaluationComputed(), s.filter.EvaluationReused(),
             s.filter.Disabled() || s.filter.UnverifiedBindings()};
    if (eval.cache) {
        auto &cache = *eval.cache;
        if (eval.commands)
            eval.guarded = true;
        const bool incomplete = eval.skipping && !eval.finished;
        cache.ready = success && eval.finished && !eval.guarded && !eval.rejected;
        if (cache.ready)
            c = eval.skipping ? Counts{0, 1, false} : Counts{1, 0, false};
        c.disabled |= eval.guarded;
        c.rejected = incomplete || eval.rejected;
        eval = {};
    }
    bool valid = s.filter.End();
    if (!success || !valid) {
        s.filter.Clear();
        return {0, 0, !valid, c.rejected};
    }
    return c;
}
void forget(const void *f) {
    state().filter.Invalidate(f);
    state().caches.erase(f);
}
} // namespace xivrender::nr::reuse
