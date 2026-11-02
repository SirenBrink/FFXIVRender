## 0.4.45 - Optional logging

The bottom of the XIVRender window now has an **Enable logging** checkbox. It takes effect immediately; **Save settings** persists it as `[general] logging=true/false`. Logging remains enabled by default for existing installations. Disabling closes XIVRender.log, stops forwarding the main addon's messages to ReShade, drains and closes the detailed FG writer, and suppresses XIVRender timing trace events. Enabling resumes logging in a new uniquely named FG session while retaining previous logs. Other components retain their own logging policies.

Logging-only changes do not reconfigure rendering or reset DLSS/NR/FG. The build passes all 26 automated suites and the native DLSS startup contract. Focused checks cover persisted settings, disabled startup, live off/on under concurrent logging, file closure, session preservation, and the existing NGX logging callback contract. Full final-build hardware and gameplay acceptance remain pending.

## 0.4.44 - XeFG 6X and DLSS-G

When the output cap controls presentation spacing, XeFG 6X balances its interpolation work across two GPU batches so the remaining generated images can meet their display deadlines. The other XeFG multipliers retain their existing dispatches. DLSS-G uses the native Reflex output cap, receives an explicit HDR UI opacity mask, and clears its previous-camera transform on a temporal reset. Settings, presets and existing shaders are preserved. Gameplay validation remains pending; see FG_PRESENTATION_0444.md.

## 0.4.43 - XeFG GPU cadence

XeFG now measures completed producer GPU timestamps and applies one output clock to every native phase, including the first interpolated image and final real image. This addresses uneven spacing under GPU backpressure. Native fence dependencies and image order remain intact. New checks cover long runs, changing load and multiplier, output caps and generated image content. Gameplay and panel VRR remain unverified; see XEFG_PACING_0443.md.

## 0.4.42 - UI protection, XeFG 6X and VRR limits

The user accepted 0.4.41 moving-object quality and FSR 5X/6X. This candidate makes HUD isolation unconditional, composes native UI after FSR interpolation to protect opaque and translucent panels, extends the verified XeFG runtime and pacing to 5X/6X, and adds a maximum output FPS slider with an Auto VRR limit button. Controlled image and presentation tests are distinct from gameplay acceptance and active panel VRR. See FSR_UI_XEFG_VRR_0442.md.

## 0.4.41 - FSR moving objects and 5X/6X

The user accepted 0.4.40 as a tremendous improvement in FSR MFG motion. This candidate extends the native UI-coverage alignment to REST/HDR output, preventing small late world-colour differences from becoming false UI fragments on moving objects. A controlled object test fails contrast/area checks before the correction and passes afterward. Enabler now receives current-to-previous camera transforms; a separate object/camera test showed no measurable quality change from that correction alone. The installed runtime advertises five generated frames, so the addon now exposes 5X/6X, with output images allocated on demand and surplus retired images released after lowering the multiplier. Gameplay ghosting improvement and higher-factor smoothness remain pending. See FSR_QUALITY_0441.md.

## 0.4.40 - FSR image-content repair

The 0.4.39 run completed without the previous startup failure, but the user reports higher FSR multipliers look no smoother or worse. The missing regression is image content after post-processing: a mismatch between HUDless and finished scene colour causes Enabler to replace interpolated motion with the real frame. A production HDR/REST test reproduces repeated motion positions on the old build and correctly spaced 3X/4X positions after matching the HDR scene/reference/effects composition. A native UI-mask fallback aligns uncovered scene pixels when REST is unavailable. Other providers, frame pacing, shader files and settings are unchanged. Controlled motion and stationary-UI checks are now installation gates. Gameplay confirmation remains pending; see FSR_CONTENT_0440.md.

## 0.4.39 - FSR startup failure

The 0.4.38 game run exited with a device-removal error from the FSR display worker shortly after NR became active. Its timing matches the old three-second timeout, which could fabricate that error; the private device reason was not recorded. A healthy 3.5-second fence dependency reproduces the old fatal failure. The repaired worker checks the actual device status, allows bounded startup recovery, preserves timeout/error codes, and never releases failed output groups for reuse. The unproven high-priority queue and waitable swapchain changes are reverted; the two-group queue and early backpressure remain. New acceptance covers cold NR activation during FSR, recovery past the old deadline, and failed-resource ownership. The exact live GPU stall trigger is not established; startup and FSR smoothness remain subject to gameplay confirmation.

## 0.4.38 - FSR queue latency

FSR MFG now limits its output queue to two complete groups and waits for capacity before game simulation/input sampling, while retaining the protected producer-side wait. This reduces frame age and removes one group of large output textures. Its display queue requests supported high GPU priority with a normal-priority fallback. The private swapchain follows AMD's waitable creation flag, preserved across resize. Dynamic controls remain available. These are latency/presentation improvements, not a claim that FSR 4X matches DLSS-G 4X; gameplay smoothness remains unresolved pending the combined test.

## 0.4.37 - FSR multiplier controls

The user confirms Enabler 2X now feels roughly identical to classic FSR 2X. The latest recording also exposes a UI bug: Dynamic frame generation remained enabled after switching to FSR, but its checkbox was hidden there. Selecting 2X did not override automatic 4X, making the later multiplier comparison misleading. The FSR MFG page now exposes Dynamic controls, identifies Automatic/Manual mode and the active factor, and explicit slider changes switch to Manual. The 0.4.36 pacing implementation is unchanged. Fixed 3X/4X gameplay acceptance remains pending.

## 0.4.36 - GPU completion cadence

The user reports no gameplay improvement from 0.4.35. Its latest game recording shows compressed generated-frame groups followed by long gaps: the CPU cadence estimate subtracts queue waiting even though that time is part of actual GPU-limited production. Enabler now measures completion intervals with per-group GPU timestamps and paces the whole group from that interval. A GPU-backpressure regression reproduces the old uneven spacing and passes with the repair at essentially unchanged throughput. Gameplay acceptance remains pending; see [the investigation](FSR_MFG_PACING.md).

## 0.4.35 - FSR MFG cadence and retirement

The user confirmed partial improvement in 0.4.34, but classic FSR 2X remains smoother than Enabler 2X. Enabler now filters short-term cadence jitter, excludes reset/setup intervals, uses a bounded precision wait at presentation deadlines, and removes a redundant CPU wait for interpolation completion. GPU fences still protect input reuse, output groups, resize and shutdown. These changes target pacing, not interpolation order. Gameplay acceptance remains pending; see [the investigation](FSR_MFG_PACING.md).

## 0.4.34 - FSR MFG presentation pacing

The user reports Enabler 2X is less smooth than classic FSR 2X and 3X/4X add no perceived smoothness despite higher reported FPS. The recording shows long presentation gaps followed by sub-millisecond submissions. A dedicated presentation queue now waits only for its frame group, and deadlines follow actual submissions after copies complete. Queue-starvation and catch-up-burst regressions fail before and pass after. Interpolation order is unchanged. Gameplay acceptance remains pending; see [the investigation](FSR_MFG_PACING.md).

## 0.4.33 - pre-release reliability audit

The user accepted 0.4.32 in-game: preview shaders work and no bleed-through was observed. This candidate preserves that rendering and hardens preview resource retirement, concurrent NGX shutdown, screenshot error recovery, Unicode runtime paths and installation rollback. See [the audit](PRE_RELEASE_AUDIT.md) for evidence and remaining limits.

## 0.4.32 - preview AO/IL depth and faint HDR coverage

The user confirmed the 0.4.31 preview-toggle crash is resolved. Ordinary private preview effects now use a compact effect-space depth scale; iMMERSE and native guides retain their prior scale. The HDR compositor rejects one residual R8 mask code without changing native alpha or panel transparency above that threshold. Installed Glamayre AO/IL pixel checks and a failing-before/passing-after HDR residue regression cover the changes. Existing shader files and user presets/settings are preserved. Final gameplay appearance remains pending. See diagnostics/preview-depth-20261031/ANALYSIS.md.

## 0.4.31 update

The 0.4.30 preview-DLSS toggle crashed during private runtime retirement with a contemporaneous NVIDIA timeout. Deterministic tests found two unsafe cleanup cases: another renderer owned the immediate context, or cleanup re-entered a native SR/NR transaction on the same thread. Preview work now uses nonblocking shared ownership and an explicit native-work scope guard; disabled service also rejects preview re-entry. Completion queries remain mandatory and resources retire when safe. Real ReShade validation now requires rapid public-path toggle cycles and nested-retirement checks. The exact GPU timeout remains unproven in a controlled reproducer, so gameplay stability still needs confirmation.

Residual HDR coverage is now sampled after preview replacement, with the same bindings used by the visible draw. A test using the production replacement path reproduced the old alpha mismatch and passes after correcting the order. Existing transparency, shaders, presets, and PreSR code remain unchanged.

## 0.4.30 update

The user reports the repeated 0.4.29 stress run succeeded and main/preview DLSS now looks correct. The earlier GPU-timeout root cause remains unconfirmed; this is not a crash fix. The current repair adds the already-recognized native CharaView display shader to HDR UI coverage. Opaque preview draws now reject retained world highlights; the mask still follows native blending, viewport, and clipping. Portraits using ordinary UI shaders retain their existing coverage. No alpha is forced, and no shader files or settings are changed. The installed executable hash still matches the prior native accessor audit. The regression reproduces the missing coverage, tests translucent panels and portraits, and checks a sharp HDR background boundary against the production composition formula. Gameplay opacity confirmation is pending.

# Current feature status: 0.4.31

This replaces the historical migration checklist. Native DLSS, NR controls/multipass, HDR, ReShade depth, automatic RTGI scaling, REST scene isolation, DLSS-G/XeFG/FSR-FG, latency selection, dynamic factors, SM75/SM86 selection and Ada MFG unlocking are implemented. Bottleneck reuse, residual history and live DLSS-G presets are implemented. The user accepts the 0.4.25 PreSR flickering fix as resolved, including 16-bit HDR. Its rendering code is unchanged in 0.4.31. FSR 3X/4X through Enabler remains experimental and is not represented as gameplay-fixed.

## Prior changes retained

- The user confirmed that 0.4.28 did not resolve preview-triggered main-scene flicker. Matching the actual HDR preset-L main contract reproduced a mean pixel difference of 1.89229 (maximum 3.12109) after SDR preview creation. Matching only the preview HDR flag eliminated the mismatch; model matching or disabling automatic exposure alone did not. Preview features now inherit the effective main NGX HDR flag, recreating safely when it changes. New addon-owned passes decode the native SDR preview into FP16 for HDR DLSS and encode back to SDR before effects/UI; existing shaders are unchanged. Final hardware tests require both matching-mode equality and a failing forced-SDR negative control. This establishes the controlled regression, not gameplay acceptance.
- Preview controls are now visible beside main DLSS: an independent enable switch and a 1-4 maximum instance limit, excluding the main scene. A runtime resource test covers lowering three instances to one and then disabling previews. The legacy `preview.nr_instance_limit` INI key remains compatible; preview NR remains excluded.

- Main/preview state isolation: private rendering bypasses both sampler substitution and logical sampler reads; physical variants rebound by context restoration retain their original logical identities. Preview feature replacement and retirement use a saved native context state, including private ReShade cleanup. A new WARP state-swap regression failed before the repair and passes now. Real ReShade/REST tests cover pixel/compute sampler identity during creation, rendering, preset rebuild, disable and retirement. Real NVIDIA main-feature temporal output is compared with and without repeated preview create/evaluate/close/reopen. Main-scene gameplay appearance still needs confirmation.

- Preview crash repair: REST callbacks are isolated from addon-owned runtimes while the main scene's REST callbacks remain active. The original test accidentally unloaded REST; it now retains a real main swapchain and asserts callback isolation throughout preview lifetime. See [crash analysis](PREVIEW_CRASH_20261030.md).

- PreSR history: large coherent HDR edit fluctuations no longer force stationary, depth/luminance-validated history into the current raster phase's narrow spatial range. Moving surfaces retain neighborhood clipping. Native scene pixels are not blurred. Cut/disocclusion/light-change checks and reset behavior remain. A stationary HDR gain regression failed before the change; final variation is approximately 3.29 versus 40.6 without history. These controlled results are not gameplay acceptance.
- HDR screenshots: follows ReShade's configured screenshot key and modifiers, saving an additional FFXIVRender-*-HDR.png in its screenshot folder. Captures the final real HDR frame with effects and UI, before FG presentation. PQ and scRGB outputs are supported; scRGB is converted from linear BT.709/80-nit units into BT.2020/PQ. Select standard PNG cICP or the CC0 PQ ICC profile in the overlay. GPU readback is polled without waiting, one capture/encoder is allowed at a time, and screenshot allocations are released after use. ReShade's screenshot button and arbitrary game screenshot commands are not intercepted; the old separate hotkey/game-upgrade settings remain legacy values.
- Preview/portrait DLSS: adapts the project's verified OptiScaler preview path without NR. Visible native views receive independent DLSS histories, outputs at twice each native dimension, exact native alpha, depth and signed-motion capture, complete depth/G-buffer raster jitter, and UI texture replacement. The installed executable MD5 remains 6363cbeb6ca97e87a37da0a8e737a5a0, matching the prior CharaView accessor audit. Runtime discovery requires the unique accessor, engine texture identity and captured pass contracts. It rejects missing guides, ambiguity, deferred geometry and side-effecting motion replays. Active views are limited to 1-4; idle views retire after a second, with GPU queries covering the final UI consumer. Keep it opt-in for gameplay verification. The real NVIDIA runtime passed twelve isolated 288x480 -> 576x960 evaluations and feature retirement.

## ReShade on previews

Preview effects run on the isolated character texture before UI composition. Each active view has its own standalone ReShade runtime, output-sized depth/motion and temporal history. Native alpha is restored after effects. No HUD target is passed to this path; original UI geometry, clipping and blending remain. The preview guide grid stays at scale 1.0 independently of world DLSS/DRS.

Enabled preset effects and live parameters are mirrored into addon-owned private preset files. HUD preservation/REST markers and Launchpad/ImmPad are omitted; XIVRender_Guides runs before iMMERSE consumers. The unchanged guide shader estimates normals/albedo from preview depth/colour and supplies native motion. Preset camera/FOV assumptions remain; this does not claim exact native material albedo or a recovered projection matrix. Existing shaders and user presets are never rewritten.

The DLSS view limit also limits effect runtimes. Closing/disabling views retires completed owners and guide textures. Preset changes rebuild private histories behind their completion query. Memory pressure retains ordinary DLSS previews. No preview NR models are created. At process exit, remaining ReShade owners are retained for OS teardown to avoid its whole-device drain inside NGX shutdown; normal view closure releases them. Initial compilation retains ordinary DLSS output.

Controlled checks exercise two separate view histories, different guides, original alpha, surrounding HUD sentinels, context restoration and cleanup. The installed RTGI/Glamayre preset compiles and renders privately. Native game preview discovery and appearance still need gameplay acceptance.

## Explicit exclusions and limitations

Preview/portrait NR is removed from the requested implementation scope. Its old INI value is ignored. Unverified-kernel bypass remains intentionally unavailable: unknown CUDA launch layouts are not safe reusable caches. No approximate FG motion, whole-frame NR skipping or fabricated 12-bit swapchain format is introduced. RTX 40/30/20 gameplay still requires those GPUs. All new visual behavior needs the user's one-run gameplay check.

Sources used for view ownership and API contracts:
- https://github.com/aers/FFXIVClientStructs/blob/main/FFXIVClientStructs/FFXIV/Client/UI/Misc/CharaView.cs
- https://github.com/aers/FFXIVClientStructs/blob/main/FFXIVClientStructs/FFXIV/Client/Graphics/Render/RenderTargetManager.cs
- https://github.com/crosire/reshade/blob/main/include/reshade_api.hpp
