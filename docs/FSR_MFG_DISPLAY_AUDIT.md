# FSR MFG display and queue audit (0.4.38)

Historical audit: 0.4.39 reverts the high-priority queue and waitable creation flag after a startup crash. It keeps the two-group queue and early backpressure. See [the startup repair](FSR_STARTUP_0439.md) for evidence and remaining uncertainty; the results below describe the original variants tested.

The user's FSR 4X versus DLSS-G 4X smoothness complaint remains unresolved. The Dynamic UI correction was separate. This candidate addresses measured queue latency and adds stronger acceptance checks; it does not claim equivalent interpolation quality.

## Changes

- Two output groups instead of three. One can be displayed while the next is produced. At 3840x2160 RGBA8/RGB10 this removes four output textures, approximately 126.6 MiB of pixel storage (actual allocation accounting can differ).
- Apply queue backpressure through the simulation-start sleep path before input sampling. The existing producer-side availability check remains authoritative and fences still protect every resource. Stop cancels the early wait; it is also bounded.
- Request high priority only for the short display queue when the adapter advertises support. Fall back to normal if unsupported or creation fails. Production remains normal priority.
- Use the waitable swapchain creation flag used by AMD's presentation implementation. Preserve actual private-chain flags across resize. The game's carrier does not inherit this flag.
- Extend the moving-bar fixture from 2 to 12 output pixels per real frame, and check edge sharpness/area as well as phase and distinctness. Crossfaded images can pass centroid-only tests.
- Extend the GPU-backpressure cadence gate to reject excessive frame age and verify that early waiting was exercised.

AMD's implementation explicitly uses a high-priority presentation queue and retains the waitable flag for fence behavior: [FidelityFX SDK swapchain source](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/main/Kits/FidelityFX/framegeneration/fsr3/dx12/FrameInterpolationSwapchainDX12.cpp). These choices are independently documented integration improvements, not proof of a gameplay fix.

## Evidence

Intel PresentMon 2.6.0 was downloaded from its official GitHub release. SHA-256: `B2A706BC6AD475749E3B7E3409263AA1E6906D45BDCF993F6DBC0F660188F1AF`; Authenticode signature verified as Intel Corporation. CSV rows were matched by QPC to the addon's `enabler.display_begin` events. See [PresentMon console documentation](https://github.com/GameTechDev/PresentMon/blob/main/README-ConsoleApplication.md) for displayed/dropped-frame semantics.

The 4K standalone test uses GPU backpressure with a roughly 28.6 ms source period and fixed 2X, 3X and 4X phases. For the selected steady 4X range, 604 output presentations were tracked in each run. Windows reported all 604 displayed, with no dropped frames, in hardware-composed independent flip mode.

| Variant | Median prepare-to-first-Present | Median displayed interval | 95th percentile displayed interval |
| --- | ---: | ---: | ---: |
| 0.4.37 baseline | 89.72 ms | 7.178 ms | 8.629 ms |
| Priority queue + waitable flag + two groups | 61.52 ms | 7.175 ms | 8.592 ms |
| Above + early input backpressure | 35.34 ms | 7.152 ms | 8.439 ms |

This is a material reduction in frame age, not a demonstrated material improvement in display-interval uniformity. It is not an input-to-photon measurement. The timer starts at the transport's pre-submit `frame` event and ends at its first `Present` call. PresentMon separately verifies display delivery.

The swapchain-only and priority-only comparisons did not demonstrate a consistent timing improvement; do not attribute the measured frame-age reduction to those changes. The early-input run's 2X phase initially switched between composed and independent flip and recorded two dropped frames; its 3X and 4X phases used independent flip throughout. A DLSS-G reference attempt stayed at 1X because its window lacked foreground activation. That run is **not** a valid DLSS-G interpolation comparison.

The 12-pixel moving-bar readbacks show sharp, distinct, correctly ordered 3X/4X phases, including after resize. They cover simple translation, not disocclusion, HUD composition or complex gameplay. Ghidra inspection of the supplied 4.9.0 runtime confirms one-based `MultiFrameIndex` bounded by `MultiFrameCount`, and phase `index/(count+1)`; the current caller follows that contract. No proprietary runtime bytes were changed for this candidate.

Local evidence (not shipped):

- `build/fsr-baseline-display.csv`, `fsr-flags-display.csv`, `fsr-priority-display.csv`, `fsr-two-display.csv`, `fsr-input-display.csv`.
- Baseline recording `build/fg-benchmark/fg-20261101-071215-557-32964.jsonl`.
- Two-group recording `build/fg-benchmark/fg-20261101-071833-338-1596.jsonl`.
- Early-input recording `build/fg-benchmark/fg-20261101-072122-606-36972.jsonl`.
- `build/enabler-motion-12px.log`, `build/analyze-display.py` and bounded trace scripts.
- Candidate build and compatibility evidence: `build/repair-0438-build.log`, `build/repair-0438-validation.log` and the individual receipts it produces. Consult their actual results; this document does not manufacture acceptance.

## Gameplay acceptance

Use one session to compare manual FSR 2X/3X/4X against DLSS-G with the same scene, camera movement and quality settings. Dynamic remains separately available. Report smoothness and camera response separately. A higher FPS counter, distinct images, or passing hardware checks alone must not mark the original complaint fixed.

## Final candidate validation and local deployment

0.4.38 passed all 26 automated tests and every hardware/integration gate on the first final-build run: native guides/RTGI at 4K, NR/ReShade, HDR, provider/output switching, Enabler cadence/queue age/sharp intermediate pixels/SDR/PQ/NR, ReShade/REST, native SR startup, real NVIDIA preview SR, preview effects/depth, Ada gates, installer rollback and preflight. The final GPU-debug cadence test measured 4X within-group/boundary medians of 7.796/7.810 ms and median preparation-to-first-Present age of 38.604 ms, with a 31.197 ms source period. This is a separate heavier debug workload from the PresentMon comparison above.

Locally deployed addon SHA-256: `31ADC1DE1750E813C5B4CDDFE2B0B94F2FB4AF7BD4993C79882530448BE97FF7`. Backup: `deployments/20261101-013220-554`. All 46 installation files were hash-verified and all 52 existing shader files remained unchanged. The configuration is byte-identical to staged 0.4.37: manual FSR MFG 2X, Dynamic off, with the other settings preserved. Source is staged in the publish checkout; no commit, push or release was performed. Gameplay acceptance remains pending.
