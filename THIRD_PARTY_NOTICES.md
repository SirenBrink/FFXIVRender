# Third-party notices

XIVRender application source is GPL-3.0-or-later. See LICENSE.

DLSS Enabler 4.9.0.15: supplied locally by the user, authored by Artur Graniszewski. The private runtime is a locally adapted copy of the supplied proxy DLL, not an official headless distribution. Only its proxy callback is bypassed; the original input and exact patch/hash manifest are retained. No redistribution rights for this proprietary component are implied. Source project: https://github.com/artur-graniszewski/DLSS-Enabler .

The normalized depth and automatic mip binder adapt components from the SirenBrink OptiScaler fork. Those files retain GPL attribution. The native NR caller boundary follows that fork's verified direct-snippet route. The native adapter carries the verified FFXIV behavior forward in separate modules rather than linking the OptiScaler runtime.

- ReShade API headers: Patrick Mours, BSD-3-Clause OR MIT; license under external/reshade/LICENSE.md.
- Dear ImGui 1.92.5 docking headers: Omar Cornut and contributors, MIT; external/imgui/LICENSE.txt. The addon uses ReShade's matching forwarding table, not a separately linked ImGui implementation.
- MinHook 1.3.4: Tsuda Kageyu and contributors; external/minhook/LICENSE.txt includes the bundled decoder notices.
- Inter 4.1 (Inter-Regular.ttf, unmodified): Copyright (c) 2016 The Inter Project Authors (https://github.com/rsms/inter), SIL Open Font License 1.1; the full license ships beside the font as XIVRender/fonts/Inter-LICENSE.txt. The font is bundled for the optional menu font setting and is not sold on its own.
- Streamline SDK public headers: NVIDIA copyright and MIT terms included in each header. Production DLLs and proprietary model/header assets retain NVIDIA's separate SDK/model terms. The source package does not grant additional NVIDIA redistribution rights.
- NVIDIA NGX SDK headers: supplied separately through NGX_SDK_DIR under the user's SDK license; not included in the source archive.

The mock NGX DLL is original test code, not an NVIDIA model. It is excluded from deployment packages.

- The optional SM75/SM86 bootstrap follows the GPL SirenBrink OptiScaler fork's AmpereMfgLoader initialization and control ABI. `tools/prepare-sm86-runtime.ps1` extracts the user's SilyNoMeta `dlssg_for_sm86` v0.3.5-5 package into a private runtime directory. Upstream: https://github.com/SilyNoMeta/dlssg_for_sm86 (fork of https://github.com/sdli1995/dlssg_for_sm86). The original package README and SHA256SUMS are retained beside the module; embedded NVIDIA components remain subject to their own terms. The application license does not grant redistribution rights for those components.

- RenoDX FFXIV scene shaders: Ersh, Pumbo, Carlos Lopez Jr. (ShortFuse) and contributors, MIT. Embedded shader provenance and license are under include/xivrender/renodx/. The HDR scene replay and UI transmittance helpers adapt the GPL SirenBrink OptiScaler fork; no OptiScaler runtime is linked. The pinned scene shaders are used as an independent branch, rather than running the official RenoDX addon alongside another HDR controller.

- Intel XeSS SDK 3.0.2: Intel Corporation, license under external/xess/LICENSE.txt and runtime/fg/xess.LICENSE.txt. The exact-build in-memory XeFG 4X compatibility patch and pacing scheduler adapt the GPL SirenBrink OptiScaler fork. Provider files on disk are unmodified.
- AMD FidelityFX SDK 2.3.0 frame generation: AMD, license and third-party notices under external/fsr/ and runtime/fg/. Anti-Lag 2 SDK 2.0.0a: AMD, external/antilag2/LICENSE.txt and runtime/fg/antilag2.LICENSE.txt. Driver capability determines latency feature availability.
# DLSS Enabler (optional FSR MFG runtime)

The local FSR multi-frame integration uses the user's supplied DLSS Enabler 4.9.0 STABLE binary by artur07305, file version 4.9.0.15. `tools/prepare-enabler-headless.py` applies an exact-build adaptation that bypasses proxy bootstrap and its forced-exit callback while retaining CRT initialization and the explicit NGX API. It is not an official headless distribution. Original and adapted hashes are recorded in `runtime/fg/enabler-manifest.json`. This local integration does not grant redistribution rights to that binary. Author page: https://www.nexusmods.com/site/mods/757.

Ada MFG gate handling adapts the GPL SirenBrink OptiScaler fork's MfgUnlock implementation. The targeted Ada temporal program correction in `include/xivrender/ada_temporal.hpp` retains the MIT notice and provenance from mavismmg/MFGAdaUnlock-RenoDx revision e8002d4a0fd7b19dea1ff62039b51fbd9ea86327 and credits the original dashdogy RTX40MFG-Unlock technique. Provider files on disk remain unchanged. User-owned ReShade presets and iMMERSE Pro shaders are not part of this source package.

- Microsoft DirectX Agility SDK 1.619.6, x64 `D3D12Core.dll`: Microsoft Corporation. Retrieved from https://www.nuget.org/packages/Microsoft.Direct3D.D3D12/1.619.6. The unmodified runtime is distributed separately from XIVRender code under its Microsoft terms, included at `XIVRender/runtime/d3d12/LICENSE.txt`, with its redistribution file list. It is not covered by XIVRender's GPL license. Preparation pins the official package SHA256 and deploys only the runtime and accompanying notices.
# NVIDIA NVAPI headers

The process-local SR settings filter uses NVIDIA's MIT-licensed NVAPI declarations from `external/nvapi`. Their notices remain in the headers and `external/nvapi/License.txt`; runtime packages include `XIVRender/licenses/NVAPI-LICENSE.txt`. No NVAPI library or driver binary is redistributed by this addition. The implementation reads driver settings and filters six SR override values in process; it does not save or edit driver profiles.

# PumboAutoHDR

Video AutoHDR in `src/hdr.cpp` adapts the "By max channel" method and its default curve from the PumboAutoHDR ReShade shader (`Shaders/Pumbo/AdvancedAutoHDR.fx`) by Filippo Tarpini (Pumbo), revision 915ae162c7dc134a1835355507e2bf0a3fc2bd4e: https://github.com/Filoppi/PumboAutoHDR .

> MIT License
>
> Copyright (c) 2023 Filippo Tarpini
>
> Permission is hereby granted, free of charge, to any person obtaining a copy
> of this software and associated documentation files (the "Software"), to deal
> in the Software without restriction, including without limitation the rights
> to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
> copies of the Software, and to permit persons to whom the Software is
> furnished to do so, subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included in all
> copies or substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
> IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
> FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
> AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
> LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
> OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
> SOFTWARE.
