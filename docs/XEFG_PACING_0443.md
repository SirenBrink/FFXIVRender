# XeFG GPU cadence and presentation, 0.4.43

The user reports that XeFG still needs tighter presentation after the 5X/6X unlock. Investigation follows the FSR work: measure the actual producer, inspect every native output phase, verify interpolated content and order, and test under GPU backpressure rather than relying on reported FPS or CPU sleeps.

## Finding and repair

The pinned Intel runtime presents the first interpolated image on the application thread, intermediate images on its worker, and the real image at the end of the group. Earlier scheduler gap statistics covered only intermediate callbacks. Those numbers cannot describe the whole native output sequence. New diagnostics record all native Present entries and returns with a phase label; the old statistics are explicitly labeled as partial.

A 60 ms producer GPU delay reproduced bursty output on 0.4.42. Repeating the comparison with the display confirmed active, at 6X with a 138 FPS cap, native submission intervals had a 7.26 ms median, 24.30 ms 95th percentile, and 25.77 ms maximum. Average output alone hid the uneven spacing. The awake baseline is `build/xe-awake-0442-baseline.log`; it completed 180 source frames and 1,070 native Presents without failed Presents, but failed the spacing gate as expected. Earlier baseline logs are `build/xe-gpu60-baseline-138.log` and `build/xe-gpu60-baseline-unlimited.log`.

The XeFG backend now samples completed producer GPU timestamps using a four-slot query/readback ring and its own retirement fence. It never waits on the CPU for a timestamp or reuses an unfinished slot. Missed slots and history/factor changes reset the estimate without freeing outstanding GPU resources. A three-sample median rejects single hitches while following load changes. The common native output clock uses the larger of the configured cap interval and the measured source interval divided by the multiplier, with 6% scheduling headroom. That headroom prevents presentation overhead feeding back as a progressively slower source rate. Adaptive updates preserve the preceding Present deadline rather than allowing an extra immediate frame.

Intel's scheduler and GPU fence bookkeeping remain active; its additional timed sleep is bypassed while the common output clock owns spacing. This applies to uncapped unlocked XeFG as well as capped output. Stopping the backend cancels the output wait. Unsupported/unmodified XeFG keeps its native behavior. Existing HDR, HUD isolation, guides, presets and shaders are preserved.

Further capped testing exposed a second problem: the helper's native frame-latency wait occurs after the former pacing point and can erase its spacing. The wait is retained, and pacing now runs after it through an exact-call-site-filtered import hook in the verified Intel module. The hook preserves every other wait and its result; uninstall restores the original import atomically and refuses foreign modifications. Native phase telemetry distinguishes readiness waits from time inside Present.

The actual generated-output swapchain retained a three-frame latency budget, independent of the public proxy's control. An experiment expanded it to two complete groups and reduced a fifth-output wait at 6X while the display was inactive. After the user woke the display, both variants passed: the original queue averaged 96.75 FPS with a 13.49 ms 95th-percentile interval, versus 97.33 FPS and 13.40 ms for the expanded queue. That difference does not justify increasing queue allowance. The original queue capacity is retained; the experiment is saved separately in `build/experiments-0443`. Gates reject excessive throughput loss as well as poor spacing. Evidence: `build/xe-awake-original-queue.log` and `build/xe-awake-expanded-queue.log`.

## Validation contract

`tools/test-xefg-pacing.ps1` adds installation gates for GPU-limited 2X/4X/5X/6X, a 600-source-frame drift test, capped 6X, 6X-to-2X-to-6X transitions, changing producer load, and GPU-paced 5X/6X intermediate content/order. Spacing checks reject bunched frames, long group gaps and steady-run slowdown. Transition checks also account for time spent inside native DXGI Present: a hidden test window may block there near display refresh, so a 28 ms injected GPU delay does not guarantee 6/0.028 output FPS. The light-load 0.4.42 comparison averaged 8.32 ms between native submissions with gaps up to 20.90 ms; the candidate averaged 6.94 ms with a 7.56 ms 95th percentile.

The existing cap/content/lifecycle, native DLSS startup, NR/HDR/ReShade, guides, previews, provider transitions and installation rollback gates remain required. Receipts bind tested binaries and runtime hashes. Final validation/deployment results are recorded below when complete.

Validation previously stopped after the display became inactive and DLSS-G reinitialization failed (`slDLSSGSetOptions` unavailable). Early test runs did not record display state, so their numbers are provisional. The user woke the display; NVIDIA reported it enabled for the final comparison. The local validation runner checks NVIDIA display activity and temporarily prevents display sleep during the run, restoring ordinary power behavior afterward. Final receipts must be generated with the display awake and unlocked.

These measurements concern native Present submissions and generated image content, not monitor scanout timing, active VRR or subjective gameplay quality. The user will test the providers in one game session. No game process is launched by this validation.

An earlier 600-frame candidate run contained one 265 ms block inside the native DXGI Present call, followed by a short interval. Its cause is not established. The steady-spacing gate permits rare outliers and does not certify hitch-free output; the 95th-percentile result and near-unity first/last-quarter ratio describe steady pacing, not that isolated stall. Gameplay logs now include all native phases to distinguish recurring driver/Present stalls from the former group-spacing problem.

Primary reference: [Intel XeFG developer guide](https://github.com/intel/xess/blob/main/doc/xess_fg_developer_guide_english.md). Runtime phase ordering was checked in the locally installed, pinned 1.3.1.78 binary using Ghidra; investigation files are in `research/xefg-0442/present.c`.

## Final validation and deployment

All 26 automated suites passed. Final hardware checks passed for 4K guides and RTGI scaling; NR/HDR/ReShade controls, resource retirement and provider changes; native DLSS startup; preview DLSS/effects/depth; Ada gates; installation rollback; existing FSR/Enabler content/cadence/UI/startup/timeout gates; and XeFG output limits, hook restoration, GPU-paced image order, load/factor transitions, two-pass NR with HDR, and resize.

| XeFG case | Native interval median | Native interval 95th percentile |
| --- | ---: | ---: |
| 2X GPU-limited | 29.86 ms | 32.86 ms |
| 4X GPU-limited | 14.35 ms | 18.23 ms |
| 5X GPU-limited | 11.49 ms | 15.18 ms |
| 6X GPU-limited, 600 real frames | 9.59 ms | 13.03 ms |
| 6X GPU-limited, cap 138 | 9.58 ms | 13.07 ms |

Installed addon SHA-256: `61CF9A6ADDEA2371B828513249C7F0B9E893EFD9F39434D25D0287227E602A61`. Backup: `C:\Games\FF14\XIVRender\deployments\20261101-132134-610`. All 46 installed files were hash-verified; all 52 existing shader files, presets and settings were preserved. The user's existing XeFG 6X, 138 FPS output limit and VRR presentation remain selected. No game process was launched and no commit or push was made. Gameplay smoothness and active monitor VRR remain pending.
