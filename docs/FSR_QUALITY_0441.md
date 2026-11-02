# FSR moving-object composition and 5X/6X (0.4.41)

The user accepted 0.4.40 as a tremendous improvement in actual gameplay. Residual unlocked-FSR ghosting is most visible on moving characters/objects. This candidate addresses one reproducible composition failure and extends the installed runtime's supported multiplier range. Gameplay acceptance of these changes remains pending.

## Moving-object composition

0.4.40 reconstructs the REST HUDless image with the same HDR reference and tone mapping as the real image. The native UI-coverage alignment was used only without REST. Small differences after REST capture could therefore still be interpreted by Enabler's colour-difference UI extraction as stationary real-frame content.

0.4.41 also aligns REST/HDR pixels whose native UI transmittance is exactly one. These pixels contain only the world, so their finished colour belongs in the HUDless source. Any pixel with UI coverage keeps its clean reconstruction. No colour-difference threshold, motion blur, sharpening, or real-frame replacement is added to the generated outputs. This reuses the existing compute pass and resources. SDR and other providers retain their previous composition paths.

A controlled moving-object fixture uses foreground/background depth and different motion, native render-resolution guides, a stationary UI rectangle, and a small late colour change on the object. Before alignment it fails object contrast/area preservation: the 3X generated images have 15,030 units of integrated contrast versus 15,480 for the real frame (about 2.9% lower). After alignment all three measure 15,480 with correct positions and zero partial edge pixels. Motion-phase, contrast/area, sharp-edge and stationary-UI checks also pass at 5X/6X. This particular fixture demonstrates colour instability rather than a measured geometric ghost trail. This reproduces a class of ghosting causes; it does not prove the user's remaining gameplay artifacts have the same cause.

## Camera history

The pinned runtime reads `DLSSG.ClipToPrevClip`; its previous absence supplied identity even during camera motion. The backend now computes current-clip to previous-clip from the native view/projection pair, commits history once after all phases of a successful real-frame evaluation, and resets it for discontinuities. Invalid transforms use identity and reset interpolation rather than forwarding non-finite values.

Matrix tests cover transform direction, reset and invalid-matrix recovery. A separate moving-camera/object sequence produced the same measured foreground area error and partial-edge count before and after this correction. It is a contract correction, not demonstrated ghosting improvement by itself.

## Higher factors and memory

The installed 4.9.0.15 runtime reports `DLSSG.MultiFrameCountMax = 5`: five generated images plus one real image. The addon previously imposed a 4X ceiling. It now caps at the runtime-advertised total, up to 6X, and dispatches phase indices 1 through count before presenting the real image. The runtime binary is unchanged.

Each of the two fenced output groups allocates only its requested number of generated images. Lowering the factor releases surplus images from retired groups; in-flight groups remain protected until presentation completes. At 4K, two extra RGBA8/RGB10 images in each group add about 126.6 MiB at 6X relative to 4X. Conversely, 2X no longer retains the old unconditional three generated images per group. Runtime-internal memory is separate.

The extended fixture visits 2X, 3X, 5X, 6X, then 2X and 6X again, with resize and focus transitions. Sharp 5X phases at a 12-pixel source displacement legitimately quantize by up to half a pixel; 3X/4X/6X use exact integer phases. Checks still reject repeated output, crossfades, lost contrast and warped stationary UI.

## Validation and installation

`tools/test-enabler.ps1` schema 8 requires extended-factor cadence/content, moving-object composition, actual native-output ordering, existing startup-stall and failed-retirement safety checks, HDR/NR and provider lifecycle checks. Installation checks the tested addon, probes and unchanged runtime hashes. Existing native DLSS, ReShade depth, HDR, NR, preview and rollback gates remain mandatory.

Local evidence is under `build/enabler-object-before*`, `build/enabler-object-after*`, `build/enabler-camera-before.log`, `build/enabler-camera-after.log`, `build/enabler-content-*.json`, `build/enabler-sequence-*.log` and `build/repair-0441-*.log`. Controlled tests are not gameplay or display-scanout measurements.

No existing shader, preset or user setting is intentionally changed. Do not publish until the combined gameplay comparison is accepted.

## Final local result

All 26 automated suites passed. Final hardware checks passed for 4K native guides/RTGI scale changes, NR/ReShade, HDR, output switching, Enabler schema-8 content/cadence/order/startup/retirement, Enabler/ReShade, native DLSS startup, actual preview DLSS, preview effects/depth, Ada gates and installation rollback. The first extended-cadence validator invocation stopped on a PowerShell argument-array error; after fixing the script, the Enabler suite and all remaining gates passed. Previously completed unaffected checks were retained.

Deployed 0.4.41 with all 46 installed file hashes verified, all 52 existing shader files unchanged, and identical settings/preset/protected-file hashes. Addon SHA256: `D18F3162FEB28C3564B7D87E28085F47B7A4D11B1CB7656A11452F9D5E2B6AB6`.

Rollback backup: `C:\Games\FF14\XIVRender\deployments\20261101-025709-254`. The game was not launched. Gameplay acceptance remains pending. Source preparation does not constitute a commit, push or release.
