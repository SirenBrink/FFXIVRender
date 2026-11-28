## 0.4.62 - OBS Game Capture

With ReShade and the bundled REST active, launching OBS 33.0.1 during presentation reproduced an access violation in the isolated renderer when OBS created its temporary D3D12 device and queue. Filtering REST's D3D12 device-lifetime callbacks kept the renderer alive. The recording was still black until XIVRender supplied a D3D11 capture chain.

During an active OBS Game Capture session, the private presenter copies the fully composed real frame to a hidden child swapchain. The capture follows SDR, HDR10 PQ and scRGB format changes. Display presentation and generated frames continue through the selected provider. The capture copy uses the real-frame cadence. The addon also confines preview processing to game contexts, filters auxiliary windows and performs the DLSS cache filename check without large loader-stack buffers.

All 31 automated tests passed. Portable OBS attached to the running output probe with the installed ReShade and REST, acquired each of the three formats and recorded the changing test image. This checks the capture path in an isolated renderer. In-game capture, HDR recording calibration and performance with active frame generation need gameplay confirmation.

## 0.4.61 - Dynamic XeFG factor transitions

XeFG keeps interpolation enabled across a multiplier change. The output limiter adopts the new interval after Intel's count-change call returns so it can finish pacing the previous burst. The dynamic controller discards the first timing sample after a switch and can raise the multiplier directly to meet a sustained shortfall. When a lower factor misses the target repeatedly, it spaces its trials up to two minutes apart. Evidence of sufficient headroom still triggers the usual fast downshift.

The 6X to 2X to 6X hardware test kept the output cap and recovered steady pacing in both directions. The switching hitch remains measurable. On the tested system the longest source frames around the two switches were 124 and 128 ms, with native Present submission gaps of 85 and 101 ms. Intel's live count update can still block the presenting thread. The improvement is fewer costly switches, including fewer repeated lower-factor trials under steady load. A separate 6X translucent HUD test passed all 339 sampled rows.

## 0.4.60 - XeFG HUD composition, dynamic factors and DLSS-G recovery

XeFG now enables Intel's UI composition after creating the HUD-less swapchain. A 6X camera-pan test draws a stationary translucent panel over a moving checkerboard and reads back a row crossing both panel edges on each native Present. Of 339 rows checked after warmup, 248 failed with composition disabled and zero failed with composition enabled. The Empyreum map in gameplay still needs confirmation.

Dynamic XeFG tests one lower factor against recent output even when a driver or background FPS limit hides rendering headroom. It restores the higher factor if estimated output falls by more than 4 percent. Policy tests cover a 135 FPS external limit, a 30 FPS background limit, increased rendering load and a return to foreground.

DLSS-G explicitly uses Streamline's blocking D3D12 presenting queue. After a successful Present, the producer waits for that queue's completion signal before reusing its inputs. This allows a failed status query to skip reporting that frame and retry on subsequent frames. A test with an injected query failure on a tagged frame recovered on the next tagged Present. The test ran in a hidden window at 1X. Sustained DLSS-G recovery during gameplay still needs confirmation.

## 0.4.59 - Scene HDR at scaled DLSS resolutions

FFXIV can copy only the active render rectangle into a larger DLSS color texture. The previous capture path discarded copies that did not cover the entire allocation. It now mirrors the source box and destination offset in the FP16 lighting and SDR reference textures. DLSS reads the exact native input texels when the capture covers its full evaluation rectangle. A larger request that extends outside the current capture still takes the SDR fallback.

A hardware probe reproduced DLAA, 2954x1662 Ultra Quality, 2560x1440 Quality and a 3424x1926 DRS sample in a 3840x2160 texture. It checked HDR values and texel alignment at the corners and center and rejected reads outside the active region. The reporter's in-game quality switches still need confirmation.

## 0.4.58 - XeFG HUD, HDR scene grading and memory recovery

XeFG uses the same HDR reconstruction for the REST HUD-less capture and the finished frame. Native UI transmittance protects translucent edges. A difference between the REST capture and final SDR image also protects UI missed by the native mask, including third-party overlays drawn between those captures.

Dynamic XeFG can step directly to a lower factor after sustained headroom. When the output cap hides the base rendering rate, it briefly tests one lower factor after stable delivery and restores the previous factor if throughput falls short. A failed trial delays the next trial for 30 seconds.

**RenoDX FFXIV scene grade** is enabled by default. It applies the FFXIV plugin's contrast, highlight shaping, chroma roll-off, per-channel PQ shoulder, hue correction and gamut expansion to reconstructed scene lighting, after DLSS and NR. The HUD is composited at paper white using the game's gamma 2.2 curve. Disabling the grade provides a neutral comparison with the display shoulder still active.

NR yields under low DXGI local-memory headroom, retires its GPU work and retries admission using the current model and pass count. FG releases its provider after sustained pressure, presents ordinary frames and retries when enough headroom returns. A stalled displayed-frame counter also triggers recovery on eligible frames. Device removal or an unconfirmed SDK completion fence still prevents unsafe reuse.

Validation included 31 automated suites, hardware NR and PreSR release/recreation under injected budget changes, and provider recreation for XeFG, FSR-FG and DLSS-G. XeFG resumed 6X output and FSR-FG resumed 2X. DLSS-G recreated its provider but reported 1X in the hidden window. A separate GPU comparison against the pinned RenoDX OnCopy shader covered eight colour patches at three peak settings. The maximum difference was 0.009 nits per channel. Native UI, untracked HUD, 10-bit PQ and 16-bit scRGB were also checked in isolation. Visible gameplay ghosting and recovery during a real Lightless sync still need in-game confirmation.

## 0.4.57 - Live sliders, NR shortcut and whole-settings profiles

NR tuning follows slider movement. Per-pass intensity, local structure, local tone, skin strength and the automatic skin mask now reach the loaded model on evaluation. A pass-count or grid-size change keeps rendering on the previous compatible grid while the requested value settles, then rebuilds. A discrete model style or preset change can also rebuild the model. HDR controls feed the next presentation.

Choose a key and optional Ctrl, Shift or Alt modifiers under **Neural Rendering > NR toggle shortcut**. It starts unbound and uses the same enable and disable path as the checkbox. **Whole-settings profiles** offers eight slots for all XIVRender options, including the shortcut. **Save settings** selects the current values for the next launch.

All 31 automated suites passed. The overlay fixture observed three distinct NR intensity values before mouse release and measured increasing GPU highlight brightness during a held peak drag in both PQ and scRGB. Both private NR runtimes changed and exactly restored the second pass's output pixels on the same model generation. The packaged bridge passed the multipass, bottleneck reuse, PreSR, resize and rapid off/on checks. Game input and perceived responsiveness still need in-game confirmation.

## 0.4.56 - HDR scene copies

Full-surface D3D11 region copies now forward the captured lighting and its SDR reference together. Partial overwrites invalidate the capture. The 16-slot capture cache can reuse an idle slot immediately under pressure while protecting inputs referenced by recorded GPU work. Copy rendering status includes HDR diagnostics and, when observed, the last immediate draw, clear or copy that wrote a missing DLSS input.

All 31 automated suites passed. Hardware checks covered immediate and deferred copies, partial overwrite rejection, PQ and scRGB presentation, and native DLSS startup. A separate test toggled automatic display selection on and off, retained 250-nit paper white, then measured changing highlights in both formats during a single manual peak-slider drag. The affected user's scene path still requires gameplay confirmation.

## 0.4.55 - Live HDR peak on the stage 2 capture path

The reported session had 12,639 missing DLSS scene lookups, zero captures and only stage 2 observed. The game's F8F57F0A pixel shader samples its native colour input and clamps the result. XIVRender now replays that verified pass directly from a floating-point input when a previous scene capture is unavailable. If the input is already bounded, the overlay reports the rejected view format. The existing path through stage 1 takes priority when available.

A hardware fixture using the installed game's stage 2 bytecode and a floating-point source reproduced the missing capture with 0.4.53. With 0.4.55, simulated mouse input through the production overlay and settings handler moved the peak through 360, 1712 and 3451 nits in a single held drag. The measured highlight was 278, 924 and 1755 nits in scRGB and 278, 921 and 1757 nits in PQ, before releasing the mouse. The fixture models the SR result. All 31 suites, standalone HDR presentation, and native SR startup passed. The affected users' native input format and gameplay result remain unverified.

## 0.4.54 - Automatic display HDR settings

Under RenoDX scene HDR, **Use display HDR format and peak brightness** reads the Windows HDR state, link bit depth and peak luminance of the monitor containing the game window. It follows a window move or DXGI display change. The existing Enable scene HDR checkbox remains the master switch.

HDR links up to 10 bpc select PQ10. Higher depths select FP16 scRGB with ordinary presentation or FSR-FG, and PQ10 with DLSS-G or XeFG. An SDR or unidentified monitor uses SDR. Missing or invalid peak luminance uses the saved manual peak. Turning automatic selection off restores the saved format and peak. Windows defines the link and luminance fields in [DXGI_OUTPUT_DESC1](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_6/ns-dxgi1_6-dxgi_output_desc1).

All 31 automated suites passed. On the local 10-bpc HDR monitor, a driver test measured a 1,107-nit display report, verified the initial PQ10 swapchain, switched from manual FP16 to automatic PQ10, and restored manual FP16. Higher-depth provider choices and missing metadata were tested with simulated display reports.

## 0.4.53 - HDR peak brightness

The peak slider now maps scene highlights above paper white into the selected display range. The previous curve used the display peak to shape the incoming highlights as well as scale the output. Raising the peak had little effect on moderate highlights. The real frame and the frame-generation inputs share the revised curve. The HDR status also reports when the presented image lacked a matched native scene capture.

With paper white at 203 nits, a fixed highlight at twice paper white measured 364, 385 and 395 nits in scRGB at peak settings of 1000, 2000 and 4000 before this change. It now measures 364, 568 and 973 nits. Packed 10-bit PQ readbacks agreed within 2 nits. The same test checks a midtone across the sweep, and a separate test checks opaque HUD pixels. All 31 automated suites, HDR swapchain presentation and resize in both formats, and native SR startup passed. Affected-user gameplay confirmation is pending.

## 0.4.52 - Supplied SR runtime ownership

The contributor confirmed that disabling NVIDIA App overrides restores rendering. At addon startup, a process-local loader hook now redirects strictly matched NVIDIA SR cache paths (`ProgramData/NVIDIA/NGX/models/dlss/versions/<number>/files/<name>.bin`) to the supplied game-level `nvngx_dlss.dll`. The callback does no file I/O, allocation, logging, NGX work or renderer locking. Other folders/providers are untouched. Redirected loads acquire normal loader references, and failures retain the real loader status instead of silently substituting another model.

The public NVAPI DRS GetSetting callback filters the six published SR override controls to application-controlled values. It preserves API failures, unexpected struct versions/types and unrelated settings including V-sync. It never invokes profile save/set APIs or edits the cache/registry. These identifiers and defaults follow [NVIDIA's driver-settings declarations](https://github.com/NVIDIA/nvapi/blob/main/NvApiDriverSettings.h). Streamline already omits downloaded-plugin/OTA flags and NR already loads an explicitly selected local model; this change targets native SR selection. Undocumented driver paths that bypass both hooks are not proven covered.

Safety: a cached model already loaded before addon startup is retained, with a restart-required warning, rather than changing the owner of live NGX handles. If the supplied model is missing/unrecognized or hook setup fails, the policy reports that it could not activate; cached-runtime recognition from 0.4.51 remains available. Once active, a failed local load is not retried through an arbitrary cached model. Policy counters and errors are included in logs and Copy rendering status.

All 31 automated suites pass. Tests cover path variants/traversal/sibling rejection, concurrent load-reference ownership, preservation of other providers, missing local files, safe late attachment and selective settings filtering. All 27 actual cached file requests across 11 versions resolved to the supplied DLL, with zero failures. Read-only real-driver checks verified four available SR controls and preservation of the original values after stopping the filter. Actual SR initialization, all six quality callbacks and shutdown passed through the redirected cache path.

Direct cached-runtime checks also pass for 2.2.15, 310.7.129, 310.9.0 and 310.9.16. Recognition now includes NVIDIA's older `DLSSv2` internal name. The other 23 files lack one or more initialization/callback/shutdown exports required by the standalone probe. Their load requests are supported by redirection to the supplied model, not by pretending legacy DLSS 1.x/early 2.x models implement FFXIV's modern contract. Affected-user gameplay with NVIDIA App overrides enabled remains pending.

## 0.4.51 - Cached DLSS discovery and complete module scans

The contributor's 0.4.50 clipboard status reports no recognized game DLSS runtime even with NVIDIA DLSS selected. Discovery previously required renamed SR modules to declare OriginalFilename=nvngx_dlss.dll. The genuine bundled NVIDIA SR 310.9.16 instead declares OriginalFilename=CL 38955375. Renaming that real runtime reproduces failed addon attachment after successful NVIDIA initialization. Discovery now also accepts its exact NVIDIA company, DLSS internal name and SuperSampling product metadata, while retaining the snippet-export checks, private-runtime exclusions, ambiguity rejection and hook-integrity guards. Ray Reconstruction shares the DLSS internal name but is excluded by its different product name; FG and DeepDVC are also excluded.

Module enumeration now resizes to the returned full list and retries if it grows during discovery. The previous 1,024-entry truncation could incorrectly report a missing renderer or miss a conflicting controller. Incomplete enumeration fails explicitly instead of using a partial list. Tests cover more than 1,024 modules, growth, repeated growth and enumeration failure.

All 28 automated suites pass. The real renamed-runtime probe fails before this change (exit 7) and passes afterward (exit 0), including qualities 0-5 and clean SR shutdown. The conventional runtime filename also passes the same checks. Contributor gameplay recovery remains unverified; their status does not provide the actual loaded-module identity, so this is a reproduced discovery defect rather than a confirmed attribution of their failure.

The supplied affected-user ReShade log confirms 0.4.50 loaded and ordinary FG presentation initialized, but records zero accepted main-scene DLSS evaluations through 9,897 presents. It ends with normal ReShade shutdown. XIVRender.log also contains an older 0.4.46 session; its first banner does not identify the newer session. These logs do not identify the precise current discovery/hook/scene-recognition blocker or establish a Dalamud handler conflict.

Periodic summaries and logging reactivation now include the same detailed status as the clipboard report, with version and process ID to distinguish appended sessions. The 0.4.51 update also supplies the game-level nvngx_dlss.dll beside the addon, retaining existing settings and the 0.4.49 independent Direct3D fallback. The distributed 0.4.50 ZIP remains unchanged.

## 0.4.50 - Recoverable DLSS startup and visible blockers

The 0.4.49 private Direct3D fallback remains unchanged. A callback hook that is temporarily owned by another component no longer permanently stops startup after our unused hooks have been removed. Native feature refresh now also runs when the addon quality controls are disabled, allowing NR/FG to recover creation metadata without changing the game's native quality choice. Busy live callbacks remain protected; conflicting hooks are never removed.

The overlay shows its version, the exact DLSS discovery/hook blocker, whether native calls are arriving, mismatched scene dimensions, missing creation metadata and evaluation failures. Copy rendering status captures these live values plus the FG/NR status independently of file logging. NR retains the original PreSR generation error through a subsequent unmatched-apply failure and no longer hides that error behind generic waiting text.

All 28 automated suites pass, including temporary sizing-hook ownership/recovery, one-time native recreation with controls disabled, and early PreSR error preservation. These fixes address verified failure paths; the initial contributor's remaining failure is not yet identified as one of them. Another user confirmed 0.4.49 resolves their failure.

## 0.4.49 - Private Direct3D compatibility runtime

NR and frame generation now share factory creation. If the system rejects the independent device-factory interface, XIVRender loads the pinned Microsoft Agility 1.619.6 runtime through `ID3D12SDKConfiguration1::CreateDeviceFactory`. It retains independent-device isolation, never changes the global SDK version, and does not fall back through ReShade's exported device-creation hook. Native D3D11 DLSS remains separate. The overlay no longer tells users to enable DLSS after successful evaluations.

Missing package files and an unavailable independent-runtime loader produce distinct actionable errors. Allocation errors are preserved instead of being masked by another initialization attempt. This removes dependence on the system supplying the default factory; hardware, driver and Windows loader capabilities required by the rendering providers still apply.

The fault fixture is compiled only into test executables and forces the reported `E_NOINTERFACE` while exercising the real Microsoft fallback and GPU resources. All 28 automated tests and the production NR/PreSR pipeline passed with this fallback. Affected-user gameplay acceptance remains pending.

## 0.4.46 - HDR colour preservation and independent ReShade guides

Scene intermediates and final output now preserve extended colour instead of clipping it to Rec.709. Main HDR DLSS uses a linear BT.2020 boundary to prevent the native model from clipping negative channels, then restores extended Rec.709 for NR, guides and composition. The existing working buffer supplies conversion scratch space. PQ/scRGB and FG share output grading, and identity ReShade preserves HDR channels absent from its SDR reference. See [the HDR audit](HDR_COLOUR_0446.md) for measured evidence, differences from the local OptiScaler reference and compatibility limits. Affected-user visual comparison remains pending.

Native ReShade guides no longer require RTGI or iMMERSE Pro. The owned provider exposes a public interface for native motion, depth, reconstructed normals and estimated albedo, and writes the common `texMotionVectors` buffer for compatible free effects. User-installed iMMERSE headers remain an optional compatibility path. Free-only providers are now retained when mirroring effects into character previews. Both `.fx` and `.fxh` are packaged and installed together. See [the interface and limitations](NATIVE_GUIDES.md). Isolated free-provider pixel checks and existing RTGI preview checks pass; final combined hardware acceptance passed; gameplay comparison remains pending.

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

Built and locally deployed after all 26 automated tests and all hardware/integration/installer gates passed, including the new SDR/HDR composed-motion regressions. All 46 installation files verified; settings and 52 shader files unchanged. [Evidence and deployment](FSR_CONTENT_0440.md). Gameplay confirmation remains pending.

The 0.4.39 run completed without the previous startup failure, but the user reports higher FSR multipliers look no smoother or worse. The missing regression is image content after post-processing: a mismatch between HUDless and finished scene colour causes Enabler to replace interpolated motion with the real frame. A production HDR/REST test reproduces repeated motion positions on the old build and correctly spaced 3X/4X positions after matching the HDR scene/reference/effects composition. A native UI-mask fallback aligns uncovered scene pixels when REST is unavailable. Other providers, frame pacing, shader files and settings are unchanged. Controlled motion and stationary-UI checks are now installation gates. Gameplay confirmation remains pending; see FSR_CONTENT_0440.md.

## 0.4.39 - FSR startup failure

Built and locally deployed after all 26 automated tests and the full hardware/integration/installer gates passed. All 46 installed files verified; 52 shader files and all settings unchanged. See [startup evidence, regression tests and deployment](FSR_STARTUP_0439.md). Gameplay verification remains pending.

The 0.4.38 game run exited with a device-removal error from the FSR display worker shortly after NR became active. Its timing matches the old three-second timeout, which could fabricate that error; the private device reason was not recorded. A healthy 3.5-second fence dependency reproduces the old fatal failure. The repaired worker checks the actual device status, allows bounded startup recovery, preserves timeout/error codes, and never releases failed output groups for reuse. The unproven high-priority queue and waitable swapchain changes are reverted; the two-group queue and early backpressure remain. New acceptance covers cold NR activation during FSR, recovery past the old deadline, and failed-resource ownership. The exact live GPU stall trigger is not established; startup and FSR smoothness remain subject to gameplay confirmation.

## 0.4.38 - FSR queue latency

Built and locally deployed after all 26 automated tests and all hardware/integration/installer gates passed. All 46 installed files verified; 52 shader files unchanged. The current manual-FSR test configuration is unchanged. See [display audit](FSR_MFG_DISPLAY_AUDIT.md) for measured latency, limitations and receipts. Gameplay acceptance remains pending.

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

# 0.4.31 - guarded preview toggle and displayed-alpha HDR coverage

Added nonblocking shared-context ownership and native-operation scope checks for optional preview work, plus disabled-path re-entry protection. Cross-thread and nested-native cleanup regressions fail before and pass after the repair. HDR masks now use the displayed preview alpha; its regression also fails before and passes after. Real ReShade rapid-toggle coverage is an installation gate. Exact gameplay stability and residual bleed remain pending. Existing shaders and settings are preserved.

# 0.4.30 - preview HDR opacity repair

Added the native CharaView display pass to HDR UI coverage. Its omission let world HDR lighting pass through opaque preview draws. Native alpha, transparent HUD panels, clipping, DLSS/NR histories and all existing shaders remain unchanged. GPU regression fails before and passes after the fix. User accepted the repeated 0.4.29 stress run; previous timeout cause remains unconfirmed. Gameplay opacity confirmation pending.

# 0.4.29 - preview/main HDR contract repair

The 0.4.28 sampler fix did not resolve gameplay flicker. The actual HDR preset-L main contract now reproduces corruption when an SDR preview feature is created. Matching the preview's HDR mode eliminates the controlled difference; model/exposure changes alone do not. Preview features inherit the effective main HDR flag and use new private SDR/linear colour passes. Existing shaders and PreSR are unchanged. Main SDR/HDR output equality, a forced-SDR negative control, colour/alpha conversion, live HDR replacement and instance-limit retirement are tested. Preview enable and 1-4 instance controls are visible beside main DLSS. Gameplay confirmation remains pending.

# 0.4.28 - main/preview sampler isolation

Preview rendering no longer rewrites the logical world-sampler cache. Native restoration of physical variants retains original sampler identities; feature replacement and cleanup also save and restore the graphics context. The state-swap regression failed before this repair. Controlled NVIDIA temporal comparison and ReShade/REST sampler-lifetime checks are included. User-reported main-scene aliasing needs gameplay confirmation. Preview DLSS/effects remain enabled; PreSR and existing shader sources are unchanged.

# 0.4.27 - preview-open REST crash repair

The game crash at REST +0x322E1 was reproduced after correcting the test's early wrapped-device release. The private-runtime callback guard now passes with REST and a real main swapchain kept alive. Preview switches remain enabled. PreSR and existing shaders are unchanged. See PREVIEW_CRASH_20261030.md for evidence and validation limits.

# 0.4.26 - isolated preview ReShade guides

User acceptance: PreSR flickering resolved on 0.4.25, including 16-bit HDR. PreSR shader code unchanged. Preview/portrait effects now run in independent private runtimes before UI composition, with output-sized native depth/motion, original alpha and bounded resource retirement. Existing shader sources and presets are unchanged. See MIGRATION.md and FIRST_TEST.md for implementation and gameplay limits.

# Repair 0.4.25

See MIGRATION.md for the reconciled current feature list and FIRST_TEST.md for the single-run test. This build repairs stationary high-amplitude PreSR HDR history clamping, implements asynchronous ReShade-key HDR screenshots, and ports bounded DLSS-only previews/portraits. Preview NR is excluded per user request. Existing shaders/settings are preserved. Real NVIDIA preview execution is verified independently; gameplay remains pending. Evidence: build/repair-0425-*.log and build/repair-0425-deployment.json.

# 0.4.24 - Automatic RTGI DLSS scale synchronization

The user confirms that 0.4.23 eliminated the observed RTGI aliasing, significantly improved PreSR flicker, and restored quick game exit. These fixes are retained. Glamayre's own blur path is reported to avoid the same aliasing; its settings remain unchanged.

The new Automatic RTGI DLSS scale setting defaults on. Native DLSS successful evaluations publish measured input/output dimensions without calling ReShade from the native render worker. After effects finish, the ReShade runtime detects iMMERSE RTGI diffuse/specular effects and supplies _MARTYSMODS_TAAU_SCALE. Fixed ratios use actual measured dimensions, including DLAA and custom ratios. Conflicting effect-specific definitions are synchronized with the global value so all shared guide consumers compile consistently. Changes settle for 250 ms with a one-second write cooldown; effect/preset reloads revalidate definitions. No RTGI means no macro changes. Disabling the setting leaves manual control.

A preprocessor definition controls compile-time dimensions, so per-frame DRS cannot be represented without repeated recompilation. Native/Game DRS instead uses scale 1.0: RTGI's temporal compatibility resolve remains enabled on a fixed output-sized grid while the existing automatic depth and native motion paths supply each frame's active crop. DRS fluctuations do not trigger effect reloads. This mode requires automatic depth and may use more RTGI GPU time and VRAM than a fixed reduced-resolution mode. Fixed quality changes necessarily cause an effect reload. Shader source files are never modified.

Controlled validation includes measured quality ratios, malformed/stale input, preset-specific overrides, debounce, reload idempotence, opt-out and 500 DRS fluctuations without recompilation. Real ReShade/RTGI validation changes fixed ratios, then enables DRS, and checks both macro values and compiled shared-guide texture sizes. Evidence: build/repair-0424-build.log, build/repair-0424-validation.log, build/native-guides-passed.json and build/repair-0424-deployment.json. New synchronization behavior and DRS appearance remain pending gameplay verification.

# 0.4.23 - PreSR stationary flicker, source-release shutdown and RTGI compatibility

User gameplay result for 0.4.22: native guides work, PreSR still flickers even with a stationary camera, and game exit required forced termination. RTGI aliasing predates native guides. Existing shader files remain protected.

PreSR: a new regression alternates a spatially flat neural correction while native color/depth/motion stay stable. Before the repair, the spatial history clamp collapses and temporal variation equals reset-only variation (5.8). A bounded residual-domain clamp margin reduces this to 0.87; HDR variation falls from 11.6 to 1.74. Disocclusion, camera-cut, lighting-change, exact alpha and prior HDR edge tests remain enabled. This is controlled evidence, not a gameplay fix claim.

Shutdown: the latest recording stops inside native.dlss_release after retire.begin, dlssg.stop and reflex.stop, before retirement completion. The old path forced a whole-output D3D11/D3D12 drain from the game's feature-release thread. Native FG inputs are already copied into retained private images, so source release now invalidates source/cohort identity while preserving private images and their existing retirement fences. It does not stop/drain the presenter at that boundary. Full output retirement remains at output destruction/provider changes. The production probe exercises both pending-capture detach before Present and detach after Present, followed by fresh frames. A hung-thread stack was not available, and clean gameplay exit remains pending.

Ada MFG: the SM89 auto-detection and private provider patch already existed. This repair makes selection visible in the diagnostic log and requires isolated validation of the actual shipped capability gates, temporal correction and repeat setup before installation. RTX 20/30 still select their compatibility runtime; RTX 50 uses its native path. The available hardware is an RTX 5070 Ti, so no RTX 40 gameplay claim is made.

RTGI: installed diffuse/specular shaders use full output-sized principal buffers when _MARTYSMODS_TAAU_SCALE is absent; the active preset lacked that definition. The effect runs after native DLSS and reads rasterized input-resolution depth copied to output size. The staged preset enables _MARTYSMODS_TAAU_SCALE=DLSS_QUALITY for the observed fixed 2560x1440 -> 3840x2160 path, activating the shader's own compatibility/temporal resolve. This is a preset-only change; fixed ratios do not automatically follow DRS. Glamayre's independent AO/GI remains enabled and can also contribute to coarse shading. See https://guides.martysmods.com/shaders/immersepro/rtgidiffuse/#dlssfsrtaau-compatibility . Actual visual improvement remains pending.

Evidence: build/repair-0423-before.log, build/repair-0423-build.log, build/repair-0423-validation.log, build/ada-runtime-passed.json, build/native-guides-passed.json and build/repair-0423-deployment.json. Original gameplay logs preserved in build/gameplay-0422.

# 0.4.22 - Native RTGI guides and PreSR depth-edge stabilization

This candidate adds the original XIVRender_Guides.fx companion effect. It uses user-installed iMMERSE interfaces to supply shared motion, geometry/detail normals, and estimated albedo/depth. Native game DLSS inputs provide current-to-previous UV motion; crop, scaling, jitter, camera cuts, missing frames and output resize are handled by the addon. Native DLSS must be active; NR and FG can be off. The effect replaces Launchpad in the active Alive NEXT RTG preset and runs before RTGI. No existing shader files are changed or redistributed. Screen-space material estimates are not identical to Launchpad and require gameplay comparison. Glamayre Fast Effects 6.4.1 does not consume these shared guides.

Motion storage is allocated only while the guide effect is active, and released when it is disabled. The private RG16F motion image uses about 32 MiB at 4K; shared RTGI guide images still occupy VRAM. Performance and overall memory savings relative to Launchpad are unmeasured. Frame-scoped depth validity replaces the wall-clock timeout, so a slow same-frame NR initialization cannot expire valid scene depth.

PreSR now chooses foreground depth and the corresponding motion at rasterized depth edges. A new alternating depth/coverage regression previously rejected history every frame; foreground selection restores temporal stabilization while leaving native DLSS color untouched. HDR residual gain limits remain in place. Controlled results do not establish that gameplay flicker is fixed.

Validation artifacts: build/repair-0422-build.log, build/repair-0422-validation.log, build/native-guides-passed.json and build/repair-0422-deployment.json. Gameplay RTGI quality, flicker and resource recovery remain pending. Use one game run for all three FG providers, NR/PreSR toggles, camera movement and RTGI coverage.

# Repair build 0.4.21 - Official Launchpad, residual edge stability, and memory cleanup

Official MartysMods Launchpad is now the supported RTGI guide producer. Disable FFXIV ImmPad and enable Launchpad before RTGI in the preset. ImmPad-specific source uniforms and shader repair helpers have been removed from the addon source. No shader files are modified by this deployment. The active Alive NEXT RTG preset switches its enabled technique from ImmPad to official Launchpad, retaining all other preset settings.

Investigation found that the previous ImmPad patch's initialized source uniform became a constant under ReShade Performance Mode. Runtime inspection reproduced its absence. A separately staged initializer repair proved the issue, but the user rejected shader edits and chose to discontinue ImmPad support. That staged repair is not deployed. Modern DepthInputTex consumers now receive output-sized corrected depth without a custom ImmPad uniform.

A new high-contrast raster-coverage test reproduced ineffective temporal stabilization in 0.4.20 (11.62 accumulated variation versus 11.71 without history). A fixed residual sampling footprint retains the native-energy HDR gain limits and passes the same regression (0.708 versus 8.700). This is controlled evidence, not gameplay acceptance. Existing highlight, motion, disocclusion and alpha tests remain active.

Memory changes release unreferenced old HDR UI masks, retire REST scene copies on resize/closure/disable, and flush D3D11 after shared interop owners are destroyed rather than only before. Deferred command-list ownership and GPU completion checks are retained. ReShade skips disabled effects instead of loading every installed effect. NR settings are preserved. No quality is silently reduced and no admission safeguard is bypassed. Live total VRAM recovery remains unverified; the gameplay log showed approximately 1.1-1.5 GiB available against a 1.7 GiB estimate, which does not alone prove a leak.

Exact-binary validation and deployment evidence are under build/repair-0421-*. Historical entries below describe older builds and are not the current setup recommendation.

# Repair build 0.4.20 — HDR halos, ImmPad layout, and inactive NR resources

The user's 0.4.19 run reports stable PreSR but bright edge halos/weaker NR, an ImmPad/RTGI image confined to a smaller top-left region after NR changes, and VRAM admission failure when returning to post-SR NR. DLSS-G presets remain untested in gameplay.

The 0.4.19 gain filter could spread a dark model sample's large relative correction onto a bright native pixel. The revised transfer bounds that correction by native scene energy and avoids filtering across unlike reference samples. Blanket edge attenuation has been removed; ordinary post-SR NR no longer gets the extra spatial low-pass introduced with residual history. Native DLSS color and alpha remain outside the temporal filter. A regression test checks that a .001-to-.02 edit cannot produce a 4x highlight on a native value of 32. Raster-phase, motion, HDR identity, lighting change and viewport/scissor restoration tests remain active.

PreSR Cancel retained all private images when switching to post-SR or disabling NR. Those transitions now release them on the rendering owner. Cached composition/input views are released before the bridge's final flush/drain. Disabled ordinary temporal history releases its storage. Failed PreSR admission releases its temporary images without reallocating them every frame. VRAM admission allows a bounded one-second accounting delay, then reports available and estimated MiB rather than silently reducing quality. A production-host test switches PreSR/post-SR three times and verifies zero inactive PreSR storage; measured local usage was identical at 398352384 bytes each cycle in the 512x512 controlled test. This does not establish memory requirements for 4K gameplay.

ImmPad's normalized-guide selection now persists through temporary capture gaps, independently of the per-group depth-ready signal. Its depth image uses output dimensions so normalized and integer-pixel consumers agree. The game ReShade log also shows shared normal-buffer conflicts between legacy ffxiv_crashpad.fx and installed iMMERSE. The local Crashpad repair imports the installed canonical declarations instead of declaring conflicting buffers, and supplies its missing fourth MRT output. ImmPad stays selected; paid shaders and presets remain unchanged. These address concrete compatibility defects, but the top-left artifact still requires gameplay confirmation.

Temporal residual history is now directly below the PreSR checkbox. The next test uses full bottleneck computation (interval 1) to restore a quality baseline while keeping reuse available. Final receipts and deployment hashes are under build/repair-0420-*.

# Repair build 0.4.19 — PreSR stability, NR reuse, and live DLSS-G presets

PreSR filters per-texel HDR gains before interpolation, avoiding division of interpolated colors at dark/highlight edges. Native luminance contrast attenuates only the neural correction near sharp edges; native DLSS color, detail, AA, and alpha remain outside the history filter. Reprojected residuals now reject lighting changes as well as depth discontinuities. Crop changes reset history. The residual-history slider is active for both PreSR and ordinary post-SR NR, without accumulating twice inside PreSR. Two R16 luminance histories add approximately 32 MiB at 4K beyond the existing 127 MiB residual/depth pair.

NR bottleneck reuse executes the encoder and decoder every frame and reuses only the verified contiguous ViT range. It defaults to full computation in new configurations; this user's test configuration uses interval 2 on the first pass only. Runtime module SHA-256, function roles, feature identity, packed bindings, launch shape, resets, frame gaps, model recreation, and module teardown guard reuse. Unknown modules and extended argument-array launches compute normally. The local 310.9.16 FP8 module has passed real reuse tests; other GPU/runtime kernel variants remain full-compute until verified. No native model binaries or CUDA disassembly are redistributed.

DLSS-G Automatic/A/B/C changes retire queued work, release the interpolation feature, and refresh only its new private configuration using verified NVIDIA routines. The shared startup configuration and native SR remain unchanged. Unsupported runtime hashes/signatures retain the previous preset. The controls also forward through independent latency-controller wrappers.

Validation and deployment records for the final binaries are under `build/repair-0419-*`. Gameplay quality remains pending the user's combined run. ImmPad and paid shaders are not changed by this repair.

# Repair build 0.4.18 â€” PreSR shimmer and ImmPad guide compatibility

The user confirms that the previous build starts without a black screen, but reports PreSR shimmer and incorrect RTGI guides with ImmPad. PreSR now filters only the matched edit, then reprojects its output-resolution history using native motion. Individual history taps reject depth discontinuities; neighborhood bounds limit stale edits. Cuts, missed frames, feature/settings changes and resize reset history. HDR stores relative gains, SDR stores signed edits, and native SR detail and alpha remain outside the filter. Two FP16 history images add approximately 127 MiB at 4K. The deterministic raster-phase test reduces temporal variation by about 92% relative to the same spatial resolve without history; this is not a measured gameplay improvement.

The automatic depth binding now supplies `source="xivrender_normalized_depth"` only during the effect group that owns the corrected texture, restoring the previous value afterward. `tools/repair-immpad.ps1` stages a local patch for the installed ImmPad: it retains Launchpad-derived normals and flow while that signal is active, initializes all four native-guide outputs otherwise, and restores the missing IPC request/clear lifecycle. It leaves the ImmPad technique selected. Native REST guides have not been proven to share the corrected depth viewport, so they are not substituted in this mode. The patch script contains no paid shader implementation; the user's iMMERSE files remain local and unchanged.

In-game shimmer, motion quality and RTGI alignment still require the user's next combined run. The 21 test suites, real NR/HDR/output checks and both installed full-preset checks passed. During validation, NVIDIA initialization began failing on both this build and a saved 0.4.17 probe while the display was inactive. The user confirmed Windows/display was locked or asleep. After waking it, native DLSS initialization and callbacks, sequential PreSR history, provider switching and combined NR/FG checks passed without changing provider code. No test gate was bypassed. Earlier build evidence below is historical.

# Repair build 0.4.17 â€” PreSR and HUD isolation candidate

PreSR generates NR on a private copy of the active native DLSS input, then transfers its matched clean/edit residual onto the successful native upscale. Native DLSS's input and temporal history remain untouched. Jitter-aware guide preparation and motion offsets align the low-resolution NR history; the final transfer samples both references together. HDR transfers linear-light edits while retaining native highlight energy and alpha. Multipass, foveation, skin controls and profile selection apply in the private NR stage. This first implementation uses spatial residual reconstruction; temporal residual accumulation and NR bottleneck reuse remain pending. Model scale is relative to native input resolution in PreSR mode.

REST isolation accepts the existing OptiScaler_Hudless marker or XIVRender_Hudless after scene effects in the pre-UI group. The tiny 00_XIVRenderPhase addon loads before REST to close the capture window before REST's Present fallback. Captures must match the native frame, rendering device and output extent; deferred, stale and duplicate captures are rejected. SDR uses the captured scene directly; HDR carries its effect edits onto the retained linear scene. Missing markers fall back to existing native scene isolation. The overlay reports capture counts.

GPU selection matches the CUDA device to the actual DXGI rendering adapter LUID. SM75/SM86 use the existing pinned compatibility runtime. SM89 automatically applies the supported 310.9 capability gates and targeted temporal-program correction in memory before Streamline initializes the private provider. Other architectures keep their native path. Unknown/ambiguous layouts fail closed, and the UI still uses the provider's actual reported multiplier limit. Local hardware is an RTX 5070 Ti; RTX 20/30/40 gameplay validation is not established by architecture tests or the isolated Ada provider probe.

The user reported a large performance loss with Enabler enabled in 0.4.16. Actual recordings contain generated Present calls but slower native and displayed cadence. New timing separates output-ring waiting from API evaluation. The worker's pacing excludes the previous self-imposed ring wait to avoid feedback throttling. This is a candidate correction, not confirmation that in-game FSR 3X/4X is fixed. Classic FSR 2X and the working XeFG timing remain available.

Startup depth discovery now retries a missing effect texture until it becomes available and attaches the consumer at runtime initialization. The installed Alive NEXT experimental presets and user-owned iMMERSE Pro shaders are the RTGI test inputs. The reported black-screen cause remains unconfirmed; isolated tests do not reproduce FFXIV's native REST normal/material/motion bindings. No paid shaders or presets are redistributed.

The actual installed diffuse RTGI shader failed DX11 compilation with X3508: its atrous function could discard before initializing both output fields. A local-only edit initializes those fields before that branch, retaining the existing assignments for surviving pixels. Its original file is backed up under `build/rtgi-local-repair/20261029-170912`; the repaired shader compiles in the real ReShade preset test. This separate compile failure does not establish the cause of another user's black-screen report.

Earlier build evidence follows and must not be treated as final-binary acceptance for this candidate.

# Repair build 0.4.16 â€” FSR multi-frame generation

The supplied version.dll is a proxy build, not an official headless distribution. Its proxy callback installs process-wide behavior and forcibly terminates the process on detach. `tools/prepare-enabler-headless.py` verifies the exact original SHA256 and eight original instruction bytes, then derives a private copy that jumps to that callback's normal success epilogue after module-handle setup. PE/CRT initialization, constructors, TLS and explicit DLSSG APIs remain unchanged. The original supplied file is preserved. This adaptation restores normal ReShade/REST shutdown in the controlled comparison; a renamed unmodified copy is not accepted for deployment. The manifest records both hashes and the exact adaptation.

The user confirms that 0.4.15 XeFG now competes with DLSS-G. Its submission timing and presentation flags remain intact, as do the working DLSS-G and classic FidelityFX 2X paths. Companion stays disabled.

FSR's optional DLSS Enabler backend supports 2X/3X/4X with the user-supplied 4.9.0.15 headless runtime. The original game DLSS loader is untouched. A bounded three-group worker owns the real swapchain, preserving input/output lifetimes while presenting interpolated images in order. Independent latency controllers receive actual worker Present markers. Provider changes, resize and native-source retirement drain the presentation worker and both GPU fences before freeing images or SDK state. SDR and HDR10/PQ are supported; scRGB is explicitly rejected for this new backend, while classic FSR 2X retains scRGB support.

The initial integration's command ownership failure was reproduced with the D3D12 debug layer. Inspection of the supplied runtime established that `DLSSG.IsRecording=1` is required when the caller owns the recording/submission. The runtime otherwise resets and closes the command list. The corrected moving-bar GPU test checks actual readbacks: 3X has two distinct intermediate positions, and 4X has three equally spaced positions before the current real image. Present counts alone are not treated as proof of interpolation.

`tools/test-enabler.ps1` verifies final-binary SDR pixels, live PQ provider switching, and combined two-pass NR/PQ/FG. Installation requires its exact binary/runtime receipt as well as the existing ReShade NR/HDR/output checks. These controlled results do not certify FFXIV image quality or performance.

PreSR and the remaining backlog were audited in `research/pending-feature-audit-0416.json`. They are not enabled by this build. PreSR requires a separate pre-upscale NR/reconstruction history and matched HDR residual composition before FG capture. REST requires a proven pre-HUD marker and current-frame identity, including rejection of its late Present fallback; merely accepting a marker texture would risk interpolating HUD or discarding HDR highlights. HDR screenshots, preview/portrait processing and kernel-observed bottleneck reuse likewise remain separate pending implementations.

# Repair build 0.4.15 â€” XeFG private-device timing

The user confirmed that disabling FFXIV OptiScaler Companion removed DLSS-G and FSR-FG stuttering. XeFG flicker is also resolved after 0.4.14, but its pacing remains poor. The Companion stays disabled; no working DLSS-G or FSR presentation policy is changed.

The new gameplay recording shows XeLL waits averaging 33.51ms (99th percentile 74.44ms) in native 2X mode without the unlock. FFXIV presents the preceding simulation's image. Previously, XeLL's render-submit interval began during the native main update and ended at the following tick's private DX12 Present, spanning the following simulation's sleep. XeFG now starts that interval when recording/tagging the actual private DX12 submission, using the image's frame ID. Standalone XeLL retains caller-provided markers. Windowed, unsynchronized XeFG Presents also receive ALLOW_TEARING, matching the private swapchain's creation flags; VSync and other providers retain their existing behavior.

These are targeted candidate repairs, not gameplay acceptance. The hidden test now supports a one-simulation-delayed image pipeline to exercise the production ordering. Research into DLSS Enabler's real FSR-based 3X/4X/6X implementation is recorded in `research/xefg-fsr-mfg-0415.json`; it requires a different NGX-based integration and presentation path and is not enabled by this build.

# Repair build 0.4.14 â€” XeFG descriptors and historical periodic-stall investigation

The user's 0.4.13 run still has periodic DLSS-G/FSR stalls and XeFG camera-motion flicker, despite improved XeFG behavior. The recording confirms approximately two-second intervals between 60â€“90ms frame gaps. Sampled provider Present calls at those gaps are mostly under 1ms. The previous trace leaves main-thread game work and the renderer-update prelude indistinguishable. Evidence is archived under `diagnostics/fg-0413-gameplay/periodic-stall-analysis.json`.

XeFG now uses SDK-owned descriptor storage. The previous single external descriptor region was reused across frames without retirement of the preceding frame's interpolation before the next descriptor binding. Intel's developer guide requires descriptor storage to remain valid until its GPU use ends. Removing the external-heap flag and binding delegates that lifetime to XeFG. This addresses a concrete lifetime risk; camera-motion image quality still requires gameplay validation.

New sparse timing identifies slow latency markers, frontend policy, settings requests and effect restoration; a renderer-prelude scope separates those calls from native Framework time. Sparse timing reports only calls of at least 2ms and is labelled separately from complete distributions. The two-second stall is **not claimed fixed**. Existing settings and XeFG pacing corrections are retained.

# Repair build 0.4.13 â€” OptiScaler audit

The local OptiScaler integration already contained device-specific NGX shutdown, XeFG context recreation after native upscaler replacement, time-based dynamic multiplier hysteresis and fence validation after waking. These are now implemented in the addon. The detailed audit, including existing coverage and intentionally excluded changes, is in `research/optiscaler-addon-audit-0413.json`.

The shutdown guard routes legacy/null shutdown through the recorded game DX11 device, preserving independent DX12 NGX users. Failed calls remain retryable; completed game shutdown is idempotent. XeFG recreates its context at the next safe presentation handoff after native source retirement. Dynamic fallback changes require sustained headroom and cooldowns. Fence waits reject device-removal sentinels even after their event wakes.

Validation: all 21 C++ suites pass. The real NVIDIA driver probe verifies repeated native DX11 shutdown followed by successful use and close of the separate DX12 Streamline/Reflex instance. The 200-frame hidden provider test verifies source retirement, XeFG context recreation, resizes, provider changes and return from Off. Native DLSS hook/quality contracts and ReShade NR/HDR integration also pass. Evidence is under `build/optiscaler-audit-*`.

Gameplay pacing and normal FFXIV exit remain unconfirmed. Hidden DLSS-G tests validate lifecycle, not foreground interpolation. The sections below retain earlier build evidence and limitations; they are not acceptance results for 0.4.13.

# Repair build 0.4.10 â€” historical scope and evidence

This candidate is built in `build/XIVRender.addon64`. Deployment history and backups are under `deployments/`; installation does not constitute gameplay acceptance. The 0.4.9 source files changed for this repair were preserved under `diagnostics/fg-049-gameplay-20261028-2048/source-before-0410`.

## Actual 0.4.9 gameplay result

The user reported persistent DLSS-G stutter, poor XeFG behavior, periodic FSR FG stutter and a slow exit that required force-closing FFXIV. The stutter continued with the settings overlay closed. XeFG did not leave FPS permanently reduced after switching away in this run. Preserve that improvement without treating it as a pacing or shutdown pass.

The source recording and logs are archived at `diagnostics/fg-049-gameplay-20261028-2048`. Many slow frame intervals include time outside the recorded vendor Present and latency-sleep calls. The old recording cannot attribute that time to a specific game/ReShade stage. FSR's approximately 548 ms outlier coincided with NR initialization; that does not explain its repeated shorter stalls. A later XeFG multiplier change coincided with a 3.74-second Present. The old recording ends without an explicit shutdown marker, so its zero unfinished Present calls never certified orderly exit.

Two NVIDIA Streamline crash dumps are preserved in that archive's `streamline-crashes` directory. The first is an execute access violation from a cached NGX model into an address absent from the mapped-module list. Its offset and logging-call arguments are consistent with a callback into an unloaded `sl.common` image. The second contains an exception during the subsequent Streamline retry. These support a callback lifetime defect; they do not establish the cause of every periodic stall or the forced exit.

## Changes in 0.4.10

- During Streamline device binding only, replace its NGX logging callback with a host-owned callback. Match the binding thread and exact Streamline project ID; leave foreign initialization unchanged. Disable the init detour immediately after binding. Keep the callback's code, driver-core image and disabled trampoline resident for process lifetime so cached callbacks and in-flight foreign forwards remain valid. This retains no FG device, swapchain, model or worker context.
- Supply XeFG's documented `frameRenderTime=0` automatic timing value. The former estimate excluded scheduler sleep and was not the complete frame interval. The CPU estimate remains diagnostic data, not the SDK timing input.
- Record native Framework/renderer work, ReShade effects/callbacks, wrapped output Present, native DLSS release and NR/output/presenter shutdown. A terminal marker distinguishes completed recording shutdown from an abruptly ended trace. The analyzer separately reports inter-Present intervals, phase timings and incomplete scopes.

The callback interception has regression coverage for cached callbacks across four retirements, exact restoration of init bytes, immutable caller input and foreign initialization. The analyzer verifies that cheap Present calls can coexist with a long frame interval and that an incomplete shutdown remains visible.

## 0.4.10 validation

The final build passed all 20 automated suites (`build/repair-0410-final-build.log`) and all three Python analyzer tests. Hardware checks with the installed ReShade and REST passed both NR runtimes/live controls (`repair-0410-nr-reshade.log`), HDR composition/resize/teardown (`repair-0410-hdr-reshade.log`) and twelve output/provider phases (`repair-0410-output-reshade.log`). The output recording contains four successful callback replacements, four detour-disable completions and a clean terminal marker, with no record loss, parse errors or unfinished calls (`repair-0410-output-analysis.json`).

The 650-frame settings/provider stress test and the combined test with 630 steady two-pass NR frames also passed (`repair-0410-fg-stress.log`, `repair-0410-nr-handoff.log`). Both recordings ended cleanly, with no record loss, parse errors or unfinished calls. NR reported no new omissions, nonfinite RGB or alpha errors. XeFG and FSR reported generated frames; the hidden window did not require DLSS-G interpolation. DLSS-G device binding still took approximately eight seconds, and first activation had approximately 1.2-second Present outliers. These transition costs remain.

NGX feature-cache lookup/shared-memory-open failures, Streamline plugin-discovery/duplicate warnings and the GetState synchronization reminder remain preserved in the recording. Successful tested initialization does not make these messages disappear. The NR/HDR probes still print NVIDIA's `[CDataFile::Save] No filename has been set` cleanup message. Hidden hardware tests cannot establish focused DLSS-G generation, FFXIV frame pacing, or a normal FFXIV exit.

The regular gameplay stalls and forced exit remain unresolved until a new FFXIV run verifies behavior and the expanded recording identifies any remaining delays. Existing REST, HUD isolation, presets and settings must be preserved during deployment.

## Prior 0.4.9 implementation and synthetic evidence

The remainder records the preceding build's changes and tests. Its predictions were superseded by the actual gameplay result above. The original source snapshot is `repair-backup-20261029`.

## Findings from actual gameplay logs

The local `diagnostics/fg-046-20261028`, `fg-047-20261028` and `fg-048-20261028` snapshots contain repeated Streamline frame-timer resets after frames exceeding 100 ms, often roughly two seconds apart. In the 0.4.7 session inside `fg-048`, ordinary FG-off presentation remained around 23 FPS with effectively zero latency-sleep time and roughly 24â€“42 ms average Present time. This locates the persistent delay in presentation; it does not establish XeLL sleep as the cause. The most recent installed session had no accepted native captures and cannot validate interpolation.

The old SDK callback overwrote a status string, so periodic summaries could report zero failures while Streamline emitted warnings. Those messages now persist independently in [always-on recordings](FG_DIAGNOSTICS.md).

## Implemented repairs

- Temporary DLSS-G input gaps retain internal resources and the last valid dimensions. Previously Off released resources, causing reallocation when the next valid frame resumed. NVIDIA documents that transition as a stutter source. Multiplier/dynamic/target edits stay on the active SDK.
- Provider handoffs now destroy the SDK session/context and private presentation device. The previous design retained Streamline common/Reflex state and pinned XeFG patches. XeFG hook/capability bytes now restore after context destruction and refuse to overwrite foreign edits.
- Native DLSS/DRS is an explicit default, independent of model controls; automatic mip bias is opt-in. Native guide subrects and jitter remain available for depth and FG. Existing saved quality IDs are preserved.
- SDR/PQ10/scRGB16 outputs can change while retaining ReShade's original game buffers. Scene HDR commits after successful output initialization; the native DLSS feature rebuilds when the committed input domain changes. Failed output requests retain the previous transfer function.
- The supplied pinned SM75/SM86 bootstrap is staged and selected by the rendering adapter's LUID/CUDA architecture. It is initialized before Streamline with host-owned controls. Its exact DLL hash is verified.

These are demonstrated code/lifecycle defects and repairs. The periodic foreground DLSS-G stutter and permanent in-game slowdown are **not yet confirmed resolved** by gameplay evidence.

## Validation and its limits

The build passes 19 automated suites, including persistent concurrent diagnostic capture, UTF-8/escaping, visible writer failures and recovery. Two Python analyzer tests verify warnings survive normal status/rotation and that malformed/lost/incomplete evidence is not considered clean. GPU tests additionally exercise actual SDKs, native DRS subrect changes, output resizing, provider/latency changes, real two-pass NR continuity and ReShade/REST integration.

The final combined NR handoff run (`repair-final-nr-fg-handoff.log`) completed 630 steady two-pass NR frames with no new NR omissions/failures, finite RGB and preserved alpha. XeFG and FSR produced generated-frame observations. Streamline initialization during handoff took several seconds; this remains a one-time transition cost. The recording had zero dropped records, parse errors or unfinished Present/sleep/handoff calls.

The six-cycle `xefg_lifecycle_probe` compares every executable-section byte against its pristine snapshot after restoration, checks module unloading, and verifies refusal to overwrite a simulated foreign hook. This supplements actual SDK context-destruction tests; it does not simulate Intel worker concurrency.

| Validation | Evidence under `build/` | Result |
| --- | --- | --- |
| Final C++ build and 19 suites | `repair-final-validation-build.log` | Pass |
| Six XeFG exact-byte restoration/unload cycles | `repair-final-xefg.log` | Pass |
| 650-frame SDR stress through production Output | `repair-final-fg-sdr-stress.log`, `sdr-stress-analysis.json` | Pass |
| 650-frame PQ stress through production Output | `repair-fg-settings-stress-2.log`, `pq-stress-analysis.json` | Pass; before final teardown-result logging additions |
| 630 steady two-pass NR frames across provider handoffs | `repair-final-nr-fg-handoff.log`, `final-nr-handoff-analysis.json` | Pass |
| Both NR runtimes and live host controls with ReShade | `repair-final-nr-reshade.log`, `nr-reshade-passed.json` | Pass |
| HDR composition, PQ/scRGB outputs and resize with ReShade/REST | `repair-final-hdr-reshade.log`, `hdr-reshade-passed.json` | Pass |
| Twelve output/provider phases with ReShade/REST | `repair-final-output-reshade.log`, `output-switch-reshade-passed.json` | Pass |

The first stress run is retained as `repair-fg-settings-stress.log`: its deliberately missing capture failed the camera-cohort assertion. The corrected test supplies an invalid guide while still consuming that evaluation's camera, matching the production failure path; it does not relax the assertion.

The corrected PQ recording contains two slow initial DLSS-G activations (1.17/1.39 seconds). During setting edits and gap recovery, subsequent valid-frame Present calls stayed below 0.68 ms in this hidden workload. Following direct DLSS-G â†’ XeFG â†’ FSR â†’ Off transitions, mean Present time was about 1.17/0.26/0.24 ms respectively. SDR also completed the sequence without a persistent 24 FPS-style Present delay. No recurring 100 ms frame-timer-reset warning, API failure, record loss or unfinished call appeared in these recordings. Vendor plugin discovery/duplicate warnings and the GetState synchronization reminder remain recorded; GetState calls are serialized with Present. The ReShade NR/HDR probes still print NVIDIA's `[CDataFile::Save] No filename has been set` cleanup message. None of these results certifies foreground interpolation or gameplay frame pacing.

Hidden probes cannot establish focused DLSS-G generation or FFXIV smoothness. The available NVIDIA system reports SM120; RTX 3080/SM86, SM75, Ada and Radeon acceptance remain outstanding. Anti-Lag availability is reported accurately on unsupported hardware.

## Outstanding requirements

SM75/SM86's external compatibility module has no safe unload contract and remains resident; complete removal of its opaque hooks is not implemented. The Ada MFG unlock, FG model-preset overrides, NR pre-SR generation and ViT bottleneck reuse have not been ported. FSR currently provides 2X, not 3X+. Those saved/visible requests must not be mistaken for implemented behavior. SDK and OS/hardware capabilities still constrain available combinations.

Final acceptance requires the exact staged build in FFXIV with foreground DLSS-G setting edits, DLSS-G â†’ XeFG â†’ FSR â†’ Off â†’ DLSS-G, native DRS and fixed DLSS presets, SDR/PQ/scRGB where supported, NR off/on/multipass, and inspection of all recorded warnings and timing windows. Current synthetic passes do not replace that acceptance.
