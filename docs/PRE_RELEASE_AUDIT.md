# Pre-release audit: 0.4.33

Baseline: the user accepted 0.4.32 in gameplay, including ordinary depth effects inside character previews and no observed HDR bleed-through. This audit preserves that rendering, the current PreSR algorithm, shader files and saved settings. Version 1.0.0 is not published by this change.

## Repairs

| Area | Finding and change | Verification |
| --- | --- | --- |
| Preview effects | Global effects-off still prepared and retained private colour/depth/motion storage. Skip preparation while inactive and release storage after GPU completion; retain a failed-runtime latch to avoid recurring allocations. | Real ReShade churn probe reproduced retained storage before the fix; verifies retirement, context restoration, REST isolation and surrounding HUD pixels afterwards. |
| Preview memory admission | Fixed allocation estimates underestimated large supported views. Budget from dimensions and actual formats, preserving existing minimum headroom; avoid unsigned overflow in available-budget comparisons. | Ordinary and maximum-size budget boundaries plus existing preview allocation/retirement tests. SDK-internal allocations remain outside this estimate. |
| NGX shutdown | Concurrent shutdown could overtake unlocked preview cleanup and shut down its device. Reject competing calls nonblockingly until cleanup finishes; preserve retry and idempotent shutdown. | Controlled two-thread regression failed before and passed after; existing foreign-device/reinitialization cases retained. |
| Screenshots | An invalid destination could occupy the request slot and prevent the next valid capture. Validate before committing a request; contain filesystem errors and shutdown worker exceptions. | Invalid long path followed by valid capture failed before and passed after. |
| Runtime paths | Narrow Windows path conversion could corrupt non-ASCII private runtime paths. Pass UTF-8 explicitly at ReShade's UTF-8 API boundary. Remove only owned runtime configuration/preset files after destruction. | Real preview fixture and installed RTGI preset run under non-ASCII paths; assert owned files are removed. |
| Installation | A later replacement failure left earlier files updated. Stage and hash-check each replacement, atomically replace it, track originals once and roll back on failure. | Locked-target failure, earlier-file restoration, new-file removal, path containment and orphan-stage checks. Rollback reports explicit errors if files remain inaccessible. |
| Exit callback | A stopping or unsupported device could still enter filesystem/effect observation. Apply stop/device/re-entry gates before optional observation. | Existing addon/HDR/ReShade startup and shutdown probes. |

## Review scope

Reviewed settings normalization and saves, native DLSS/NR ownership, preview and interop retirement, FG handoffs, HDR output/composition, screenshot capture, hook draining, NGX lifecycle, runtime verification, RTGI/depth observation, diagnostics and installation. ReShade metadata buffers already use size-aware template overloads; no change was needed there. GPU-timeout and device-loss paths intentionally preserve owners when completion cannot be established: blindly freeing those resources would risk use-after-free. This is a focused source review and regression pass, not proof that every failure mode is eliminated.

## Validation

The full build passed all 26 CTest suites. Hardware checks cover native SR startup, NR with ReShade, SDR/PQ10/scRGB16 output switching, Enabler startup, native guides/automatic RTGI scale at 4K, main/preview HDR history isolation with a negative control, repeated private-effect toggles, ordinary AO/IL depth, and Ada runtime gates. Final hardware/deployment results are recorded locally in `build/repair-0433-validation.log` and `build/repair-0433-deployment.json`.

All listed checks and the installer preflight passed on 2026-10-31 against the final 0.4.33 binary (SHA256 `66FD7D2AF4DE9C22E3DFC0523802369C23FF8AA36E52127A03C6FF44C2B44593`). Main-scene HDR temporal output was identical with preview creation/reopening; the deliberately mismatched SDR preview reproduced the prior corruption. Both real ReShade cases passed 24 two-view toggle cycles, Unicode path initialization and failed-initialization storage release. The installed Glamayre test changed 57,062 AO pixels and 26,117 IL pixels by more than one code, with alpha unchanged.

Local hardware is RTX 5070 Ti. Controlled checks do not establish gameplay stability or performance on every GPU, nor actual RTX 20/30/40 acceptance. No FPS or total-VRAM improvement is claimed without measurement. User-owned NVIDIA runtimes, DLSS Enabler, purchased iMMERSE shaders and captured game depth are not redistributed. Preview-depth validation accepts `-DepthCapture` for an equivalent local capture; its default and installed preset paths are development-machine fixtures.

## Release check

One combined game session should exercise previews, effects toggles, normal HDR/NR/FG use and exit. Preserve the accepted 0.4.32 rollback until that session passes. Keep v1.0.0 unpublished until final acceptance; the source checkout can then be committed and pushed with the intended release metadata.
