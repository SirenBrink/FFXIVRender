# XIVRender 0.5.8

XIVRender prefers the supplied `nvngx_dlss.dll` beside the addon for NVIDIA cached SR model requests. Keep that DLL in the game folder beside `ffxiv_dx11.exe`. The addon filters NVIDIA's public SR override setting queries inside the game process, while leaving saved NVIDIA profiles unchanged. Restart after installing; existing live DLSS handles are never migrated between model DLLs. A missing/unrecognized local DLL or late addon load is reported under Diagnostics and Copy rendering status.

## Manual installation

1. Install **ReShade 6.8.0–6.9.1 with full add-on support** for FFXIV's DirectX 11 executable yourself. ReShade and third-party shader packs are not included.
2. Close FFXIV. Back up any existing XIVRender and REST files before replacing them.
3. Extract this ZIP into the **game** folder containing **ffxiv_dx11.exe**. The two XIVRender addons, **ReshadeEffectShaderToggler.addon64**, and **nvngx_dlss.dll** belong beside that executable; leave **XIVRender/runtime** intact. Back up an existing root **nvngx_dlss.dll** before replacing it. If upgrading an existing REST setup, keep your existing **ReshadeEffectShaderToggler.ini** instead of overwriting it unless you intend to reset its configuration. The bundled configuration provides the FFXIV HUD isolation groups without personal effect selections.
4. Start FFXIV, select **NVIDIA DLSS** in the game's graphics settings, then open ReShade (normally Home) and select **XIVRender** under Add-ons. Select your options and use **Save settings**.

There is no installer and no Python, PowerShell, or tools folder is needed. Existing XIVRender settings are retained; a fresh installation uses built-in defaults until you save. ReShade settings and presets are not included or replaced.

The root **nvngx_dlss.dll** is the DLSS library the game loads at startup. Keep both that copy and **XIVRender/runtime/nvngx_dlss.dll**: the private copy alone cannot restore native DLSS if the root copy has been purged. Both supplied copies are identical. Do not move any other private runtime DLLs into the game root.

Disable conflicting rendering replacements such as OptiScaler, its FFXIV Companion plugin, and an independent RenoDX HDR controller before using XIVRender. Hardware capabilities determine which features are available.

## OBS Game Capture

Select FFXIV in an OBS Game Capture source. XIVRender supplies the composed game image at the real-frame rate. With 10-bit PQ output, set the source's 10-bit RGB color space to Rec. 2100 (PQ) for correct interpretation. Install both XIVRender addon files when upgrading.

## REST HUD capture

The ZIP installs **XIVRender_Hudless.fx** in **reshade-shaders/Shaders**. If you use a custom shader search directory, copy it there. If ReShade skips loading disabled effects and the marker is missing, load all effects once and enable the marker in your preset. Place **XIVRender HUD-less marker** last in the pre-UI REST group, after all scene effects. The bundled UI group allows all techniques. A custom group with an allowlist must include **XIVRender_Hudless**. Disable the old **OptiScaler_Hudless** marker if present. While generating frames, the **REST scene captures** counter should advance.

## Optional native ReShade guides

Copy **XIVRender_Guides.fx** and **XIVRender_Guides.fxh** from **XIVRender/optional-shaders** into your configured ReShade shader directory, normally **reshade-shaders/Shaders**. The free standard **ReShade.fxh** header must be installed. RTGI and iMMERSE Pro are **not required**.

Enable **Native ReShade guides** and automatic depth in XIVRender, then place **XIVRender native guides** before effects that consume its data. Native game DLSS must be active; FG and NR are optional. Disable other motion providers, Launchpad and ImmPad while using this provider. Free effects using the shared **texMotionVectors** interface receive native motion; effects with other interfaces need an adapter. The public header exposes motion, depth, normals and estimated albedo for shader authors.

If your iMMERSE interface headers are present, their shared guide buffers are also populated automatically. No Alive NEXT preset, paid iMMERSE Pro content, or other third-party shader pack is included. See the [guide interface documentation](https://github.com/SirenBrink/FFXIVRender/blob/main/docs/NATIVE_GUIDES.md) for conventions and integration details.

## Logging

**Enable logging**, at the bottom of the XIVRender window, applies immediately; **Save settings** persists it. ReShade and vendor components control their own logs separately. Diagnostic analysis and development tools remain on GitHub.

## Version and notices

This is a development pre-release. Gameplay validation on the reporting systems is pending. Further documentation is on [GitHub](https://github.com/SirenBrink/FFXIVRender).

Required license and attribution notices are retained under **XIVRender** and **XIVRender/runtime**. XIVRender is GPL-3.0-or-later; REST and other components retain their own terms. This local bundle includes supplied proprietary NR and FG components whose redistribution permissions have not all been established; see [component distribution status](https://github.com/SirenBrink/FFXIVRender/blob/main/packaging/DISTRIBUTION.md) before publishing the bundle.

Keep `XIVRender/runtime/d3d12` when extracting or updating. It contains Microsoft's Direct3D compatibility runtime used automatically when the system cannot provide XIVRender's private NR/FG device factory. No setting or system-wide DirectX replacement is needed. Its Microsoft license is included alongside the DLL.

Keep `XIVRender/fonts` as well. It holds Inter (SIL Open Font License, license file alongside), the optional menu font for the Modern layout (Appearance → Menu font). Without it, the Modern menu keeps ReShade's font.
