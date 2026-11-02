# 0.4.42: HDR UI composition, XeFG 6X and VRR limits

The user accepted 0.4.41 FSR motion quality and higher factors. This candidate addresses bright moving edges behind HUD panels, makes HUD isolation unconditional, extends XeFG to 5X/6X, and adds an output FPS cap.

## HUD and previews

HUD isolation is always enabled; the checkbox and serialized setting are removed. Old INI values are ignored. REST still requires a valid capture before it can supply a HUDless frame.

The FSR Enabler HDR path now interpolates the clean scene and composites native UI afterward. Opaque native UI pixels copy the actual real-frame pixel. Translucent pixels use native UI transmittance and linear-light residual composition, including dark panels. Pure world pixels retain interpolation. This protects character previews without making the surrounding transparent HUD opaque. Existing shader files are untouched.

The controlled native-UI replay test reproduced a maximum transparent-panel error of about 393 ten-bit colour codes with the prior composition. The new composition measured 0.410 codes or less; opaque pixels matched exactly at 3X, 5X and 6X. This is a synthetic HDR test, not proof that every gameplay artifact is fixed. Two fenced R8 coverage images add about 15.8 MiB at 4K; existing colour images are reused. Failed GPU retirement retains the resources rather than freeing memory still in use.

## XeFG

The pinned 1.3.1.78 runtime has configurable generated-frame storage. Verified in-memory changes now permit five generated frames, for 6X total. Runtime headers and original bytes are checked before patching; on-disk runtime files remain unchanged and executable bytes are restored on teardown. The native scheduler and fallback pacing bounds now cover 5X/6X as well as 3X/4X.

This is an experimental addon unlock, beyond Intel's documented four-frame output. Native-output tests must verify actual intermediate image content and temporal order, not merely the SDK's FPS count. Installation requires these tests and six successful patch/restore/unload cycles, including refusal to overwrite a foreign hook.

## Output cap and VRR

`Max output FPS` limits total real plus generated output. Zero means unlimited. The simulation gate uses the current active multiplier before input sampling; unlocked XeFG and Enabler also apply per-output spacing so limiting the source rate does not produce generated-frame bursts. Dynamic MFG's target is bounded by the selected cap. GPU stalls may still produce lower FPS; the cap is not a minimum performance guarantee.

`Auto VRR limit` reads the monitor containing the game window and computes `floor(10000 / (1000 / refresh_hz + 0.3)) / 10`, using OptiScaler's 0.3 ms margin with conservative decimal rounding. At 144 Hz this is 138.0 FPS. It enables `VRR presentation`, which selects unsynchronised presentation on a compatible windowed/borderless flip chain. The cap is a saved fixed value; recalculate after changing monitor or refresh rate. Existing settings are preserved on installation; the new cap defaults to unlimited.

The private swapchain's own capabilities and fullscreen state determine tearing flags for every provider. Exclusive fullscreen and incompatible chains do not receive those flags. Driver/display VRR still must be enabled externally. Windows tearing support and evenly spaced Present calls do not establish active G-SYNC/FreeSync, monitor scanout timing, or low-framerate compensation. Full gameplay/monitor validation remains pending.

The 6X XeFG cap test initially averaged about 89 FPS at a 90 FPS limit but had bursty 6.9 ms median and 39.6 ms 95th-percentile spacing. Extending scheduler bounds helped, but broader testing exposed sensitivity to Windows timer granularity. The final cap uses a cancellable high-resolution timer and one common native-output gate; Intel's GPU fence bookkeeping remains active while its additional timed wait is removed only while capped. A focused final 6X run measured 89.6 FPS with intervals between 11.10 and 11.69 ms. These are native Present submissions, not scanout measurements. Validation rejects significant bunching and excessive spacing variation, not just excess average FPS.

## Validation and sources

`tools/test-enabler.ps1` schema 9 requires the new opaque/translucent UI test alongside existing SDR/HDR, NR, cadence, content, queue, timeout and teardown checks. `tools/test-fg-limits.ps1` checks XeFG 2X/4X/5X/6X, ordinary FSR 2X, Enabler 2X/6X output limits, plus XeFG 5X/6X content and hook lifecycle. Installer receipts bind the actual tested binaries and runtime hashes. Existing native DLSS startup, ReShade guides, previews, HDR, NR, provider transitions and rollback checks remain required.

Primary references: [Microsoft VRR requirements](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/variable-refresh-rate-displays), [Intel XeFG developer guide](https://github.com/intel/xess/blob/main/doc/xess_fg_developer_guide_english.md), [Intel XeLL developer guide](https://github.com/intel/xess/blob/main/doc/xell_developer_guide_english.md). The locally supplied OptiScaler `menu/menu_common.cpp` supplies the Auto VRR headroom formula; the pinned Intel binary was inspected with the user's Ghidra installation.

## Final validation and deployment

All 26 automated suites passed, including output-limit cancellation/re-enable checks. Final hardware validation passed for XeFG 5X/6X intermediate images and order, capped 6X order, all seven output-cap cases, XeFG 6X PQ HDR with two-pass NR, resize recovery, exact patch restoration, Enabler schema-9 UI/content/cadence/startup/timeout checks, native DLSS startup, 4K guides/RTGI ratio changes, HDR/NR/ReShade provider transitions, preview DLSS, preview effects/depth, Ada gates and installation rollback. A test initially demanded 6X while explicitly disabling the XeFG unlock; the harness was corrected to request 2X in native mode and 6X when unlocked, then the affected checks were repeated. No production change was needed for that test setup error.

Deployed 0.4.42 with addon SHA-256 `A601FA5481CCBEA0795B59F375CFF8B5BEF6546E56B8C1EF386692AE0351D6A1`. Backup: `deployments/20261101-040216-061`. All 46 installed files verified; all 52 existing shaders and the existing config/presets were preserved. The cap defaults to unlimited. No game process was launched and no commit or push was made. Gameplay quality and active monitor VRR still require the user's combined test.
