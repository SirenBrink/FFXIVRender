# HDR colour audit and repair: 0.4.46

The RC1 report compares 10-bit XIVRender HDR against the user's v5 OptiScaler build. No paired captures or matching settings from those users were supplied. This audit establishes concrete pipeline defects and differences; it does not claim a visual match to their setup.

## Findings and changes

1. Final real-frame and FG colour conversion independently clamped linear Rec.709 RGB to nonnegative values before converting to BT.2020. Negative components can encode valid wide-gamut colours in an extended Rec.709/scRGB working space. This discarded that gamut in both PQ and scRGB output.
2. Three embedded post-tonemap/LUT shaders also discarded negative HDR components before the DLSS boundary. Their private HDR branches now retain signed RGB; alpha remains bounded. Native game shaders and installed ReShade shader files are unchanged.
3. ReShade highlight reconstruction used a zero gain when an SDR reference channel was zero. An identity effect could therefore remove an HDR channel that the SDR compatibility image could not represent. The fallback now uses the measured luminance gain, or unity when there is no reference luminance. Deliberate blackening with a nonblack reference still produces zero gain.
4. Saturation/vibrance were applied in Rec.709 and clipped independently. A shared final-output helper now grades in BT.2020 and scales chroma together at the output gamut boundary, following the local OptiScaler reference. Both HDR encodings and FG use the same helper. PQ encodes bounded BT.2020; scRGB converts back to signed linear Rec.709 with 1.0 = 80 nits.
5. Actual NVIDIA HDR DLSS clipped negative extended-Rec.709 channels despite the HDR flag. A real model test returned `(0.000003, 0.299228, 0.000003)` for `(-0.1, 0.3, -0.02)`. Main HDR DLSS now receives linear BT.2020 after PreSR has consumed its Rec.709 source; its output is decoded back to Rec.709 before NR, guides and FG. The same test using the production conversion returns `(-0.099546, 0.299068, -0.019897)`. Its per-feature native history remains in BT.2020 and is never modified by NR/composition.

The input conversion temporarily uses the existing output working buffer, then copies the input rectangle back to the private DLSS input. The output conversion replaces the former SR-output-to-working copy. No additional persistent colour texture is allocated. This adds an input-resolution conversion/copy and replaces an output copy with a matrix pass; gameplay cost has not been measured.

The repair does not invent wide-gamut colours from unmodified in-gamut source pixels. It preserves valid extended colour and permits grading into BT.2020 without first clipping to the Rec.709 triangle. Content outside the selected BT.2020/peak envelope is mapped at that boundary.

## Layer audit

| Layer | Actual contract | Result / limit |
| --- | --- | --- |
| Game lighting and post-processing | Recognized RenoDX passes replay into private RGBA16F textures; native SDR rendering remains intact | Signed scene preservation repaired in three intermediate passes. Unrecognized scene paths still use an explicitly reported SDR fallback; this is not recovered HDR. |
| Main DLSS | Linear BT.2020 RGBA16F input/output, HDR creation flag, independent output/history per feature; extended Rec.709 outside NGX | Actual NVIDIA negative-channel clipping is avoided for valid BT.2020 colour. Matched scene guide is required for recovered HDR lighting. |
| NR and PreSR | Model receives a bounded compatibility image; edits transfer onto retained linear HDR source | Existing identity tests cover highlights, negative values and alpha. Temporal history applies to the edit, not the clean DLSS scene. Model input is not unlimited HDR. |
| ReShade effects | Effects see the existing SDR compatibility buffer; measured edits are combined with retained scene HDR | Identity now preserves signed colour. Arbitrary spatial/nonlinear effects are not equivalent to native HDR processing; clipped effect-only highlights cannot be recovered by changing output bit depth. |
| HUD and overlays | Native SDR colours are mapped to paper white and combined using UI transmittance | Actual final output is PQ/scRGB; ordinary UI is intentionally paper-white bounded. Opaque previews block underlying scene highlights. |
| Character previews / portraits | Independent HDR-mode-compatible DLSS, encoded back to SDR for private ReShade effects and native UI composition | Final HDR output carries these as SDR-authored UI content. They do not have a separate unclipped native lighting branch, and do not use NR. |
| Frame generation | HUDless and real images share output colour processing; provider gets supported HDR encoding | DLSS-G, XeFG and Enabler MFG use PQ10. Classic FSR also accepts scRGB16. No unsupported provider is labelled as scRGB-capable. |
| Presentation | R10G10B10A2 + RGB_FULL_G2084_NONE_P2020, or RGBA16F + RGB_FULL_G10_NONE_P709 | Formats and full-range colour-space activation are checked. scRGB's P709 tag is correct and does not restrict gamut when signed components are preserved. |
| HDR screenshots | Real final image captured after effects/UI; scRGB converted to BT.2020 before PQ PNG encoding | Existing conversion already retains negative scRGB until after the matrix; screenshot path verified with the presentation checks. |

## OptiScaler comparison

Local reference: `D:/FF14_Optiscaler_DLSSNR_Multipass/community-next-20260926/OptiScaler/shaders/hdr/Hdr10.hlsl` and `Hdr10.cpp`. This checkout was inspected directly; exact correspondence to each user's v5 archive is not established.

- OptiScaler grades saturation/vibrance in BT.2020 with a shared chroma bound; this rule is now used by XIVRender.
- Its default peak fallback is 1100 nits, versus XIVRender's 1000. The installed XIVRender settings use a user-selected peak/paper white; defaults alone cannot establish the reported mismatch.
- Its contrast control is a bounded sigmoid on the SDR luminance; XIVRender retains its current HDR luminance power adjustment. Equal slider numbers do not imply equal curves.
- OptiScaler explicitly expands UI/highlight brightness with its Expansion setting; XIVRender preserves paper-white UI and isolates scene highlights. Brightening all UI to imitate expansion would change the chosen UI contract.
- ReShade highlight transfer differs (OptiScaler uses scalar highlight gain/coverage heuristics; XIVRender uses explicit scene/reference and native UI transmittance).

Consequently, fixing the gamut defects is not a promise of pixel-identical v5 rendering. A meaningful visual comparison needs matching peak/paper-white/contrast/colour settings, the same preset, the same scene and the same Windows/display HDR state.

## Validation

- Before the repair, the new production-path test fails with `Final HDR output clips valid wide-gamut scene colour`.
- After the repair, signed scene patches survive the capture/SR boundary, SDR compatibility image and actual PQ10/scRGB16 render targets. Identity ReShade preserves the same output. The test compares independent BT.2020 grading calculations and allows only output quantization tolerance.
- The actual NVIDIA model check (310.9.16, preset L, RTX 5070 Ti, driver 621.01) separately demonstrates the negative-channel loss and its recovery using the production input/output transforms. `tools/test-preview.ps1` runs this alongside the existing main/preview history checks, and installation requires its colour-validation receipt. The automated texture test alone does not simulate NVIDIA's internal processing; other model/GPU combinations were not measured here.
- Three embedded post-tonemap/LUT shaders are executed directly with signed colour and alpha fixtures. Embedded bytes were regenerated from the maintained shader sources.
- All 26 automated suites pass, including native SR hooks, NR identity/PreSR histories, UI/preview coverage and screenshots.
- Real ReShade/REST HDR hardware acceptance passes for PQ/scRGB with one/two logical buffers: actual format/colour-space activation, deferred command lists, masking, resize/teardown and four HDR screenshot captures.
- Final combined addon SHA256: `657A7A3E8C194C067CD07CBAA9AE62E1DD48F620FDFC56E506A3F560EA48D781`. Its independent guide provider is included.
- Final-build acceptance passed for NR host controls and resource retirement, actual NVIDIA main/preview DLSS, preview AO/IL, free-only and iMMERSE guides, RTGI fixed-ratio/DRS transitions, output switching, Ada runtime gates, FSR Enabler interpolation/UI/5X-6X, XeFG foreground timing/content/caps/load transitions, and all ten ReShade provider/format/live-switch cases. The native SR startup contract and installed-game signature audit also passed. A first foreground test attempt was invalid because focus was denied; the successful timing runs used normal desktop access and required foreground throughout.
- Deployment preflight verifies the acceptance receipts against the exact binaries, runtime files and installed ReShade/REST. These checks do not establish panel scanout/VRR behavior or visual equivalence to OptiScaler v5. Gameplay and affected-user visual comparison remain pending.

## Standards references

- [Microsoft Advanced Color](https://learn.microsoft.com/en-us/windows/win32/direct3darticles/high-dynamic-range): signed/out-of-range scRGB coordinates, 80-nit reference white and the PQ/scRGB swapchain contracts.
- [Microsoft HDR metadata guidance](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_5/nf-dxgi1_5-idxgiswapchain4-sethdrmetadata): metadata delivery and interpretation are not guaranteed; missing metadata alone is not proof of an SDR/gamut fallback.
