# Native ReShade guide interface

`XIVRender_Guides.fx` is an addon-backed provider for ReShade effects. It does not require RTGI, Launchpad, ImmPad or iMMERSE Pro. The mandatory include is the free standard `ReShade.fxh`; install that through ReShade's standard effects package. Install both our `.fx` and `.fxh` files in the shader search path.

Enable **Native ReShade guides** and automatic depth in XIVRender, with the game's native DLSS active. Enable **XIVRender native guides** before all consumers in ReShade's effect order. Disable competing guide/motion producers. FG and NR are not required. Do not enable Launchpad or ImmPad at the same time.

## Existing effects

The provider writes full-output-resolution `texMotionVectors` in `RG16F`. Effects using that shared texture with current-to-previous normalized UV offsets can consume it without editing their source. This is the interface used by [MotionVectors.fxh](https://github.com/JakobPCoder/ReshadeMotionEstimation/blob/main/MotionVectors.fxh); its [motion estimator](https://github.com/JakobPCoder/ReshadeMotionEstimation/blob/main/MotionEstimation.fxh) searches the previous frame at the current UV plus the displacement. XIVRender implements its own producer and does not include that optical-flow implementation.

There is no universal ReShade guide interface. Shaders using a different texture name, encoding, direction, pixel-unit convention or an internal motion estimator require an explicit adapter or an upstream integration. Merely enabling the provider cannot override such shaders. Consumers must reject out-of-bounds reprojection rather than clamp invalid vectors into valid history.

## Shader authors

Include `XIVRender_Guides.fxh` and use these functions after the producer technique has executed:

| Interface | Meaning |
| --- | --- |
| `XIVRenderGuidesReady` | Native guide binding is valid this frame; discard temporal history when false. |
| `XIVRender::Motion(uv)` | Current-to-previous displacement in normalized output UV. Sample previous history at `uv + motion`. X increases right, Y down. |
| `XIVRender::LinearDepth(uv)` | Linear depth normalized by the configured far plane, with the addon's guide jitter correction applied. |
| `XIVRender::GeometryNormal(uv)` | Reconstructed view-space normal; visible flat surfaces face negative Z. |
| `XIVRender::DetailNormal(uv)` | Geometry normal with optional image-derived surface detail. |
| `XIVRender::AlbedoEstimate(uv)` | Screen-space RGB material estimate, not the game's material albedo buffer. |

Motion comes from the native renderer, resampled to the output grid with jitter removed. Missing native frames and reset/cut regions return `(2,2)` so the previous sample falls outside the screen. Native motion coverage has the same limitations as the game's motion data; it cannot reconstruct motion for objects the game omitted from those buffers. No guide is a guarantee of valid disoccluded history.

Normals and albedo are reconstructed from depth and finished scene color. Without iMMERSE, **Reconstructed normal vertical FOV** controls the projection estimate (75 degrees by default); it does not change the game camera. These estimates are not exact material/geometry exports and must not be treated as scene-linear HDR radiance. Native color/HDR rendering is unchanged.

The native binding still requires the provider technique to be enabled, even for a consumer that only calls `Motion`. The public header and producer must use consistent global definitions. Avoid including a second header that redeclares `texMotionVectors` in the same effect; existing effects may continue using their own motion header in their separate compilation units.

## Optional iMMERSE compatibility

When both `iMMERSE/MartysMods/mmx_deferred.fxh` and `mmx_camera.fxh` are in the include search paths, the provider also fills the installed iMMERSE shared motion, normal and albedo/depth buffers. It uses the installed headers' camera/depth/normal conventions to preserve existing RTGI behavior. Common `texMotionVectors` output remains available in this mode, so free and iMMERSE consumers can coexist.

Set the global definition `XIVRENDER_IMMERSE_COMPAT=0` to force the independent interface even if those headers exist. Otherwise discovery is automatic. This switch does not translate arbitrary iMMERSE versions or proprietary interfaces. No paid header, shader implementation or preset is distributed or modified.

## Previews and portraits

The enabled provider is retained before guide consumers when effects are mirrored to a private character preview, including presets containing only free effects. Each preview uses its own depth/motion binding and history. Processing remains inside the preview image; other HUD elements are excluded.

## Validation

`tools/test-preview-effects.ps1` includes an isolated free-only fixture with standard `ReShade.fxh`, our provider and an original consumer. It reads back motion, depth, normals and estimated albedo, checks independent view histories and verifies the surrounding HUD is unchanged. Its second path checks the user-installed RTGI preset without modifying those files. `tools/test-native-guides-free.ps1` additionally validates main-scene native bindings without any installed third-party shader search path.
