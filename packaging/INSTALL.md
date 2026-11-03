# XIVRender 0.4.45

## Manual installation

1. Install **ReShade 6.8.0 with full add-on support** for FFXIV's DirectX 11 executable yourself. ReShade and third-party shader packs are not included.
2. Close FFXIV. Back up any existing XIVRender and REST files before replacing them.
3. Extract this ZIP into the **game** folder containing **ffxiv_dx11.exe**. The two XIVRender addons, **ReshadeEffectShaderToggler.addon64**, and **nvngx_dlss.dll** belong beside that executable; leave **XIVRender/runtime** intact. Back up an existing root **nvngx_dlss.dll** before replacing it. If upgrading an existing REST setup, keep your existing **ReshadeEffectShaderToggler.ini** instead of overwriting it unless you intend to reset its configuration. The bundled configuration provides the FFXIV HUD isolation groups without personal effect selections.
4. Start FFXIV, select **NVIDIA DLSS** in the game's graphics settings, then open ReShade (normally Home) and select **XIVRender** under Add-ons. Select your options and use **Save settings**.

There is no installer and no Python, PowerShell, or tools folder is needed. Existing XIVRender settings are retained; a fresh installation uses built-in defaults until you save. ReShade settings and presets are not included or replaced.

The root **nvngx_dlss.dll** is the DLSS library the game loads at startup. Keep both that copy and **XIVRender/runtime/nvngx_dlss.dll**: the private copy alone cannot restore native DLSS if the root copy has been purged. Both supplied copies are identical. Do not move any other private runtime DLLs into the game root.

Disable conflicting rendering replacements such as OptiScaler, its FFXIV Companion plugin, and an independent RenoDX HDR controller before using XIVRender. Hardware capabilities determine which features are available.

## Optional native guides for RTGI

Our **XIVRender_Guides.fx** is supplied under **XIVRender/optional-shaders**. It requires your separately installed iMMERSE interface headers: **iMMERSE/MartysMods/mmx_deferred.fxh** and **mmx_camera.fxh**. Once those are installed, copy the guide shader into your configured ReShade shader directory, normally **reshade-shaders/Shaders**.

Enable **Native guides for RTGI** in XIVRender and place **XIVRender native guides** before RTGI in your ReShade effect order. Disable Launchpad/ImmPad when using this provider. No Alive NEXT preset, paid iMMERSE Pro content, or other third-party shader pack is included.

## Logging

**Enable logging**, at the bottom of the XIVRender window, applies immediately; **Save settings** persists it. ReShade and vendor components control their own logs separately. Diagnostic analysis and development tools remain on GitHub.

## Version and notices

This is a development pre-release. The 26 automated suites and native DLSS startup check passed; final 0.4.45 hardware/gameplay acceptance remains pending. Further documentation is on [GitHub](https://github.com/SirenBrink/FFXIVRender).

Required license and attribution notices are retained under **XIVRender** and **XIVRender/runtime**. XIVRender is GPL-3.0-or-later; REST and other components retain their own terms. This local bundle includes supplied proprietary NR and FG components whose redistribution permissions have not all been established; see [component distribution status](https://github.com/SirenBrink/FFXIVRender/blob/main/packaging/DISTRIBUTION.md) before publishing the bundle.
