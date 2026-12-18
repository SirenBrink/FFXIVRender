# NR Pass/Setting Change Stall Fix

## Summary

Changing Neural Rendering (NR) settings at runtime (pass count, model scale, PreSR toggle, or runtime version) previously froze the FFXIV render thread for **5.2–6.5 seconds** per change (and up to ~90 seconds under heavy system contention), often followed by a 2–3 second D3D11 queue backup.

Two changes eliminated that stall and made live NR pass/setting changes smooth and near-instant:
1. **Caching compiled DXBC bytecode** once per process (`59e1a41`).
2. **Retaining compiled `ID3D11ComputeShader` objects across `Images::Reset()`** (`cdcfad4`), paired with relaxing the transient busy-frame teardown threshold from `2000 ms` to `5000 ms` (`59e1a41`).

---

## Root Cause

Whenever an NR generation was retired and recreated (for example, changing `passes` or toggling PreSR), `Pipeline::Impl::retire()` called `images.Reset()` before shutting down the D3D11/D3D12 bridge (`src/nr_pipeline.cpp`).

Previously, `Images::Reset()` did:

```cpp
void Images::Reset() {
    *impl_ = Impl{};
}
```

Although `Images::Reset()` only needed to release cached SRVs/UAVs and temporary textures so no shared bridge surfaces remained referenced during `Bridge::Shutdown()`, resetting the entire `Impl` struct also destroyed:
- `prepare` and `compose` (`ID3D11ComputeShader`)
- `own` (`ID3D11DeviceContextState`)
- `constants` (`ID3D11Buffer`)

On the first frame of the new NR generation, `Images::Prepare()` saw those pointers were null and synchronously ran both:
1. `D3DCompile(..., D3DCOMPILE_OPTIMIZATION_LEVEL3)` on the HLSL `Prepare` and `Compose` compute shaders, and
2. `ID3D11Device::CreateComputeShader(...)`, where the NVIDIA driver compiled the DXBC bytecode into GPU SASS on the render thread.

CPU-phase instrumentation in `nr_recorder.cpp` (`6988357`) confirmed in `XIVRender.log` that even after caching `D3DCompile` bytecode, `CreateComputeShader` alone still blocked the render thread for **6,453 ms** on a pass-count change (`creates=3`), starving FFXIV's D3D11 queue immediately afterward.

---

## Changes Made

### 1. Process-wide DXBC Bytecode Cache (`src/nr_images.cpp`, commit `59e1a41`)
- Added a thread-safe static cache for the compiled `Prepare` and `Compose` `ID3DBlob` bytecode inside `Images::Impl::initialize()`.
- `D3DCompile` now runs at most once per process instead of on every NR recreation.

### 2. Shader-Preserving `Images::Reset()` (`src/nr_images.cpp`, commit `cdcfad4`)
- Replaced `*impl_ = Impl{}` with targeted resource cleanup that drops only per-generation textures, views, and history:
  - `views` (cached SRVs on native color/depth/motion)
  - `composite`, `composite_view`
  - `history`, `history_srv`, `history_uav`, `luma`, `luma_srv`, `luma_uav`
  - `history_index`, `history_valid`, `width`, `height`, `format`
- Retained `device`, `context`, `own`, `prepare`, `compose`, and `constants` because the game's D3D11 device does not change across NR setting updates.
- On the next frame, `Images::Impl::initialize()` hits its existing fast path (`device.Get() == d && own && prepare && compose && constants`), skipping both `D3DCompile` and `CreateComputeShader` completely. If the D3D11 device ever *does* change, `initialize()` still rebuilds everything cleanly.

### 3. Relaxed Transient GPU-Busy Teardown (`src/nr_pipeline.cpp`, commit `59e1a41`)
- Raised the consecutive busy-frame teardown threshold in `Pipeline::BeginAsync()` from `2000 ms` to `5000 ms`.
- Brief GPU hiccups during pass switches or zone loads now skip NR frames gracefully instead of triggering `memory_failure()` and tearing down/recreating the entire NR D3D12 device.

---

## Observed Result

- **Before:** Every NR pass/mode switch blocked `images.Prepare` on the render thread for **5.2–6.5 s** (`XIVRender.log`), followed by multi-second D3D11 queue stalls.
- **After:** Live NR pass/setting changes reuse the already-compiled D3D11 compute shaders with no shader-compile hitch and noticeably smoother transitions.
