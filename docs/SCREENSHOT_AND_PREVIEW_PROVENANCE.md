# Source provenance

The preview support in src/preview and the screenshot encoder were adapted from this project's local OptiScaler fork at D:/FF14_Optiscaler_DLSSNR_Multipass/community-next-20260926, under GPL-3.0. Preview NR/FG mapping and diagnostic readbacks were removed. Integration, ownership, API routing and screenshot readback are XIVRender code.

The embedded PQ ICC profile is the CC0 google/skia Rec2020_PQ_cicp.icc profile. The original profile SHA256 is fb590ac84cc567c2486fd04c10a074ce08806be07a88a1fc137512b67f29678a. Its provenance remains in screenshot_icc.hpp. No paid ReShade shader code is included.
