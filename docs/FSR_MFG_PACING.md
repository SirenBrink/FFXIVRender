> Current follow-up: [0.4.41 moving-object composition and runtime-advertised 5X/6X](FSR_QUALITY_0441.md). The 0.4.40 motion repair was accepted in gameplay.

# FSR MFG pacing investigation: 0.4.40

## 0.4.40: composed image content

Regular presentation spacing did not establish interpolated scene motion. A production HDR/post-processing regression produces byte-identical 3X/4X images on 0.4.39: mismatched HUDless colour is treated as UI. The repair matches HDR composition and preserves native UI coverage. Pacing is unchanged. See [the content investigation and regression evidence](FSR_CONTENT_0440.md).

## 0.4.39: startup recovery and resource ownership

After the 0.4.38 startup crash, the display worker now distinguishes a CPU timeout from actual device removal and never returns failed output groups for reuse. The high-priority queue and waitable swapchain flag are reverted; two output groups and early input backpressure remain. See [startup evidence and limits](FSR_STARTUP_0439.md). The measurements below are historical 0.4.38 results, not new 0.4.39 gameplay acceptance.

## 0.4.38: reduce frame age before input sampling

The Dynamic UI repair does not resolve the user's FSR 4X comparison. The next candidate reduces the output queue from three groups to two and applies backpressure before simulation/input sampling. In a controlled 4K test this reduced median pre-submit-to-first-Present age from 89.72 ms to 35.34 ms while Windows still reported all 604 measured 4X outputs displayed. It also removes approximately 126.6 MiB of output pixel storage at 4K. This is not an input-to-photon measurement or a gameplay smoothness acceptance result.

The presentation queue requests supported high priority with a fallback, and private swapchain flags now survive resize. Stronger tests reject old queue latency and crossfaded intermediate images. Full methodology, limitations and local evidence are in [FSR_MFG_DISPLAY_AUDIT.md](FSR_MFG_DISPLAY_AUDIT.md). In-game comparison with DLSS-G remains pending.

## 0.4.37: manual selections were hidden behind Dynamic mode

The user confirms 0.4.36 Enabler 2X now feels roughly identical with the unlock off/on, but reports no further smoothness at 3X/4X. Recording `fg-20261101-064234-271-15272.jsonl` and its rotation show even submissions at actual factors 2, 3 and 4 (approximately 11.61, 8.08 and 6.60 ms respectively). They also show Dynamic enabled throughout. The settings change at simulation frame 8639 selects 2X, yet all 367 groups through frame 9005 remain actual 4X. Selecting 4X at frame 9006 therefore does not change their output factor. Earlier automatic ramping did exercise actual 2X and 3X; this does not establish that every comparison was at 4X or that the remaining visual complaint is fully explained.

The UI incorrectly hid the Dynamic checkbox for every FSR mode even though the renderer supports and honors Dynamic for Enabler. The 0.4.37 overlay exposes Dynamic for FSR MFG, shows Automatic/Manual and the active factor, disables target-FPS editing in Manual mode, and makes explicit multiplier edits turn Dynamic off. Classic FSR remains limited to 2X. The 0.4.36 GPU pacing and interpolation implementation are unchanged.

The next local test starts at manual FSR MFG 2X, with Dynamic off, as authorized for a single combined run. Fixed-factor gameplay smoothness remains pending. The primary display currently reports 3840x2160 at 144 Hz; submission counts above that are not proof of more complete displayed frames.

Final 0.4.37 validation: all 26 automated tests and all hardware/installer gates passed on the first run, including fixed 2X/3X/4X spacing, distinct intermediate pixels, GPU-limited cadence, HDR/NR/ReShade, native SR startup, preview DLSS/effects/depth, Ada and rollback. Addon SHA256: `791A2C0EC82D30E33429A341365B4C3FD83BA9A0AB9C7CEAAE0E6DEB05D74DC0`. Evidence: `build/repair-0437-validation.log`. The staged settings comparison confirms only provider, fixed factor, MFG enable and Dynamic changed; see `build/repair-0437-settings-diff.json`. UI behavior and fixed-factor gameplay comparison remain for the user's next run.

## 0.4.36: measure GPU completion, including group boundaries

The user reports no improvement from 0.4.35 at 122-130 reported FPS. The new recording `fg-20261101-062107-931-38996.jsonl` shows the missing case: Enabler's 4X within-group median interval is 3.427 ms, but the median group-boundary gap is 15.826 ms. At 2X these are 7.376 and 17.838 ms. Native source intervals around 27-30 ms are reduced to roughly 14 ms by subtracting the previous CPU output-ring wait. That wait is part of this GPU-limited workload's sustainable cadence; removing it compresses each group and leaves an empty interval before the next ready group. The accurate timer faithfully follows the wrong period. Earlier tests checked spacing against that estimate within groups and missed the boundary gap.

The repair records one D3D12 completion timestamp per producer group, resolves it to readback storage, and reads it only after that group's production fence completes. Timestamp intervals use the producer queue's frequency. The presentation worker filters those intervals and distributes the generated/real sequence across that period; CPU capture timing and ring-wait subtraction no longer determine Enabler spacing. Each timestamp slot follows its output group's existing reuse fence. Setup/reset intervals are excluded, normal GPU retirement remains required at resize/shutdown, and interpolation order is unchanged.

The test-only `GpuCadenceGate` makes D3D11 frame work wait on a shared GPU fence released roughly every 28 ms, while the CPU can record ahead. A CPU sleep does not reproduce this condition. The same probe linked against 0.4.35 fails the new complete-group cadence validator; the repaired backend passes:

| Factor | Old inside/boundary median | Repaired inside/boundary median |
| --- | --- | --- |
| 2X | 10.623 / 20.797 ms | 15.559 / 15.579 ms |
| 3X | 6.817 / 17.321 ms | 10.485 / 10.490 ms |
| 4X | 4.522 / 17.529 ms | 7.815 / 7.838 ms |

The source period stays approximately 31 ms. This tests even spacing at similar throughput, not a higher FPS counter. The validator checks boundaries as well as within-group intervals and rejects missing GPU load or excessive throttling. Local evidence: `build/repair-0436-gated-before.log`, `build/repair-0436-gated-after.log`, and `build/repair-0436-cadence-{before,after}.json`. Final-build checks and gameplay acceptance are separate gates.

GPU timestamp handling follows Microsoft's [D3D12 timing contract](https://learn.microsoft.com/en-us/windows/win32/direct3d12/timing). AMD's [swapchain guidance](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/main/Kits/FidelityFX/docs/techniques/frame-interpolation-swap-chain.md) likewise derives pacing after interpolation completes. These tests measure CPU submissions, not physical scanout. No shader, native DLSS, NR/PreSR, preview, other FG-provider, SDK patch or user-setting changes are included.

Final checks: all 26 automated tests passed. The final GPU-backpressure run passed with D3D12 validation enabled; Enabler also passed distinct pixel interpolation, 194 within-group spacing intervals, queue isolation, nonblocking retirement, SDR/PQ/NR and ReShade/REST. A separate 900-frame probe linked against the final production libraries kept 4X inside/boundary medians at 7.78785/7.7889 ms. GPU completion medians in frames 100-200, 400-500 and 800-900 were 31.238, 31.066 and 31.042 ms: no progressive pacing slowdown in this run. This longer probe changes only the test frame limit, not the production implementation. Evidence: `build/repair-0436-long-cadence.json` and `build/repair-0436-long.log`.

Native SR startup, NVIDIA preview DLSS, preview effects, native guides/RTGI ratios, HDR/provider changes, Ada and transactional installation gates passed. The preview-depth test initially hit an isolated Glamayre permutation compilation failure (`build/preview-depth/run-20261101-013850-760`), then passed unchanged on repeat, including AO/IL pixel comparisons. This repeats the intermittent ReShade compilation issue seen in 0.4.35; it is unresolved and must not be described as repaired by these Enabler changes. Final logs are `build/repair-0436-validation.log` plus `build/repair-0436-validation-tail.log`. Gameplay smoothness remains pending user confirmation.

## 0.4.35 follow-up

The user confirms 0.4.34 is better, but classic FSR 2X is still smoother. The latest game recording (`fg-20261101-053537-362-38992.jsonl` plus its rotated predecessor) no longer shows the same repeated catch-up bursts. It does show about 0.287 ms average timer overshoot per generated interval at 4X and about 20.5 ms average CPU retirement wait in the Enabler path. These are different measurements; neither proves visible scanout timing or a recoverable FPS gain.

This candidate adds an eight-sample trimmed cadence average, excludes reset/setup intervals, and sleeps until the last 500 microseconds before using a precision wait. The presentation CPU thread uses above-normal priority; GPU queue priority remains normal. A redundant CPU wait for the interpolation queue is removed. Caller consumer fences still protect input reuse, output groups retain their production/presentation fences, and resize/shutdown still drain GPU work. The bounded output ring remains the backpressure limit. GPU dependencies remain, so this is not a claim that rendering and interpolation now overlap completely.

Focused evidence before the final build:

- A timer comparison measured average deadline overshoot of 0.169 ms for sleep-only and 0.0056 ms with the precision tail. This adds up to 0.5 ms of busy waiting per deadline; it is not a guaranteed result under every system load.
- The queue probe returns from after-present in 0.0002 ms while an unrelated producer fence remains stalled for 150 ms. It then retires and shuts down with D3D12 validation clean.
- A 4K PQ comparison reduced within-group p95 submission spacing from 8.587/5.765/4.588 ms to 7.809/5.337/3.947 ms at 2X/3X/4X. This short synthetic run is not a gameplay FPS benchmark. Both runs had zero sub-millisecond intervals in the selected steady window.
- Across all same-group intervals in those runs, mean lateness relative to each group's intended spacing fell from 0.303/0.282/0.252 ms to 0.0016/0.0007/0.0041 ms at 2X/3X/4X. These are CPU submission timestamps, not display scanout measurements.
- The first filtered prototype spread resize setup time into subsequent 4X groups. A reset-specific regression test and a repeated 4K resize run now cover that correction. The following normal frame relearns cadence without retaining setup samples.

The precision wait and cadence filtering follow the techniques described in AMD's [frame interpolation swapchain documentation](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/main/Kits/FidelityFX/docs/techniques/frame-interpolation-swap-chain.md). Interpolation order, SDK runtime and classic FSR/DLSS-G/XeFG rendering are unchanged. Actual gameplay smoothness remains unconfirmed.

Validation caveat: the first final-build preview-effects run (`build/preview-effects/run-20261101-005609-438`) logged one `XIVRender_Guides.fx` permutation compilation error without compiler details, despite completing its rendering/lifetime assertions. The strict log gate correctly rejected it. The unchanged repeat (`run-20261101-010002-242`) passed both fixture and installed-preset checks, including 24 two-view toggle cycles, with no ReShade errors. Root cause is unconfirmed. The harness loads both workspace and installed copies of the guide shader; shared ReShade cache writes are a possible factor, not an established diagnosis. No shader, preview implementation, cache setting or test gate was changed to obtain the passing result.

Final validation on 2026-11-01: all 26 automated tests and all required hardware/installer checks passed for addon SHA256 `FC5CBD02FFDE1914656941B4DD821935BA695977C2C8C7D50503E2FFB824E151`, with the preview retry caveat above. Enabler passed distinct pixel interpolation, 194 submission-spacing intervals, nonblocking retirement under a stalled producer queue, SDR/PQ/NR, and ReShade/REST integration. The final timer comparison measured 0.186 ms versus 0.0066 ms average overshoot. Native SR startup, real NVIDIA preview DLSS, preview effects/depth, HDR/provider switching, Ada and installer rollback/preflight gates passed. Logs: `build/repair-0435-validation.log`, `build/repair-0435-preview-recheck.log`, `build/repair-0435-validation-tail.log`, and `build/enabler-passed.json`. Gameplay acceptance remains pending.

## 0.4.34 investigation

The 0.4.33 game run reported Enabler 2X less smooth than classic FSR 2X, with no perceived improvement at 3X/4X despite higher FPS. This supersedes controlled startup results as the gameplay status: Enabler remains experimental.

The recording `fg-20261101-051014-338-37700.jsonl` and its rotated predecessor show 4X submissions with 15-19 ms gaps followed by intervals below 1 ms. This is CPU Present timing, not scanout measurement. Correct API counts do not prove evenly displayed motion. Existing moving-bar pixel checks show distinct intermediate positions in the intended generated-to-real order; no order reversal was demonstrated.

## Repairs

The old Enabler worker shared a D3D12 direct queue with production/interpolation. Subsequent producer work could queue between display copies; the worker then waited behind that work. Its absolute per-group deadlines caused overdue submissions to bunch together. Classic FSR uses a different provider presentation path.

The new worker owns a separate direct queue and creates its swapchain on that queue. Each group carries a producer completion fence value. Presentation waits for exactly that group before timing begins; the following group's producer work cannot form a FIFO dependency for these display copies. Each copy completes before its timed Present. Later deadlines follow the actual presentation call, avoiding catch-up bursts after delays. Output retirement still completes before a group is reused; shutdown and resize drain both queues. No SDK patches, frame-index changes, early-FG/NR reordering or changes to other providers are included.

## Evidence and limits

- `enabler_queue_probe` stalls unrelated producer work after a frame is ready and requires actual output retirement, not merely a successful Present call. The old implementation fails; the repair passes with the D3D12 debug layer.
- `validate_enabler_timing.py` checks submission intervals against the per-group target at 2X/3X/4X. The old 4K PQ benchmark fails (1.303 ms versus a 2.314 ms target); the repaired run passes 194 intervals. In the selected 4X steady window, 10 sub-millisecond intervals became zero. This short synthetic comparison is not a gameplay FPS benchmark.
- 4K two-pass NR+FG runs passed both before and after the change. Final-build pixel-order, SDR/PQ live switching, NR, ReShade/REST and native DLSS/preview checks remain deployment gates.
- Local evidence: `build/repair-0434-queue-before.log`, `build/repair-0434-queue-after.log`, `build/repair-0434-*-benchmark.log`, `build/repair-0434-*-timing-check.log`, and `build/repair-0434-validation.log`.

GPU contention, OS scheduling and display behavior can still affect pacing. Confirm the visual result in the user's next combined run before calling FSR 3X/4X gameplay-fixed. Enabler remains SDR/HDR10 only; scRGB still requires classic FSR 2X or another compatible provider.

Final validation on 2026-11-01: all 26 automated tests and the full hardware/installer-preflight sequence passed for 0.4.34, addon SHA256 `211C7F85A3CB0DD3FD0C4B44D44B4898520A00684EEECDCF9DB17DAFB7599F0A`. The final Enabler run passed distinct moving-bar interpolation, 194 paced intervals, queue isolation, live PQ, NR/PQ and installed ReShade/REST. Native SR startup, main/preview history isolation, preview effects/depth, HDR output switching and Ada gates also passed. These are controlled checks; gameplay confirmation remains pending.

Queue ownership and fence synchronization follow Microsoft's [D3D12 swapchain guidance](https://learn.microsoft.com/en-us/windows/win32/direct3d12/swap-chains) and [multi-engine synchronization model](https://learn.microsoft.com/en-us/windows/win32/direct3d12/user-mode-heap-synchronization).
