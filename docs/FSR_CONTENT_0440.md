> Gameplay update: the user accepted 0.4.40 as a tremendous improvement. Residual moving-character/object ghosting is tracked in [0.4.41](FSR_QUALITY_0441.md).

# FSR composed-image investigation: 0.4.40

The user reports 3X/4X can look less smooth than 2X. The 0.4.39 recording has regular presentation intervals (4X median inside/boundary 7.147/7.161 ms), no Enabler wait/failure events, and normal teardown. These events do not establish useful motion in the displayed images. The original moving-bar regression supplied matching scene and final colour and missed the production composition case.

## Failing-before, passing-after evidence

A five-percent colour offset between HUDless and finished SDR images causes the pinned Enabler runtime to return repeated scene positions at every phase. A second fixture exercises the production HDR reference, an in-engine colour offset after DLSS, ReShade colour changes, REST capture, a stationary UI rectangle, native UI coverage, and resize. It reproduces the failure on the 0.4.39 library.

| 4X sample | Generated 1 | Generated 2 | Generated 3 | Real |
| --- | ---: | ---: | ---: | ---: |
| Original HDR composition | 916.5 | 916.5 | 916.5 | 916.5 |
| Matched HDR composition | 907.5 | 910.5 | 913.5 | 916.5 |

Positions are pixel centroids from GPU readback, with twelve pixels of source motion per real frame. The repaired outputs preserve the stationary UI samples exactly. These are controlled fixtures, not captured gameplay pixels.

The old outputs were byte-identical across each entire frame group, not merely equal in centroid: sample 45's four SHA-256 prefixes are all `5e3a43b244f429a5` (samples 25 and 85 likewise match within their groups). The regression therefore reproduces actual repeated output images while the provider reports a higher multiplier.

## Cause and change

AMD documents `HUDLessColor` as the input used to extract/detect UI from the finished backbuffer: [FSR Frame Generation API, UI composition](https://gpuopen.com/manuals/fsr_sdk/techniques/frame-interpolation-api/#ui-composition). The failure and recovery described here were independently measured against the user's pinned Enabler runtime.

The real HDR frame reconstructs scene lighting using the native DLSS SDR reference, preserving later game post-processing. The old HUDless reconstruction used the pre-ReShade image as that reference. This could cancel scene-wide post-processing in the HUDless image. Enabler's colour-difference UI composition then treated that scene difference as UI and substituted current real-frame pixels for interpolated motion. Higher multipliers can therefore report more presentations without smoother motion; their extra work can also reduce the real-frame rate.

The Enabler HDR/REST path now uses the same HDR renderer, native scene/reference pair and colour transforms as real-frame presentation, with the matching REST pre/post-effect pair and UI coverage excluded. Without REST, native UI transmittance identifies untouched scene pixels; those HUDless pixels are matched exactly to the finished HDR image while retaining the clean reconstruction under UI. The fallback uses existing resources and one GPU pass, with no new full-size retained images. If neither a matching REST capture nor native UI coverage exists, the earlier reconstruction remains the fallback; diagnostics and gameplay investigation must not assume that case is fixed.

Other providers and pacing are unchanged. No proprietary runtime or existing ReShade shader is modified. HDR real-frame output, native DLSS, NR and preview processing retain their existing behavior.

## Validation

The installer requires schema 7 Enabler evidence, adding composed-image motion and stationary-UI checks for SDR/REST, HDR/REST and HDR/native-UI fallback. Ordinary sharp-edge, phase, cadence, retirement and startup checks remain. The new fixture validates after resize as well. `enabler.colour_route` records route changes: 0 legacy reconstruction, 1 SDR REST, 2 matched HDR REST, 3 native UI alignment.

Local baseline evidence: `build/content-offset-probe.log`, `build/content-baseline-0439/`, `build/content-baseline-0439-result.log`, and `build/composition-baseline-pq.log`. Repaired evidence: `build/content-repair-pq-result.log` and `build/content-no-rest-pq-result.log`. The latest game recording and logs are preserved under `diagnostics/fsr-content-0439/`. Final build/deployment and gameplay acceptance are recorded separately.

## Final build and local deployment

All 26 automated tests passed. All hardware/integration/installer gates passed: native guides/RTGI at 4K, NR/ReShade, HDR, output switching, Enabler spacing/queue/phase/sharpness/startup/retirement, the three composed-content cases, Enabler/ReShade/REST, native DLSS contract, real preview DLSS, preview effects/depth, Ada capability gates, rollback and preflight. Final content readbacks and results are retained separately in `build/enabler-content-sdr-rest`, `build/enabler-content-pq-rest`, `build/enabler-content-pq-native-ui` and their adjacent JSON receipts. The plain moving-bar evidence is retained in `build/enabler-pixels-sharp`. The final log is `build/repair-0440-validation.log`.

Locally deployed 0.4.40 addon SHA256: `64EA5A705F5955110146B38E288F58FD25750B79B966E173F3FC98B66CDF60EE`. All 46 installed files verified, all 52 shader files unchanged, configuration byte-identical. Previous build backup: `deployments/20261101-022440-305`. Receipt: `build/repair-0440-deployment.json`. No game launch, commit, push or release was performed. In-game smoothness remains pending the user's combined run.
