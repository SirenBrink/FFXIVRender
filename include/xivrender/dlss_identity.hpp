#pragma once
#include <cwchar>

namespace xivrender {
// NVIDIA's shipped SR metadata uses a changelist for OriginalFilename.
// InternalName alone is insufficient: Ray Reconstruction also calls itself DLSS.
inline bool dlss_sr_metadata(const wchar_t *original, const wchar_t *company,
                             const wchar_t *internal, const wchar_t *product) {
    return _wcsicmp(original, L"nvngx_dlss.dll") == 0 ||
        ((_wcsicmp(company, L"NVIDIA") == 0 || _wcsicmp(company, L"NVIDIA Corporation") == 0) &&
         (_wcsicmp(internal, L"DLSS") == 0 || _wcsicmp(internal, L"DLSSv2") == 0) &&
         _wcsicmp(product, L"NVIDIA Deep Learning SuperSampling") == 0);
}
} // namespace xivrender
