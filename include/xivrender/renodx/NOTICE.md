FFXIV shaders adapted from RenoDX, commit e7a379999198164ba9687786834a34850e3d6973.
https://github.com/clshortfuse/renodx/tree/main/src/games/ffxiv
FFXIV mod by Ersh and Pumbo; RenoDX by Carlos Lopez Jr. (ShortFuse).
MIT license. Adaptation: fixed neutral parameters, parallel FP16 branch; original game shaders remain untouched.

0.4.58: The optional FFXIV scene grade in hdr_composition.hpp adapts the default OnCopy, colorgrade, Oklab, hue correction, and DICE math from the same MIT-licensed source. It runs at composition after native SR/NR.

0.4.46: preserve signed extended-gamut RGB in the private post-tonemap and LUT replays. Native game and external ReShade shader files are unchanged.
0.4.62: adapt the MIT-licensed Vignette (0xCDC56365) and BloomPass1/2 (0xFE5B6B3E, 0x9B242D09) shaders from the same source for optional live vignette strength and bloom blur radius controls.
