#pragma once

namespace reshade::api {
struct effect_runtime;
}

namespace xivrender {
void draw_overlay(reshade::api::effect_runtime *runtime);
// Classic layout = the original menu (src/overlay_classic.cpp), general.ui_layout = 0 (default).
// Modern layout = the redesign (src/overlay.cpp), general.ui_layout = 1.
void draw_overlay_classic(reshade::api::effect_runtime *runtime);
}
