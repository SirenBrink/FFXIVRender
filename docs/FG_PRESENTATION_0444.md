# 0.4.44: XeFG 6X presentation and DLSS-G

## Changes

XeFG 6X keeps all five distinct generated images and their original temporal fractions. Its verified 1.3.1.78 runtime normally dispatches them as one image followed by four. At 4K, the second batch can take longer than the next display interval. Evenly spaced CPU Present calls concealed this: correlated Windows display events showed the first generated image held for roughly 10 ms, followed by a roughly 4 ms image under a 138 FPS cap.

When the output cap controls the presentation interval, the addon changes only the two verified 6X dispatch calls to generate two images followed by three. Uncapped and producer-throughput-controlled output retain the original split. An already-started balanced pair always finishes consistently if the policy changes. The addon transitions the additional first-batch output to UAV and back to COMMON so Intel's original second-batch barriers remain correct. Presentation, SDK fences, output resources, interpolation fractions and frame order remain unchanged. No new GPU allocations or blocking waits are added. Other multipliers retain their original dispatches. Runtime identity, hook bytes and both call sites are checked before installing the hook, and teardown restores only addon-owned bytes.

DLSS-G now receives the selected output cap through Reflex. The addon source limiter yields while DLSS-G is actually active, avoiding two independent timing controllers; inactive/warmup frames retain the fallback limiter. Camera reprojection resets to identity when temporal history resets. In HDR, the existing game UI transmittance mask is converted into a full-output R8 opacity mask and tagged as Streamline UIAlpha with UI recomposition enabled. This reduces reliance on color differences for identifying UI. The optional tag is cleared when unavailable and follows the existing fenced input lifetime.

Preview effect runtimes now own separate temporary shader caches. Two validation runs hit concurrent shader compilation failures with the shared ReShade cache; the supplied ReShade source reads and rewrites those files with shared access. Private caches avoid cross-runtime partial-file reads and retire with each view, without changing any user shader or preset. This requires cold shader compilation for each newly created private view; ReShade compiles asynchronously, but effects may take longer to appear after reopening a view. The preview and 4K guide fixtures also now stage a single candidate shader tree instead of simultaneously discovering identical source and installed copies, which collided within one runtime.

## Measurement and limits

The comparison uses a standalone 4K foreground renderer, a 28 ms synthetic producer GPU period, 600 real frames, and a 138 FPS output cap. PresentMon display events are correlated with addon output phases. These are synthetic display measurements, not gameplay acceptance or proof of monitor VRR engagement. Approximately 23 source FPS at 6X is expected under this output cap.

Extra GPU waits and deferring the first image to the worker were rejected because throughput fell substantially. Preparing all generated images in one batch also worsened displayed spacing. None of those experiments is included.

A hidden-window load-transition check failed on both the candidate and the unchanged prior build; the prior build passed the foreground control. Performance/adaptation checks now use foreground windows and cover both capped and uncapped load transitions. Hidden lifecycle and image-content checks remain separate from performance claims.

DLSS-G's hardware scheduler can batch CPU Presents. Submission intervals alone cannot establish its displayed cadence, so the sequence probe retains the total output cap check but does not apply XeFG's CPU spacing gate to DLSS-G. Explicit foreground tests now fail if frame generation is inactive or the window loses focus while rendering. Focus is checked before provider shutdown, which can change window state. The test also pumps Windows messages to remain responsive. Earlier captures with composed-mode transitions or late shutdown focus failures are excluded from the final comparison.

## Validation

Final validation and deployment results are recorded below. Existing game settings, shaders and presets are preserved. Gameplay smoothness and ghosting remain for the user's combined test.


## Final validation and deployment

All 26 automated suites passed. Final hardware acceptance passed for foreground XeFG cadence at 2X/4X/5X/6X, capped and uncapped load transitions, factor changes, genuine intermediate image order, fast motion, output limits, exact hook restoration and foreign-hook refusal. The balanced dispatch was exercised with two-pass NR/HDR and resize under D3D12 validation. DLSS-G passed HDR UI recomposition, resize/focus recovery, resource retirement and a steady 6X cap check.

The final build also passed 4K guides/RTGI scaling; NR/HDR/ReShade controls and provider switching; existing FSR/Enabler content, cadence, composition, timeout and startup gates; native game DLSS startup; preview DLSS/effects/depth; Ada gates; and installer rollback/preflight. These controlled results still require the combined gameplay test.

### Final binary display capture

| XeFG 6X | Displayed samples | Mean | Median | 95th percentile | 99th percentile | FPS |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 0.4.43 | 3458 | 7.303 ms | 7.264 ms | 10.409 ms | 10.596 ms | 136.93 |
| 0.4.44, cap-controlled 2+3 | 3458 | 7.303 ms | 7.291 ms | 8.365 ms | 9.591 ms | 136.93 |

Installed addon SHA-256: `B6CE9DA8B8B92DBB3E9783F13B82EB328588543B8487279264E89A1A2560ED3A`. Backup: `C:\Games\FF14\XIVRender\deployments\20261102-021500-447`. All 46 installed files were hash-verified. All 52 protected shader files and the existing presets/settings were preserved, including XeFG 6X, the 138 FPS cap and VRR presentation. FFXIV was not launched. No commit or push was made.
