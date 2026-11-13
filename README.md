# XIVRender

Current development pre-release: **0.4.60**. See [repair status](docs/REPAIR_STATUS.md) for changes and validation limits.

A standalone Windows x64 ReShade addon for Final Fantasy XIV. This is a new source tree, not an OptiScaler proxy or a renamed OptiScaler DLL. The rendering migration is in progress.

## Installation package

See [installation instructions](packaging/INSTALL.md) and [component distribution status](packaging/DISTRIBUTION.md). `tools/package-release.py` creates a verified manual-install runtime ZIP with REST and its FFXIV configuration. It includes `nvngx_dlss.dll` beside the addons for native game startup, as well as the identical private runtime copy. Users install ReShade separately. The ZIP contains a README and required notices; development tools, miscellaneous documentation, source archives, third-party shader packs and presets stay out of the installation tree. The README links the exact corresponding source revision. The complete proprietary-runtime ZIP is not automatically uploaded as a public release asset.

## 0.4.46 - HDR colour preservation

The HDR scene and output paths now preserve signed wide-gamut colour. A BT.2020 conversion around native DLSS avoids the model's negative-channel clipping, then returns to the existing colour space for NR and composition without another persistent texture. PQ and scRGB share BT.2020 saturation/vibrance grading with hue-preserving gamut bounds, including the FG input path. Identity ReShade effects retain HDR channels absent from their SDR reference. See the [layer audit and OptiScaler comparison](docs/HDR_COLOUR_0446.md) for test evidence and the remaining SDR compatibility limits of effects, UI and previews. Affected-user visual comparison remains pending.

## 0.4.45 - Optional logging

The bottom of the XIVRender window now has an **Enable logging** checkbox. It takes effect immediately; **Save settings** persists it as `[general] logging=true/false`. Logging remains enabled by default for existing installations. Disabling closes XIVRender.log, stops forwarding the main addon's messages to ReShade, drains and closes the detailed FG writer, and suppresses XIVRender timing trace events. Enabling resumes logging in a new uniquely named FG session while retaining previous logs. Other components retain their own logging policies.

Logging-only changes do not reconfigure rendering or reset DLSS/NR/FG. The build passes all 26 automated suites and the native DLSS startup contract. Focused checks cover persisted settings, disabled startup, live off/on under concurrent logging, file closure, session preservation, and the existing NGX logging callback contract. Full final-build hardware and gameplay acceptance remain pending.

## XeFG 6X and DLSS-G 0.4.44

When the output cap controls presentation spacing, XeFG 6X balances its interpolation work across two GPU batches so the remaining generated images can meet their display deadlines. The other XeFG multipliers retain their existing dispatches. DLSS-G uses the native Reflex output cap, receives an explicit HDR UI opacity mask, and clears its previous-camera transform on a temporal reset. Settings, presets and existing shaders are preserved. Gameplay validation remains pending; see [validation details](docs/FG_PRESENTATION_0444.md).

## XeFG GPU cadence 0.4.43

XeFG now measures completed producer GPU timestamps and applies one output clock to every native phase, including the first interpolated image and final real image. This addresses uneven spacing under GPU backpressure. Native fence dependencies and image order remain intact. New checks cover long runs, changing load and multiplier, output caps and generated image content. Gameplay and panel VRR remain unverified; see [validation details](docs/XEFG_PACING_0443.md).

## UI protection, XeFG 6X and VRR limits 0.4.42

The user accepted 0.4.41 moving-object quality and FSR 5X/6X. This candidate makes HUD isolation unconditional, composes native UI after FSR interpolation to protect opaque and translucent panels, extends the verified XeFG runtime and pacing to 5X/6X, and adds a maximum output FPS slider with an Auto VRR limit button. Controlled image and presentation tests are distinct from gameplay acceptance and active panel VRR. See [validation details](docs/FSR_UI_XEFG_VRR_0442.md).

## FSR moving objects and 5X/6X 0.4.41

The user accepted 0.4.40 as a tremendous improvement in FSR MFG motion. This candidate extends the native UI-coverage alignment to REST/HDR output, preventing small late world-colour differences from becoming false UI fragments on moving objects. A controlled object test fails contrast/area checks before the correction and passes afterward. Enabler now receives current-to-previous camera transforms; a separate object/camera test showed no measurable quality change from that correction alone. The installed runtime advertises five generated frames, so the addon now exposes 5X/6X, with output images allocated on demand and surplus retired images released after lowering the multiplier. Gameplay ghosting improvement and higher-factor smoothness remain pending. See [validation details](docs/FSR_QUALITY_0441.md).

## FSR image-content repair 0.4.40

The 0.4.39 run completed without the previous startup failure, but the user reports higher FSR multipliers look no smoother or worse. The missing regression is image content after post-processing: a mismatch between HUDless and finished scene colour causes Enabler to replace interpolated motion with the real frame. A production HDR/REST test reproduces repeated motion positions on the old build and correctly spaced 3X/4X positions after matching the HDR scene/reference/effects composition. A native UI-mask fallback aligns uncovered scene pixels when REST is unavailable. Other providers, frame pacing, shader files and settings are unchanged. Controlled motion and stationary-UI checks are now installation gates. Gameplay confirmation remains pending; see [the investigation](docs/FSR_CONTENT_0440.md).

## FSR startup repair 0.4.39

The 0.4.38 game run exited with a device-removal error from the FSR display worker shortly after NR became active. Its timing matches the old three-second timeout, which could fabricate that error; the private device reason was not recorded. A healthy 3.5-second fence dependency reproduces the old fatal failure. The repaired worker checks the actual device status, allows bounded startup recovery, preserves timeout/error codes, and never releases failed output groups for reuse. The unproven high-priority queue and waitable swapchain changes are reverted; the two-group queue and early backpressure remain. New acceptance covers cold NR activation during FSR, recovery past the old deadline, and failed-resource ownership. The exact live GPU stall trigger is not established; startup and FSR smoothness remain subject to gameplay confirmation.

## FSR queue latency 0.4.38

FSR MFG now limits its output queue to two complete groups and waits for capacity before game simulation/input sampling, while retaining the protected producer-side wait. This reduces frame age and removes one group of large output textures. Its display queue requests supported high GPU priority with a normal-priority fallback. The private swapchain follows AMD's waitable creation flag, preserved across resize. Dynamic controls remain available. These are latency/presentation improvements, not a claim that FSR 4X matches DLSS-G 4X; gameplay smoothness remains unresolved pending the combined test.

## FSR multiplier controls 0.4.37

The user confirms Enabler 2X now feels roughly identical to classic FSR 2X. The latest recording also exposes a UI bug: Dynamic frame generation remained enabled after switching to FSR, but its checkbox was hidden there. Selecting 2X did not override automatic 4X, making the later multiplier comparison misleading. The FSR MFG page now exposes Dynamic controls, identifies Automatic/Manual mode and the active factor, and explicit slider changes switch to Manual. The 0.4.36 pacing implementation is unchanged. Fixed 3X/4X gameplay acceptance remains pending.

## FSR MFG GPU cadence repair 0.4.36

The user reports no gameplay improvement from 0.4.35. Its latest game recording shows compressed generated-frame groups followed by long gaps: the CPU cadence estimate subtracts queue waiting even though that time is part of actual GPU-limited production. Enabler now measures completion intervals with per-group GPU timestamps and paces the whole group from that interval. A GPU-backpressure regression reproduces the old uneven spacing and passes with the repair at essentially unchanged throughput. Gameplay acceptance remains pending; see [the investigation](docs/FSR_MFG_PACING.md).

## FSR MFG cadence repair 0.4.35

The user confirmed partial improvement in 0.4.34, but classic FSR 2X remains smoother than Enabler 2X. Enabler now filters short-term cadence jitter, excludes reset/setup intervals, uses a bounded precision wait at presentation deadlines, and removes a redundant CPU wait for interpolation completion. GPU fences still protect input reuse, output groups, resize and shutdown. These changes target pacing, not interpolation order. Gameplay acceptance remains pending; see [the investigation](docs/FSR_MFG_PACING.md).

## FSR MFG pacing repair 0.4.34

The user reports Enabler 2X is less smooth than classic FSR 2X and 3X/4X add no perceived smoothness despite higher reported FPS. The recording shows long presentation gaps followed by sub-millisecond submissions. A dedicated presentation queue now waits only for its frame group, and deadlines follow actual submissions after copies complete. Queue-starvation and catch-up-burst regressions fail before and pass after. Interpolation order is unchanged. Gameplay acceptance remains pending; see [the investigation](docs/FSR_MFG_PACING.md).

## Pre-release audit 0.4.33

The user accepted 0.4.32 in-game: preview shaders work and no bleed-through was observed. This candidate preserves that rendering and hardens preview resource retirement, concurrent NGX shutdown, screenshot error recovery, Unicode runtime paths and installation rollback. See [the audit](docs/PRE_RELEASE_AUDIT.md) for evidence and remaining limits.

## Repair build 0.4.32

The user confirmed the preview toggle crash is resolved. This candidate calibrates ordinary preview AO/IL depth to the compact character-view range, while retaining iMMERSE's working guide scale. It also rejects a single residual R8 HDR-mask code that can otherwise amplify into faint world bleed. Existing shader sources and user presets/settings remain untouched. See [the combined test](docs/FIRST_TEST.md) and [evidence and limits](diagnostics/preview-depth-20261031/ANALYSIS.md).

## Native ReShade guides

Enable **Native ReShade guides** and automatic ReShade depth in XIVRender, then put **XIVRender native guides** before consuming effects in the preset. Install both `XIVRender_Guides.fx` and `XIVRender_Guides.fxh` alongside the free standard `ReShade.fxh`. **RTGI and iMMERSE Pro are optional.** Native game DLSS must be active to capture motion; FG and NR need not be enabled.

The provider writes the common `texMotionVectors` texture for compatible free effects and exposes a public header for motion, linear depth, reconstructed normals and estimated albedo. Installed iMMERSE interface headers are detected automatically and their shared buffers remain supported. Different shader interfaces need adapters; this does not automatically connect arbitrary texture names or conventions. Disable competing motion providers, Launchpad and ImmPad. No third-party shader source is modified or bundled. See [the guide interface](docs/NATIVE_GUIDES.md) for setup, units and limitations.

**Automatic RTGI DLSS scale** is enabled by default. When iMMERSE RTGI is detected, XIVRender supplies its [documented compatibility definition](https://guides.martysmods.com/shaders/immersepro/rtgidiffuse/#dlssfsrtaau-compatibility) from the measured fixed DLSS ratio and synchronizes shared-effect overrides. Fixed quality changes trigger one effect reload after settling. Native DRS keeps the temporal compatibility path enabled at scale 1.0 on a stable output grid while automatic depth and native motion track the changing crop; this avoids per-frame recompilation but may cost more RTGI time and memory. No shader source changes are required. Disable the checkbox to retain manual control. RTX 40/SM89 MFG compatibility also activates automatically; the overlay and diagnostic log report the selected path.

## Repair build 0.4.10

The 0.4.9 gameplay test still had regular DLSS-G/FSR stalls, poor XeFG pacing and a forced exit. The user confirmed that the stalls persisted with the settings overlay closed, and that XeFG no longer left FPS permanently reduced after switching away. These are separate results.

This candidate gives Streamline a host-owned NGX logging callback that survives provider unloading, and uses Intel's supported automatic frame timing instead of the CPU-only XeFG estimate. Recordings now time the native game loop, renderer, ReShade and shutdown, and explicitly identify an incomplete exit. These changes do not establish that gameplay stutter or the exit hang is fixed. See [repair evidence and validation limits](docs/REPAIR_STATUS.md).

### Changes retained from 0.4.9

The default is now **Game / native DRS**, with automatic mip changes off. Quality overrides are explicit choices; model hints, NR, FG and automatic depth no longer claim the game's resolution policy. Existing saved quality IDs keep their meanings. Choose Game / native DRS to restore native sizing in an existing configuration.

SDR, PQ10 and scRGB16 can now switch through the private presentation output while the game and ReShade retain their original buffers. Scene HDR commits with the successful output transition and the native DLSS feature rebuilds on the render thread when its input domain changes. A rejected transition retains the previous output's transfer function.

The supplied SM75/SM86 compatibility package can be prepared with `tools/prepare-sm86-runtime.ps1 -Archive <zip>`. The bootstrap identifies the rendering adapter by LUID, verifies the pinned DLL, and requests host-owned controls before initialization and Streamline startup. The installer includes this private runtime. This is a port of the missing bootstrap, **not an RTX 3080 hardware acceptance result**.

FG handoffs now destroy the preceding SDK owner and private presentation device, including verified restoration of XeFG's capability/pacing patches. Brief missing-input suspensions retain DLSS-G allocations. Multiplier and dynamic-target edits apply to the active SDK without restarting it. Always-on JSONL recordings preserve SDK warnings, individual frame timings and teardown results; see [diagnostics](docs/FG_DIAGNOSTICS.md).

See [docs/REPAIR_STATUS.md](docs/REPAIR_STATUS.md) for the verified repairs, test evidence and outstanding requirements. This development build has not completed FFXIV gameplay validation.

## Current milestone: native DLSS, multipass Neural Rendering, scene HDR and frame generation

The development addon builds as `XIVRender.addon64`. Implemented components are native FFXIV DLSS quality requests and live model recreation, frontend menu scaling, native raster/queued-packet jitter alignment, live automatic mip bias, normalized ReShade depth, persistent settings, validated executable signatures, and a coherent NVIDIA runtime manifest validator.

Live model changes request the game's own feature recreation. The overlay reports a pending model request until a new native DLSS feature actually receives the hint. Neither that hint nor a successful SDK return proves which model NVIDIA finally selects; validate the visible result in-game.

Version 0.1.3 adds controlled login/character-selection scaling. A separately validated GameMain state family limits the temporary scaling policy to the unloaded frontend, and the native gate is restored at main Present. Login/logout transitions and same-quality model changes have focused regression coverage.

Version 0.1.4 also recognizes the native ready-lobby state seen in the 0.1.3 log. Live model switching and login/character-selection scaling were confirmed in-game.

The native DLSS adapter never creates a second private world DLSS model. FFXIV and NGX continue owning handles and temporal history. Its mock runtime tests verify that changing a request does not allocate extra models during Evaluate.

Version 0.2.0 integrates single-pass SDR NR after native DLSS, live selection of both supplied compatibility models, 25–200% model-resolution requests and pause on focus loss. One shared GPU image set is reused across three fenced command slots. NR RGB changes are composed over clean DLSS detail while preserving original alpha; missing/failed/invalid processing retains the clean image. Normal frame processing uses GPU fences without CPU completion waits. The complete data path passes an isolated hardware test with both runtimes, live switching, 50% model resolution and focus pause/resume; game image quality and performance still need testing.

Version 0.4.0 adds a private D3D12 presentation path for DLSS-G up to 6X with Reflex, XeFG up to 4X with XeLL, and FSR FG 2X. All support SDR and 10-bit PQ HDR; FSR FG also supports 16-bit scRGB. AMD Anti-Lag 2 is enabled only when supported by the driver. Factors, off/on, and dynamic targets change live after initial setup; the presentation path requires a restart when first enabled. Version 0.4.1 adds live provider and latency-controller handoff once that path is running. See [FG ownership and validation](docs/FRAME_GENERATION.md). Controlled GPU tests report actual generated frames; this milestone still needs FFXIV gameplay confirmation.

Version 0.4.1 also distinguishes the game's native SR runtime from the private SR helper loaded by frame generation. The game test confirmed working DLSS and NR, but all FG providers remained at 1X and a DLSS-G off/on cycle froze the game.

Version 0.4.2 keeps one private presentation device and Streamline session through live provider changes. FG off/on pauses and resumes the existing output instead of rebuilding SDK/device state. Native NR and FG transactions on the shared D3D11 immediate context are serialized. The native adapter leases the actual Framework instance's Tick slot and accepts explicitly infinite camera projections whose unused far-plane storage is zero. New input counters distinguish timing, camera and image rejection. All 16 automated tests, exact-build NR/HDR regressions and hidden GPU lifecycle tests pass; the corrected native inputs and real-game FG still require an in-game test. Hidden XeFG and FSR tests verify generated frames, while background DLSS-G lifecycle tests do not claim interpolation.

The 0.4.2 game log then identified the remaining common FG blocker: every native camera was rejected because the fourth view-matrix column contains padding. Version 0.4.3 decodes the native XYZ transform with its implicit affine column, preserving the real projection and validating the meaningful basis. It also applies bounded NR command-slot backpressure instead of intermittently omitting NR and resetting its history when the CPU outruns GPU retirement. It retains the same three command slots and shared image bundle; a 250 ms retirement timeout latches a failure with clean presentation until retry rather than repeatedly blinking the effect. The optional `fg_probe --nr` mode exercises real two-pass NR immediately before FG, including provider changes, without sleeps or readbacks between steady frames. Native FFXIV generation still requires gameplay confirmation.

The 0.4.3 game test confirmed generation but reported ghosting and periodic old-frame stutters. Version 0.4.4 issues one Streamline token at simulation start, preserves it through rendering/Present, uses native DLSS-G dynamic MFG when supported, and ports the working fork's XeFG pacing-adjusted timing. All providers now enforce matching camera/image cohorts, monotonic native IDs and history resets after gaps, source changes or overwritten captures. No stale camera is paired with a new simulation ID. `fg_sequence_probe` audits the actual hidden native swapchain's numbered output and moving foreground via tiny GPU readbacks, detecting old-frame reversions beyond SDK counters. The user confirmed DLSS-G reaches 144 FPS in 0.4.4, resolving the earlier ceiling, but reported regular DLSS-G stalls, XeFG slowdown and near-every-frame FSR stutter.

Version 0.4.5 allows native DLSS/NR capture to prepare the next frame during SDK presentation/pacing. Two fence-retained HUDless/guide sets protect provider input, while the final image remains one scratch surface with an early copy fence. Provider transitions retain a separate presentation lifetime lock; returning from an older Present cannot clear a newer capture or its HDR metadata. ReShade depth metadata is cached until effects reload, and redundant NR device attachment no longer waits on an evaluation. The bounded extra FG input storage trades some VRAM for render/presentation overlap. A hidden controlled-stall probe tests overlap and cohort preservation, with an intentionally serialized negative control. Its results establish the concurrency correction; remaining game stutter and interpolation quality require another gameplay test.

Version 0.4.6 retains FG requests and native history through focus changes, independently of NR focus pause. Application latency queries can no longer consume or alter a private provider's pacing signals. Turning FG off now retires the vendor output and uses ordinary presentation on the same private device; the cached Streamline session remains. XeFG enable/factor calls occur only on changes. FSR gets consecutive local SDK IDs and asynchronous presentation counts are measured over a window, with separate real/presented FPS. Periodic CPU timing, GPU/process memory and teardown-failure telemetry support the remaining in-game slowdown investigation. Four hidden 4K provider cycles did not reproduce the large reported VRAM spike or long-term slowdown; a small handle/driver-allocation rise remains unclassified. Controlled results do not establish final FFXIV smoothness or guarantee background interpolation under every SDK/OS policy.

The 0.4.6 game test still failed: dynamic DLSS-G at 4X looked smooth, manual 6X stuttered, XeFG 4X collapsed to roughly 6 real/24 presented FPS, and ordinary output remained near 24 FPS after FG and NR were disabled. The log showed about 32 ms inside ordinary Present, without a recorded out-of-memory or SDK teardown failure. Version 0.4.7 unloads the DLSS-G feature during provider handoff while retaining the SDK/device and Reflex/PCL, ports the fork's XeFG multiplier transition, and keeps latency reduction independent of the FG checkbox. "Keep latency reduction enabled with FG off" defaults on; the existing `reflex` configuration key is retained. Fixed-ratio DLSS no longer sets DLSS-G's `eDynamicResolutionEnabled` input-resolution flag; native dynamic-MFG selection remains separate. New Present request/fence telemetry helps distinguish remaining presentation waits. These changes still require gameplay confirmation; earlier synthetic passes did not resolve these reported failures.

**NR bottleneck reuse / PreSR, HDR capture, REST HUD isolation and preview upscaling are still being ported.** Native NR currently uses the selected runtime's default kernels; no FP8 override is claimed. The overlay identifies unavailable features, and saved requests are not capability claims.

Version 0.2.1 corrects the ReShade device-wrapper identity mismatch that blocked NR initialization in the first game test. The original failure was reproduced with genuine ReShade outside FFXIV, and the corrected pipeline passes with ReShade through 4K, including live versions and failed-generation retry. The original standalone tests did not expose this integration failure. See [the NR correction and evidence](docs/NATIVE_NR.md).

Version 0.2.2 queues UI disable/retry requests for processing beside native SR on the render thread. The first character-selection run confirmed recorded NR applications but reported a crash on disable; the exact crash remains unverified. The install check now also exercises the actual NR host with separate UI/render threads, including rapid off/on and live model changes.

Version 0.2.3 retains those thread improvements and separates the NR compute device from ReShade's game-device callbacks through Microsoft's independent device factory. The 0.2.2 crash package shows legacy REST using the private D3D12 device's destruction to free globally cached D3D11 group buffers. A test observer confirms that the new path emits no private device lifetime events to ReShade addons, while NR still executes with installed REST present. Factory/driver support is checked at runtime; unsupported systems keep clean DLSS. No REST or Dalamud settings are modified.

Version 0.2.4 restores Standard/Natural/Cinematic profiles, preset hints 0–3, intensity/structure/tone/skin-mask tuning, independent later-pass profiles (up to eight passes), feedback, effect visibility/detail/colour strength, approximate skin/environment controls, peripheral compression, and eight NR-only save/load slots. Later passes inherit pass 1 by default with local tone zero to avoid compounding it. Preset hints are forwarded but their visual effect remains runtime-dependent and unverified. Slider edits commit on release; model/profile/grid changes retire and recreate the private NR generation without touching native DLSS.

Multipass uses independent native feature handles and parameter blocks in one model session, one reusable FP16 feedback texture, and fence-retained per-frame descriptors. Peripheral compression transforms color, depth and motion endpoints consistently and inversely maps the residual over the untouched original DLSS detail. Admission estimates include each pass and the scratch image; these estimates cannot guarantee allocation success under every driver/workload. NR-only profiles live in `XIVRender/profiles/NR-1.ini` through `NR-8.ini`, never altering runtime selection, enabled state, focus pause or other rendering features.

Version 0.3.0 integrates the RenoDX FFXIV scene shaders in a parallel FP16 branch before native SDR clipping. Native DLSS receives linear HDR with the HDR creation flag; its private output/history is separate from NR and the SDR compatibility image. Both NR model-input choices compose edits back onto the retained HDR scene. Legacy ReShade effects and its overlay still receive SDR, followed by one HDR presentation in either 10-bit BT.2020/PQ or 16-bit scRGB. Native UI transmittance masks prevent retained world highlights bleeding through opaque UI. Startup HDR/output changes require a restart; brightness/colour and NR input controls apply live. See [HDR design and test limits](docs/NATIVE_HDR.md). This milestone is awaiting in-game confirmation.

Version 0.3.1 corrects HDR activation with FFXIV's native two-buffer discard swapchain. Only buffer 0 is accessible even when its descriptor counts two; the previous wrapper tried to acquire buffer 1 and fell back to SDR. The corrected path passes both counts and both HDR output formats under ReShade/REST, and GPU tests verify live HDR controls. Current vendor FG guides require 10-bit HDR10/PQ rather than FP16/scRGB; internal FP16 processing remains separate. Game HDR confirmation is still pending.

Version 0.3.2 isolates the never-presented SDR compatibility swapchain on a separate hidden window. It no longer competes with the HDR display chain for the game HWND, including if a driver promotes presentation to flip mode. Both HDR formats, both native buffer counts and client-based resize pass the ReShade/REST hardware test; gameplay confirmation is pending. FG remains deferred.

Version 0.3.3 normalizes ReShade/native D3D11 identity at the HDR input boundary. The exact wrapped-context failure from 0.3.2 is reproduced and corrected; integrated scene-capture/preparation/conversion tests now cover that boundary and all four full-resolution output corners. Actual game scene recognition and native DLSS evaluation still require confirmation.

The existing OptiScaler checkout, DLLs, configuration and pending changes were not replaced. Do not enable two native upscaler controllers together. This build is staged for a controlled DLSS/depth/NR test; it is not a complete replacement package.

Version 0.3.4 adds deferred-context scene/UI capture. HDR metadata follows command-list execution, with resource retention for cached lists and once-per-frame UI mask clearing. The previous game run confirmed native HDR DLSS but no real scene capture; the new path has controlled ReShade/REST coverage and awaits game confirmation.

## Build

Use Visual Studio with Desktop C++ and Windows SDK support, CMake and Ninja. `tools/prepare-runtime.ps1` extracts the pinned official SDK to the private runtime and build-only header cache; it can also extract the supplied NR archives without touching the game. Set `NGX_SDK_DIR` to the include directory of your licensed NVIDIA NGX SDK, then run `tools/build.cmd` in a developer command prompt. Proprietary NVIDIA SDK headers and runtime DLLs are not part of the source distribution.

The build runs the CTest suite. Tests cover settings transactions, PE/signature negative cases, runtime coherence, real WARP depth and sampler state, actual MinHook interception of a fake NGX DLL, typed parameters and direct NR ownership/failure paths. The fake DLLs under `build/fixtures` are test fixtures and must never be installed in the game.

`build/signature_tests.exe <absolute path to ffxiv_dx11.exe>` performs a read-only check against an installed executable. The resolver has no fixed-RVA fallback. Before installing hooks it also verifies live instructions against that same executable file. Changes to structure layouts can still require an addon update; unique signatures do not guarantee compatibility with every future patch.

## Runtime layout

The production runtime directory is `<addon folder>/XIVRender/runtime/`. Streamline core plugins come from one official SDK bundle. NGX model versions are tracked independently. The read-only manifest validator accepts coherent older versions, but development targets official Streamline 2.14.16 with DLSS/DLSS-G 310.9.16.0. Both NR choices are compatibility-patched models: **310.9.16 is the default; 310.8 is the alternative**, stored separately under runtime/nr/. The direct NR caller shim has passed isolated GPU evaluation and same-process version-switch tests, independently of Streamline's secure model loader. Single-pass NR was confirmed working in-game through 0.2.3; 0.2.4 extends its controls and multipass processing. See [native NR evidence and ownership](docs/NATIVE_NR.md).

Native DLSS detection also recognizes NVIDIA cache replacements through the original filename metadata and snippet-specific exports. It does not hook the public NGX core as a second copy of the same SR evaluation. Ambiguous or already modified entry points leave addon controls unavailable instead of patching through another owner.

The final package will choose the bundled runtime explicitly at initialization. Merely placing DLLs in that directory does not switch the game's native SDK or activate Streamline. The first native-adapter milestone observes the SR runtime FFXIV actually loaded.

## Configuration and interface

`XIVRender.ini` is saved beside the addon, independently of OptiScaler and ReShade preset files. Save writes a temporary file and atomically replaces the last valid configuration. Invalid numeric/enum values revert to defaults on load and cannot overwrite a valid file on save.

The ReShade overlay exposes only active controls. Native DLSS must be enabled in FFXIV. Quality changes use the renderer's native cache invalidation path, not just NGX metadata. Automatic mip bias follows measured input/output dimensions; comparison, min/max, mipless UI, zero-bias and positive-bias native samplers retain their original behavior. ReShade effects run without the world sampler override.

Automatic depth supplies only the active scene region, with allocation padding removed. It preserves existing manual depth transforms and restores prior depth bindings after effects. It does not invent missing scene geometry or synthetic FG guides.

See [the migration matrix](docs/MIGRATION.md) and [architecture decisions](docs/ARCHITECTURE.md) for the remaining work and its runtime acceptance gates.

## 0.4.29 additions

Preview DLSS follows the main feature's HDR mode. An SDR preview feature was reproduced disrupting HDR preset-L main output despite successful evaluations. Preview colour now uses addon-owned SDR/linear conversion passes when HDR is active, preserving original alpha and returning SDR to ReShade/UI. Existing shader files are unchanged. The hardware test compares SDR and HDR main output across preview reopening and requires the old mixed-mode configuration to fail as a negative control. Gameplay confirmation remains pending.

The always-visible **Character preview DLSS** section beside the main DLSS controls exposes its enable switch and a **1-4 maximum instance limit**. The limit excludes the main scene. Disabling previews or lowering the limit retires affected resources safely. Fresh configurations default to preview DLSS off and a limit of one; existing settings are preserved.

## 0.4.28 additions

Repairs preview sampler-state leakage into the main scene, including logical identities after native state restoration. Preview cleanup now restores native rendering state as well. Tests cover main DLSS temporal output alongside preview reopening, plus sampler preservation with ReShade and REST loaded. The reported in-game aliasing still needs confirmation on this build.

## 0.4.27 additions

Repairs the preview-open crash by keeping REST's main-scene callbacks out of private preview runtimes. Validation now keeps REST and a real main swapchain alive alongside the previews; the old test's early REST unload is documented in [the crash analysis](docs/PREVIEW_CRASH_20261030.md).

Preview/portrait ReShade processing now has independent per-view depth, native motion and effect history. Effects run on the character texture before UI composition, and native alpha is restored afterward. Surrounding HUD is untouched by this path. Runtime count follows the preview DLSS limit, with no preview NR. PreSR flickering is accepted as resolved after the user's 16-bit HDR test; its rendering code is unchanged. See [current status](docs/MIGRATION.md) and [one-run test](docs/FIRST_TEST.md). Existing shader sources are not modified.

## 0.4.30 preview opacity repair

The native CharaView display shader now contributes to the HDR UI transmittance mask. This prevents retained world HDR lighting from leaking through opaque character previews while preserving native transparency, clipping, and portrait/UI blending. A GPU regression fails before the fix and passes afterward, including a sharp background lighting boundary. Existing shaders and settings are unchanged. Gameplay confirmation remains pending.

## 0.4.31 preview toggle and coverage repair

Preview rendering and retirement now respect shared-context ownership and reject cleanup nested inside native SR/NR/presentation or another preview operation. Disabled-preview service retries without blocking until it can safely retire completed resources. HDR UI coverage now uses the displayed preview texture, matching its upscaled/de-jittered alpha. Regressions failed before and pass after these repairs. Existing shaders and settings are preserved; exact gameplay crash/bleed resolution remains pending.

The private Direct3D compatibility runtime is prepared with `tools/prepare-d3d12-runtime.ps1` (also called by `prepare-runtime.ps1`). Run it before configuring a fresh checkout. Packaged releases include it under `XIVRender/runtime/d3d12`.
