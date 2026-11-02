# XIVRender 0.4.45 installation

This is a development pre-release. The complete automated suite and native DLSS startup contract passed. The underlying 0.4.44 renderer passed hardware acceptance; 0.4.45 adds optional logging. Final 0.4.45 hardware/gameplay acceptance is still pending.

1. Close FFXIV and extract the entire ZIP into a temporary folder.
2. Run **Install.cmd**. Enter the FFXIV **game** folder containing **ffxiv_dx11.exe** when asked. Do not select the launcher or boot folder.
3. The installer verifies every payload, backs up replaced files under **game/XIVRender/backups**, and installs the addon and its private runtimes. Existing XIVRender settings, ReShade settings, REST settings, and shader presets are preserved. Native game DLSS files are not replaced.
4. Start FFXIV, select **NVIDIA DLSS** in the game's graphics settings, open ReShade (normally Home), and select **XIVRender** under Add-ons. Configure the features you want and use **Save settings**.

Do not copy the payload folder over the game as a blanket overwrite. Run the installer so existing settings and optional dependencies are handled correctly. Keep the backup directory for rollback. The original replaced files are under its `previous` folder; the receipt lists exactly which files were installed.

## ReShade and REST

The bundle contains ReShade 6.8.0 with addon support and REST 1.3.23.633. Missing copies are installed automatically. Existing copies and settings are preserved. An existing non-ReShade dxgi.dll or a different ReShade version stops installation before any changes. If upgrading a different ReShade version, back up your installation and use the supplied version only after checking compatibility with your other addons. ReShade without full addon support will not load XIVRender.

Other rendering replacements such as OptiScaler, its FFXIV Companion plugin, and an independent RenoDX HDR controller should be disabled before using XIVRender. The installer does not remove those projects or alter Dalamud configuration. Do not combine two owners of frame generation or HDR.

## Included components

- XIVRender and its REST phase/preview helper.
- DLSS/Streamline/Reflex, XeFG/XeLL, FidelityFX FG/Anti-Lag support, and the locally adapted DLSS Enabler MFG runtime.
- Both NR runtime selections and the private NR caller bridge.
- RTX 20/30 compatibility components; RTX 40 MFG handling is built into the addon.
- ReShade, REST, a default FFXIV REST configuration, licenses, diagnostic tools, and corresponding XIVRender source.

The private runtime directory is **game/XIVRender/runtime**. Never move its DLLs into the game root or replace the game's native DLSS library with them. Hardware capabilities still determine which features can run.

## Native guides and shader presets

Purchased RTGI/iMMERSE shaders and personal presets are **not** included. The addon-owned **XIVRender_Guides.fx** needs your installed iMMERSE headers (`iMMERSE/MartysMods/mmx_deferred.fxh` and `mmx_camera.fxh`). The installer copies the guide shader only when those headers exist in the normal shader folder, preventing a fresh install from displaying missing-header compilation errors.

After installing your shader pack, run Install.cmd again, enable **Native guides for RTGI** in XIVRender, and enable **XIVRender_Guides** before its RTGI consumers in ReShade. Disable Launchpad/ImmPad when using the native guide provider. For custom shader search paths, copy the supplied guide from `payload/reshade-shaders/Shaders` into your configured shader directory yourself. No existing third-party shader is edited.

## Logging

**Enable logging**, at the bottom of the XIVRender window, applies immediately. Use **Save settings** to persist it. Logging defaults to enabled; switching it off closes the main log and detailed FG recording. ReShade and vendor components manage their own logs separately.

## Verification and source

The ZIP includes `SHA256SUMS.txt`, a per-file package manifest, and the exact corresponding source ZIP. `powershell -File .\Install-XIVRender.ps1 -VerifyOnly` verifies the payload without installing it. See DISTRIBUTION.md before sharing the all-runtime archive publicly.
