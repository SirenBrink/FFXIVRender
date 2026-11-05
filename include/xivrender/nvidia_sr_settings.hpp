#pragma once
#include <nvapi.h>
#include <NvApiDriverSettings.h>
#include <optional>

namespace xivrender::local_dlss {
inline std::optional<NvU32> application_sr_setting(NvU32 id) {
    switch (id) {
    case NGX_DLAA_OVERRIDE_ID: return NGX_DLAA_OVERRIDE_DEFAULT;
    case NGX_DLSS_OVERRIDE_OPTIMAL_SETTINGS_ID: return NGX_DLSS_OVERRIDE_OPTIMAL_SETTINGS_DEFAULT;
    case NGX_DLSS_SR_OVERRIDE_ID: return NGX_DLSS_SR_OVERRIDE_OFF;
    case NGX_DLSS_SR_MODE_ID: return NGX_DLSS_SR_MODE_DEFAULT;
    case NGX_DLSS_SR_OVERRIDE_RENDER_PRESET_SELECTION_ID: return NGX_DLSS_SR_OVERRIDE_RENDER_PRESET_SELECTION_OFF;
    case NGX_DLSS_SR_OVERRIDE_SCALING_RATIO_ID: return NGX_DLSS_SR_OVERRIDE_SCALING_RATIO_DEFAULT;
    default: return {};
    }
}
inline bool filter_sr_setting(NvAPI_Status result, NvU32 id, NVDRS_SETTING *setting) {
    const auto value = application_sr_setting(id);
    if (result != NVAPI_OK || !value || !setting || setting->version != NVDRS_SETTING_VER ||
        setting->settingId != id || setting->settingType != NVDRS_DWORD_TYPE) return false;
    setting->u32CurrentValue = *value;
    return true;
}
}
